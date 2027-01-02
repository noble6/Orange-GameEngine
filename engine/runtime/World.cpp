#include "engine/runtime/World.h"

#include <algorithm>
#include <cstring>
#include <fstream>

#include "engine/core/CpuProfiler.h"
#include "engine/core/Log.h"
#include "engine/net/Finder.h"
#include "engine/net/Session.h"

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
    zones.arrive(*this);
    // Before physics and navigation look at what is there. In the editor all of it has long been made.
    terrains.sync(scene, assets);
    shapes.sync(scene, assets);
    paths.sync(scene, assets);
    scatters.sync(scene, assets, &paths);
    physics.start(scene, &assets);
    navigation.start(scene, assets);  // Knows the ground of zones that are packed right after.
    zones.start(*this);
    sequences.start(scene);
    playerCopy_ = cameraCopy_ = Json();
    if (Pool<PlayerEntity>& pool = scene.pool<PlayerEntity>(); !players.empty() && pool.size() > 0) {
        playerCopy_ = scene.saveSubtree(pool.entities()[0]);
        for (Player& p : players) p.entity = p.camera = kNoEntity;
        if (const Entity camera = mainCamera(); scene.valid(camera)) cameraCopy_ = scene.saveSubtree(camera);
        for (Player& p : players) placePlayer(p);
    }
    scripts.start(seed);
    audio.setPaused(false);
}

