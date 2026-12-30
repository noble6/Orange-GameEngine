#include "engine/runtime/World.h"

#include <algorithm>
#include <cstring>
#include <fstream>

#include "engine/core/CpuProfiler.h"
#include "engine/core/Log.h"

namespace orange {

void World::startPlay(unsigned seed) {
    audio.setRoot(assets.root());
    if (playing_) return;
    playing_ = true;
    paused = false;
    timeScale = 1.0f;
    seed_ = seed;
    time = 0;
    ticks = 0;
    accumulator_ = 0;
    quitRequested = false;
    nextScene_.clear();
    gamePaused = false;
    input.reset();
    input.wantMouseLock = false;
    scene.seedUuids(seed);
    scene.updateTransforms();
    particles.clear();
    physics.start(scene, &assets);
    navigation.start(scene, assets);  // Knows the ground of zones that are packed right after.
    zones.start(*this);
    sequences.start(scene);
    scripts.start(seed);
    audio.setPaused(false);
}

void World::stopPlay(bool keepMusic) {
    if (!playing_) return;
    playing_ = false;
    scripts.stop();
    sequences.clear();
    ragdolls.clear();
    zones.clear();
    limbs.clear();
    saves.flush();
    physics.stop();
    navigation.stop();
    particles.clear();
    audio.stopAll(keepMusic);
    acoustics.clear();
    voices_.clear();
    carried_.clear();
    interpolated_.clear();
    destroyQueue_.clear();
    debugLines.vertices.clear();
    ui.clear();
    input.reset();
    input.wantMouseLock = false;
    scene.seedUuids(0);
}

Json World::readPrefab(const std::string& file) {
    if (std::find(loadingPrefabs_.begin(), loadingPrefabs_.end(), file) != loadingPrefabs_.end()) {
        ORANGE_ERROR("%s contains itself", file.c_str());
        return Json();
    }
    std::ifstream in(assets.resolve(file));
    Json json = in ? Json::parse(in, nullptr, false) : Json();
    if (!json.is_object() || !json.contains("entities") || !json["entities"].is_array() || json["entities"].empty()) return Json();
    Json& list = json["entities"];
    // Files written by hand may lack ids or name no parent.
    for (std::size_t i = 0; i < list.size(); ++i) {
        list[i]["id"] = list[i].contains("id") && list[i]["id"].is_string() ? Json(uuidToString(uuidFromString(list[i]["id"].get<std::string>()))) : Json(uuidToString(i + 1));
        if (i > 0 && !list[i].contains("parent")) list[i]["parent"] = list[0]["id"];
        if (i > 0 && list[i]["parent"].is_string()) list[i]["parent"] = uuidToString(uuidFromString(list[i]["parent"].get<std::string>()));
    }
    list[0].erase("parent");
    loadingPrefabs_.push_back(file);
    json = unpackPrefabs(json, scene.prefabs);
    loadingPrefabs_.pop_back();
    // A round trip fills in every field, so that instances can be compared with it.
    Scene complete;
    if (!complete.load(json)) return Json();
    return Json{{"version", 1}, {"entities", complete.save()["entities"]}};
}

const Json* World::prefabEntities(const std::string& file) {
    if (const auto it = sources_.find(file); it != sources_.end()) return it->second.is_null() ? nullptr : &it->second;
    std::error_code ec;
    const auto written = std::filesystem::last_write_time(assets.resolve(file), ec);
    const bool loop = std::find(loadingPrefabs_.begin(), loadingPrefabs_.end(), file) != loadingPrefabs_.end();
    Json result = readPrefab(file);
    if (loop) return nullptr;  // The outer call still has to fill the entry.
    if (result.is_null()) {
        ORANGE_ERROR("Cannot load prefab %s", file.c_str());
    } else {
        for (Json& e : result["entities"]) {
            e.erase("prefab");
            e.erase("source");
        }
    }
    sourceTimes_[file] = ec ? std::filesystem::file_time_type{} : written;
    Json& kept = sources_[file] = std::move(result);
    return kept.is_null() ? nullptr : &kept;
}

bool World::prefabsChanged() const {
    for (const auto& [file, seen] : sourceTimes_) {
        std::error_code ec;
        const auto now = std::filesystem::last_write_time(assets.resolve(file), ec);
        if ((ec ? std::filesystem::file_time_type{} : now) != seen) return true;
    }
    return false;
}

Entity World::instantiate(const std::string& name, const Vec3* position, const Quat* rotation, bool linked) {
    const bool prefab = std::filesystem::path(name).extension() == ".prefab";
    Entity e = kNoEntity;
    if (linked && prefab) {
        const Json* source = prefabEntities(name);
        if (source == nullptr) return kNoEntity;
        Json copy = *source;
        for (std::size_t i = 0; i < copy["entities"].size(); ++i) {
            Json& entity = copy["entities"][i];
            if (i == 0) entity["prefab"] = name;
            else entity["source"] = entity["id"];
        }
        e = scene.loadSubtree(copy);
    } else {
        auto it = prefabs_.find(name);
        if (it == prefabs_.end()) {
            Json json;
            if (prefab) {
                std::ifstream in(assets.resolve(name));
                json = in ? Json::parse(in, nullptr, false) : Json();
                if (json.is_object()) json = unpackPrefabs(json, scene.prefabs);
            } else {
                json = assets.importModel(name);
            }
            if (!json.is_object()) {
                ORANGE_ERROR("Cannot load prefab %s", name.c_str());
                return kNoEntity;
            }
            for (Json& entity : json["entities"]) {
                entity.erase("prefab");
                entity.erase("source");
            }
            it = prefabs_.emplace(name, std::move(json)).first;
        }
        e = scene.loadSubtree(it->second);
    }
    if (e == kNoEntity) return e;
    Transform& t = scene.transform(e);
    if (position != nullptr) t.position = *position;
    if (rotation != nullptr) t.rotation = *rotation;
    scene.markDirty(e);
    scene.updateTransforms();
    return e;
}

void World::flushDestroyed() {
    // Destroying can queue more work through scripts, so index instead of iterating.
    for (std::size_t i = 0; i < destroyQueue_.size(); ++i) {
        const Entity e = destroyQueue_[i];
        if (!scene.valid(e)) continue;
        std::vector<Entity> stack{e};
        while (!stack.empty()) {
            const Entity c = stack.back();
            stack.pop_back();
            if (Script* s = scene.get<Script>(c)) scripts.entityDestroyed(*s);
            if (const auto v = voices_.find(c); v != voices_.end()) {
                // What ends by itself may finish: the sound of a coin outlives the coin.
                if (const AudioSource* a = scene.get<AudioSource>(c); a == nullptr || a->loop) audio.stop(v->second.id, 0.05f);
                voices_.erase(v);
            }
            std::erase_if(carried_, [&](const auto& item) { return item.first == c; });
            const std::vector<Entity>& children = scene.transform(c).children;
            stack.insert(stack.end(), children.begin(), children.end());
        }
        scene.destroy(e);
    }
    destroyQueue_.clear();
}

void World::startSource(Entity e) {
    const AudioSource& a = *scene.get<AudioSource>(e);
    stopSource(e, 0.01f);
    PlaySound how;
    how.volume = a.volume;
    how.pitch = a.pitch;
    how.loop = a.loop;
    how.position = translationOf(scene.transform(e).world);
    how.range = a.spatial ? a.range : 0.0f;
    how.group = a.group;
    voices_[e] = {a.clip.empty() ? 0 : audio.play(a.clip, how), a.volume, a.pitch};
}

void World::stopSource(Entity e, float fade) {
    SourceVoice& v = voices_[e];
    audio.stop(v.id, fade);
    v.id = 0;
}

void World::startAudio() {
    Pool<AudioSource>& pool = scene.pool<AudioSource>();
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Entity e = pool.entities()[i];
        const AudioSource& a = pool.data()[i];
        const auto it = voices_.find(e);
        if (it == voices_.end()) {
            if (a.playOnStart && scene.activeInHierarchy(e)) startSource(e);
            else voices_[e] = {};
            continue;
        }
        SourceVoice& v = it->second;
        if (v.id == 0) continue;
        if (a.spatial) audio.setVoicePosition(v.id, translationOf(scene.transform(e).world));
        if (a.volume != v.volume || a.pitch != v.pitch) audio.change(v.id, v.volume = a.volume, v.pitch = a.pitch, 0);
    }
    for (const auto& [e, id] : carried_) audio.setVoicePosition(id, translationOf(scene.transform(e).world));
    if (carried_.size() > 256) carried_.erase(carried_.begin(), carried_.begin() + 128);  // The oldest are long over.
    if (CameraView view; audio.active() && activeCamera(view)) acoustics.update(physics, audio, view.position, rotate(view.rotation, Vec3{1, 0, 0}));
}

