#include "engine/runtime/World.h"

#include <algorithm>
#include <fstream>

#include "engine/core/CpuProfiler.h"
#include "engine/core/Log.h"

namespace orange {

void World::startPlay(unsigned seed) {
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
    navigation.start(scene, assets);
    scripts.start(seed);
    audio.setPaused(false);
}

void World::stopPlay() {
    if (!playing_) return;
    playing_ = false;
    scripts.stop();
    saves.flush();
    physics.stop();
    navigation.stop();
    particles.clear();
    audio.stopAll();
    voices_.clear();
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
                audio.stop(v->second);
                voices_.erase(v);
            }
            const std::vector<Entity>& children = scene.transform(c).children;
            stack.insert(stack.end(), children.begin(), children.end());
        }
        scene.destroy(e);
    }
    destroyQueue_.clear();
}

void World::startAudio() {
    Pool<AudioSource>& pool = scene.pool<AudioSource>();
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Entity e = pool.entities()[i];
        const AudioSource& a = pool.data()[i];
        const Mat4& w = scene.transform(e).world;
        const Vec3 p{w.m[3][0], w.m[3][1], w.m[3][2]};
        const auto it = voices_.find(e);
        if (it == voices_.end()) {
            const bool wanted = a.playOnStart && !a.clip.empty() && scene.activeInHierarchy(e);
            voices_[e] = wanted ? audio.play(a.clip, a.volume, a.pitch, a.loop, p, a.spatial ? a.range : 0.0f) : 0;
        } else if (it->second != 0 && a.spatial) {
            audio.setVoicePosition(it->second, p);
        }
    }
}

void World::tick() {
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
    {
        ORANGE_PROFILE("scripts");
        scripts.update(kTick);
        scripts.gui(kTick);
    }
    flushDestroyed();
    navigation.update(scene, physics, kTick);
    scripts.arrived(navigation.arrived());
    flushDestroyed();
    {
        ORANGE_PROFILE("physics");
        physics.time = time;
        physics.step(scene, kTick);
    }
    animation.advance(scene, assets, kTick);
    {
        ORANGE_PROFILE("collision events");
        scripts.dispatch(physics.events());
        scripts.dispatch(animation.events());
    }
    flushDestroyed();
    scene.updateTransforms();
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
    stopPlay();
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

bool World::activeCamera(CameraView& view) {
    Pool<Camera>& pool = scene.pool<Camera>();
    int best = -1;
    for (std::size_t i = 0; i < pool.size(); ++i) {
        if (!scene.activeInHierarchy(pool.entities()[i])) continue;
        if (best < 0 || (pool.data()[i].primary && !pool.data()[static_cast<std::size_t>(best)].primary)) best = static_cast<int>(i);
    }
    if (best < 0) return false;
    const Camera& c = pool.data()[static_cast<std::size_t>(best)];
    Vec3 scale;
    decomposeTransform(scene.transform(pool.entities()[static_cast<std::size_t>(best)]).display, view.position, view.rotation, scale);
    view.fov = c.fov;
    view.nearPlane = c.nearPlane;
    view.focus = c.focus;
    view.focusBlur = c.focusBlur;
    view.motionBlur = c.motionBlur;
    return true;
}

}  // namespace orange