void World::stopPlay(bool keepMusic) {
    finder_.reset();
    content_ = 0;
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
    Json json;
    if (AssetLibrary::isModel(file)) {
        json = assets.importModel(file);
    } else {
        // A folder can be opened like a file on Linux, and only fails when it is read.
        const std::filesystem::path path = assets.resolve(file);
        std::error_code ec;
        if (std::filesystem::is_regular_file(path, ec)) {
            std::ifstream in(path);
            if (in) json = Json::parse(in, nullptr, false);
        }
    }
    if (!json.is_object() || !json.contains("entities") || !json["entities"].is_array()) return Json();
    // Whoever uses a prefab can rely on this much, also if somebody edited the file by hand.
    Json& entities = json["entities"];
    entities.erase(std::remove_if(entities.begin(), entities.end(), [](const Json& e) { return !e.is_object(); }), entities.end());
    if (entities.empty()) return Json();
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
    if (models_ != assets.modelVersion) return true;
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
    if (linked && (prefab || AssetLibrary::isModel(name))) {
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
    if (session != nullptr && session->guesses()) {
        session->step(*this);
        return;
    }
    if (tape != nullptr) tape->before(*this);
    if (session != nullptr) session->before(*this);
    simulate();
    if (session != nullptr) session->after(*this);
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
    shapes.sync(scene, assets);
    paths.sync(scene, assets);
    scatters.sync(scene, assets, &paths);
    const std::size_t firstMoved = scene.moved().size();

    ui.clear();
    if (saves.dirty() && ++sinceSave_ > 60) {
        sinceSave_ = 0;
        saves.flush();
    }
    if (gamePaused) {
        scripts.gui(kTick);
        flushDestroyed();
        endInput();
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
        particles.update(scene, kTick, &physics);
    }
    for (std::size_t i = 0; i < scene.pool<Decal>().size(); ++i) {
        Decal& d = scene.pool<Decal>().data()[i];
        if (d.life > 0 && (d.age += kTick) >= d.life) requestDestroy(scene.pool<Decal>().entities()[i]);
    }
    flushDestroyed();
    startAudio();
    endInput();
    time += kTick;
    ++ticks;

    const std::vector<Entity>& moved = scene.moved();
    interpolated_.assign(moved.begin() + static_cast<std::ptrdiff_t>(firstMoved), moved.end());

    changeScene();
}

std::vector<FoundGame> World::findGames(const std::vector<int>& ports, bool online) {
    if (finder_ == nullptr) finder_ = std::make_shared<Finder>();
    if (content_ == 0) content_ = Session::contentOf(*this);
    std::vector<FoundGame> out = finder_->look(content_, ports);
    if (online && !relay.empty()) {
        if (list_ == nullptr) list_ = std::make_shared<MeetingList>();
        const std::vector<FoundGame>& more = list_->look(relay, content_);
        out.insert(out.end(), more.begin(), more.end());
    }
    return out;
}

namespace {

// Whether a file has one of these words in it, without taking all of it into memory.
std::vector<bool> mentions(const std::string& file, const std::vector<std::string>& words) {
    std::vector<bool> found(words.size());
    std::ifstream in(file, std::ios::binary);
    std::string part;
    std::vector<char> more(1 << 20);
    while (in) {
        in.read(more.data(), static_cast<std::streamsize>(more.size()));
        if (part.size() > 64) part.erase(0, part.size() - 64);  // A word may lie across two parts.
        part.append(more.data(), static_cast<std::size_t>(in.gcount()));
        for (std::size_t i = 0; i < words.size(); ++i) found[i] = found[i] || part.find(words[i]) != std::string::npos;
    }
    return found;
}

}  // namespace

bool World::loadScene(const std::string& path) {
    const std::string file = assets.resolve(path).string();
    zones.clear();
    // Navigation has to see all of the ground once.
    const std::vector<bool> has = mentions(file, {"\"Zone\"", "\"NavArea\""});
    if (has[0] && !has[1]) {
        if (scene.loadPieces(file, [this](const std::vector<Entity>& fresh) { zones.take(*this, fresh); })) return true;
        zones.clear();
    }
    return scene.loadFile(file);
}

void World::changeScene() {
    if (nextScene_.empty() || guessing_) return;
    const std::string path = std::move(nextScene_);
    nextScene_.clear();
    stopPlay(true);
    if (loadScene(path)) startPlay(seed_);
    else quitRequested = true;
}

void World::endInput() {
    if (players.empty()) input.endTick();  // Otherwise the session has read it already.
    for (Player& p : players) p.input.endTick();
}

World::Player* World::playerWith(int number) {
    const auto it = std::find_if(players.begin(), players.end(), [&](const Player& p) { return p.number == number; });
    return it != players.end() ? &*it : nullptr;
}

Vec3 World::shownAt(Entity e) {
    Vec3 at = translationOf(scene.transform(e).world);
    for (const Slip& s : slips_) {
        if (s.entity == e) at = at + s.offset;
    }
    return at;
}

bool World::aim(Entity script, const Vec3& origin, const Vec3& direction, float distance, RayHit& hit, Entity ignore, float most, Vec3& off) {
    off = {};
    aims = true;
    const Player* me = playerOf(script);
    if (me == nullptr || session == nullptr) return physics.raycast(origin, direction, distance, hit, ignore);
    aimed |= 1u << me->number;
    struct Other {
        Entity entity;
        Vec3 off;
    };
    std::vector<Other> others;
    for (const Player& p : players) {
        Vec3 d = p.number != me->number ? me->seen[static_cast<std::size_t>(p.number)] : Vec3{};
        const float far = length(d);
        if (far < 0.02f || !scene.valid(p.entity)) continue;  // Places are sent in steps of 16 mm.
        if (far > most) d = d * (most / far);
        others.push_back({p.entity, d});
    }
    const auto partOf = [&](Entity e, Entity top) {
        while (e != top && scene.valid(e)) e = scene.transform(e).parent;
        return e == top;
    };
    bool found = physics.raycast(origin, direction, distance, hit, [&](Entity e) { return e != ignore && std::none_of(others.begin(), others.end(), [&](const Other& o) { return partOf(e, o.entity); }); });
    for (const Other& o : others) {
        // Moving the ray the other way is the same as moving the body.
        RayHit one;
        if (!physics.raycast(origin - o.off, direction, found ? hit.distance : distance, one, [&](Entity e) { return e != ignore && partOf(e, o.entity); })) continue;
        hit = one;
        off = o.off;
        found = true;
    }
    return found;
}

World::Player* World::playerOf(Entity e) {
    if (players.empty()) return nullptr;
    for (; scene.valid(e); e = scene.transform(e).parent) {
        if (const PlayerEntity* p = scene.get<PlayerEntity>(e)) return playerWith(p->number);
        for (Player& p : players) {
            if (p.camera == e) return &p;
        }
    }
    return nullptr;
}

void World::addPlayer(int number, const Json& actions) {
    if (playerWith(number) != nullptr) return;
    Player p;
    p.number = number;
    p.input.setActions(actions);
    players.push_back(std::move(p));
    if (playing_) placePlayer(players.back());
}

void World::removePlayer(int number) {
    Player* p = playerWith(number);
    if (p == nullptr) return;
    for (const Entity e : {p->entity, p->camera}) {
        if (scene.valid(e)) requestDestroy(e);
    }
    flushDestroyed();
    players.erase(players.begin() + (p - players.data()));
}

// The first one takes the player and the camera that the scene has, the others get copies.
void World::placePlayer(Player& p) {
    if (playerCopy_.is_null()) return;
    const auto taken = [&](Entity e) { return std::any_of(players.begin(), players.end(), [&](const Player& o) { return &o != &p && (o.entity == e || o.camera == e); }); };
    Pool<PlayerEntity>& pool = scene.pool<PlayerEntity>();
    p.entity = p.number == 1 && pool.size() > 0 && !taken(pool.entities()[0]) ? pool.entities()[0] : scene.loadSubtree(playerCopy_);
    PlayerEntity& mark = *scene.get<PlayerEntity>(p.entity);
    mark.number = p.number;
    // To the right, to the left, further to the right and so on.
    const float side = static_cast<float>(p.number / 2) * (p.number % 2 == 0 ? 1.0f : -1.0f);
    Transform& t = scene.transform(p.entity);
    t.position = t.position + rotate(t.rotation, Vec3{side * mark.spacing, 0, 0});
    scene.markDirty(p.entity);
    std::vector<Entity> own;
    scene.collectSubtree(p.entity, own);
    const auto inside = std::find_if(own.begin(), own.end(), [&](Entity c) { return scene.get<Camera>(c) != nullptr; });
    if (inside != own.end()) p.camera = *inside;
    else if (!cameraCopy_.is_null()) p.camera = p.number == 1 ? mainCamera() : scene.loadSubtree(cameraCopy_);
    if (Camera* c = scene.valid(p.camera) ? scene.get<Camera>(p.camera) : nullptr; c != nullptr && p.number != 1) c->primary = false;
    scene.updateTransforms();
}

void World::viewers(std::vector<Vec3>& out) {
    out.clear();
    for (const Player& p : players) {
        if (scene.valid(p.camera)) out.push_back(translationOf(scene.transform(p.camera).world));
    }
    CameraView view;
    if (out.empty() && activeCamera(view)) out.push_back(view.position);
}

void World::frame(float dt) {
    if (!playing_) {
        terrains.sync(scene, assets);
        shapes.sync(scene, assets);
        paths.sync(scene, assets);
        scatters.sync(scene, assets, &paths);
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
    if (session != nullptr) session->pump(*this);
    while (accumulator_ >= kTick && playing_) {
        if (session != nullptr && !session->ready(*this)) {
            accumulator_ = kTick;  // Somebody's input is still on its way.
            break;
        }
        accumulator_ -= kTick;
        tick();
    }
    if (session != nullptr) session->catchUp(*this);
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
    for (const Slip& slip : slips_) {
        if (!scene.valid(slip.entity)) continue;
        std::vector<Entity> parts;
        scene.collectSubtree(slip.entity, parts);
        for (const Entity e : parts) {
            const Transform& t = scene.transform(e);
            const Vec3 step = translationOf(t.world) - translationOf(t.previous);
            Mat4 m = t.world;
            if (lengthSquared(step) <= 9.0f) {
                for (int c = 0; c < 4; ++c) {
                    for (int r = 0; r < 4; ++r) m.m[c][r] = mathLerp(t.previous.m[c][r], t.world.m[c][r], alpha);
                }
            }
            m.m[3][0] += slip.offset.x;
            m.m[3][1] += slip.offset.y;
            m.m[3][2] += slip.offset.z;
            scene.setDisplay(e, m);
        }
    }
}

std::vector<World::Slip> World::places() {
    std::vector<Slip> out;
    for (const Entity e : interpolated_) {
        if (scene.valid(e) && scene.transform(e).parent == kNoEntity) out.push_back({e, scene.info(e).uuid, translationOf(scene.transform(e).world)});
    }
    return out;
}

void World::slipFrom(const std::vector<Slip>& before) {
    for (const Slip& b : before) {
        if (!scene.valid(b.entity) || scene.info(b.entity).uuid != b.uuid) continue;
        const Vec3 off = b.offset - translationOf(scene.transform(b.entity).world);
        const float far = lengthSquared(off);
        if (far < 1e-6f || far > 9) continue;
        const auto it = std::find_if(slips_.begin(), slips_.end(), [&](const Slip& s) { return s.entity == b.entity && s.uuid == b.uuid; });
        if (it != slips_.end()) it->offset = it->offset + off;
        else slips_.push_back({b.entity, b.uuid, off});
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

Entity World::mainCamera() {
    Pool<Camera>& pool = scene.pool<Camera>();
    int best = -1;
    for (std::size_t i = 0; i < pool.size(); ++i) {
        if (!scene.activeInHierarchy(pool.entities()[i])) continue;
        if (best < 0 || (pool.data()[i].primary && !pool.data()[static_cast<std::size_t>(best)].primary)) best = static_cast<int>(i);
    }
    return best >= 0 ? pool.entities()[static_cast<std::size_t>(best)] : kNoEntity;
}

bool World::gameCamera(CameraView& view) {
    const Player* p = playerWith(localPlayer);
    const Entity e = p != nullptr && scene.valid(p->camera) ? p->camera : mainCamera();
    if (e == kNoEntity) return false;
    cameraOf(e, view);
    return true;
}

}  // namespace orange