void World::tick() {
    if (tape != nullptr) tape->before(*this);
    simulate();
    if (tape != nullptr) tape->after(*this);
}

std::uint64_t World::fingerprint() {
    std::uint64_t total = 0;
    Pool<Info>& infos = scene.pool<Info>();
    for (std::size_t i = 0; i < infos.size(); ++i) {
        const Transform& t = scene.transform(infos.entities()[i]);
        std::uint64_t h = infos.data()[i].uuid * 0x9E3779B97F4A7C15ull;
        for (const float f : {t.position.x, t.position.y, t.position.z, t.rotation.x, t.rotation.y, t.rotation.z, t.rotation.w}) {
            std::uint32_t bits;
            const float positive = f + 0.0f;  // -0 is the same place as 0.
            std::memcpy(&bits, &positive, 4);
            h = (h ^ bits) * 0x100000001B3ull;
        }
        total += h;
    }
    return total;
}

void World::simulate() {
    ORANGE_PROFILE("simulation tick");
    // Settle whatever moved last tick, so previous == world for everything when the tick begins.
    for (const Entity e : interpolated_) {
        if (!scene.valid(e)) continue;
        Transform& t = scene.transform(e);
        t.previous = t.world;
        scene.setDisplay(e, t.world);
    }
    interpolated_.clear();
    terrains.sync(scene, assets);
    scatters.sync(scene, assets);
    const std::size_t firstMoved = scene.moved().size();

    ui.clear();
    if (saves.dirty() && ++sinceSave_ > 60) {
        sinceSave_ = 0;
        saves.flush();
    }
    if (gamePaused) {
        scripts.gui(kTick);
        flushDestroyed();
        input.endTick();
        changeScene();
        return;
    }
    debugLines.vertices.clear();
    zones.update(*this);
    {
        ORANGE_PROFILE("scripts");
        scripts.update(kTick);
        scripts.gui(kTick);
    }
    flushDestroyed();
    sequences.advance(scene, assets, &audio, kTick);
    for (const std::string& text : sequences.subtitles) {
        UiItem item;
        item.type = UiItem::Text;
        item.align = 1;
        item.fontSize = 28;
        item.text = text;
        item.position = Vec2{360 * aspect + 1.5f, 721.5f - 90};
        item.color = 0xC0000000u;
        ui.push_back(item);
        item.position = Vec2{360 * aspect, 720 - 90};
        item.color = 0xFFFFFFFFu;
        ui.push_back(std::move(item));
    }
    scripts.sequenceEvents(std::exchange(sequences.events, {}), std::exchange(sequences.ended, {}));
    flushDestroyed();
    navigation.update(scene, physics, kTick);
    scripts.arrived(navigation.arrived());
    flushDestroyed();
    {
        ORANGE_PROFILE("physics");
        physics.time = time;
        physics.step(scene, kTick);
        ragdolls.follow(scene, kTick);
    }
    animation.advance(scene, assets, kTick);
    {
        ORANGE_PROFILE("collision events");
        scripts.dispatch(physics.events());
        scripts.dispatch(animation.events());
    }
    flushDestroyed();
    scene.updateTransforms();
    limbs.update(scene, assets, physics, animation, kTick);
    {
        ORANGE_PROFILE("particles");
        particles.update(scene, kTick);
    }
    for (std::size_t i = 0; i < scene.pool<Decal>().size(); ++i) {
        Decal& d = scene.pool<Decal>().data()[i];
        if (d.life > 0 && (d.age += kTick) >= d.life) requestDestroy(scene.pool<Decal>().entities()[i]);
    }
    flushDestroyed();
    startAudio();
    input.endTick();
    time += kTick;
    ++ticks;

    const std::vector<Entity>& moved = scene.moved();
    interpolated_.assign(moved.begin() + static_cast<std::ptrdiff_t>(firstMoved), moved.end());

    changeScene();
}

