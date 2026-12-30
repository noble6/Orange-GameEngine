#include "engine/runtime/World.h"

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
    input.reset();
    input.wantMouseLock = false;
    scene.seedUuids(seed);
    scene.updateTransforms();
    particles.clear();
    physics.start(scene, &assets);
    scripts.start(seed);
    audio.setPaused(false);
}

void World::stopPlay() {
    if (!playing_) return;
    playing_ = false;
    scripts.stop();
    physics.stop();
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

Entity World::instantiate(const std::string& name, const Vec3* position, const Quat* rotation) {
    auto it = prefabs_.find(name);
    if (it == prefabs_.end()) {
        Json json;
        const std::string ext = std::filesystem::path(name).extension().string();
        if (ext == ".prefab") {
            std::ifstream in(assets.resolve(name));
            json = in ? Json::parse(in, nullptr, false) : Json();
        } else {
            json = assets.importModel(name);
        }
        if (!json.is_object()) {
            ORANGE_ERROR("Cannot load prefab %s", name.c_str());
            return kNoEntity;
        }
        it = prefabs_.emplace(name, std::move(json)).first;
    }
    const Entity e = scene.loadSubtree(it->second);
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
    const std::size_t firstMoved = scene.moved().size();

    debugLines.vertices.clear();
    ui.clear();
    {
        ORANGE_PROFILE("scripts");
        scripts.update(kTick);
    }
    flushDestroyed();
    {
        ORANGE_PROFILE("physics");
        physics.step(scene, kTick);
    }
    animation.advance(scene, assets, kTick);
    {
        ORANGE_PROFILE("collision events");
        scripts.dispatch(physics.events());
    }
    flushDestroyed();
    scene.updateTransforms();
    {
        ORANGE_PROFILE("particles");
        particles.update(scene, kTick);
    }
    startAudio();
    input.endTick();
    time += kTick;
    ++ticks;

    const std::vector<Entity>& moved = scene.moved();
    interpolated_.assign(moved.begin() + static_cast<std::ptrdiff_t>(firstMoved), moved.end());

    if (!nextScene_.empty()) {
        const std::string path = std::move(nextScene_);
        nextScene_.clear();
        stopPlay();
        if (scene.loadFile(assets.resolve(path).string())) {
            startPlay(seed_);
        } else {
            quitRequested = true;
        }
    }
}

void World::frame(float dt) {
    if (!playing_) {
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
    return true;
}

}  // namespace orange