void World::changeScene() {
    if (nextScene_.empty()) return;
    const std::string path = std::move(nextScene_);
    nextScene_.clear();
    stopPlay(true);
    if (scene.loadFile(assets.resolve(path).string())) startPlay(seed_);
    else quitRequested = true;
}

void World::frame(float dt) {
    if (!playing_) {
        terrains.sync(scene, assets);
        scatters.sync(scene, assets);
        animation.advance(scene, assets, std::min(dt, 0.05f));
        scene.updateTransforms();
        particles.update(scene, std::min(dt, 0.05f));
        return;
    }
    if (paused) {
        scene.updateTransforms();
        return;
    }
    // Clamp so a long hitch slows the game down instead of triggering a spiral of catch up ticks.
    accumulator_ += std::min(dt, 0.1f) * timeScale;
    while (accumulator_ >= kTick && playing_) {
        accumulator_ -= kTick;
        tick();
    }
    const float alpha = std::clamp(accumulator_ / kTick, 0.0f, 1.0f);
    for (const Entity e : interpolated_) {
        if (!scene.valid(e)) continue;
        const Transform& t = scene.transform(e);
        const Vec3 step{t.world.m[3][0] - t.previous.m[3][0], t.world.m[3][1] - t.previous.m[3][1], t.world.m[3][2] - t.previous.m[3][2]};
        if (lengthSquared(step) > 9.0f) {  // A teleport, not motion.
            scene.setDisplay(e, t.world);
            continue;
        }
        Mat4 m;
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) m.m[c][r] = mathLerp(t.previous.m[c][r], t.world.m[c][r], alpha);
        }
        scene.setDisplay(e, m);
    }
}

void World::cameraOf(Entity e, CameraView& view) {
    const Camera& c = *scene.get<Camera>(e);
    Vec3 scale;
    decomposeTransform(scene.transform(e).display, view.position, view.rotation, scale);
    view.fov = c.fov;
    view.nearPlane = c.nearPlane;
    view.focus = c.focus;
    view.focusBlur = c.focusBlur;
    view.motionBlur = c.motionBlur;
}

bool World::activeCamera(CameraView& view) {
    const Shot& shot = sequences.shot;
    const auto usable = [&](Entity e) { return scene.valid(e) && scene.get<Camera>(e) != nullptr; };
    if (!shot.active) return gameCamera(view);
    if (usable(shot.camera)) cameraOf(shot.camera, view);
    else if (!gameCamera(view)) return false;
    if (shot.mix >= 1) return true;
    CameraView from;
    if (usable(shot.from)) cameraOf(shot.from, from);
    else if (!gameCamera(from)) return true;
    const float t = shot.mix;
    const Quat q = view.rotation;
    const float sign = q.x * from.rotation.x + q.y * from.rotation.y + q.z * from.rotation.z + q.w * from.rotation.w < 0 ? -1.0f : 1.0f;
    const auto mix = [&](float a, float b) { return mathLerp(a, b, t); };
    view.rotation = normalized(Quat{mix(from.rotation.x, q.x * sign), mix(from.rotation.y, q.y * sign), mix(from.rotation.z, q.z * sign), mix(from.rotation.w, q.w * sign)});
    view.position = from.position + (view.position - from.position) * t;
    view.fov = mix(from.fov, view.fov);
    if (from.focus > 0 && view.focus > 0) view.focus = mix(from.focus, view.focus);
    view.motionBlur = mix(from.motionBlur, view.motionBlur);
    return true;
}

bool World::gameCamera(CameraView& view) {
    Pool<Camera>& pool = scene.pool<Camera>();
    int best = -1;
    for (std::size_t i = 0; i < pool.size(); ++i) {
        if (!scene.activeInHierarchy(pool.entities()[i])) continue;
        if (best < 0 || (pool.data()[i].primary && !pool.data()[static_cast<std::size_t>(best)].primary)) best = static_cast<int>(i);
    }
    if (best < 0) return false;
    cameraOf(pool.entities()[static_cast<std::size_t>(best)], view);
    return true;
}

}  // namespace orange
