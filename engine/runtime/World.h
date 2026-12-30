#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "engine/assets/AssetLibrary.h"
#include "engine/audio/AudioEngine.h"
#include "engine/fx/ParticleSystem.h"
#include "engine/physics/PhysicsWorld.h"
#include "engine/runtime/DrawLists.h"
#include "engine/runtime/Input.h"
#include "engine/scene/Scene.h"
#include "engine/script/ScriptEngine.h"

namespace orange {

struct CameraView {
    Vec3 position{0, 2, 8};
    Quat rotation{};
    float fov = 60.0f;
    float nearPlane = 0.1f;
};

// A scene plus everything needed to run it. The simulation advances in fixed 60 Hz ticks; drawing
// interpolates between the last two, so motion is smooth at any refresh rate and runs stay reproducible.
class World {
public:
    static constexpr float kTick = 1.0f / 60.0f;

    World() : scripts(*this) {}

    void startPlay(unsigned seed = 1234);
    void stopPlay();
    void frame(float dt);  // Real time: runs as many ticks as needed.
    void tick();           // Exactly one tick.

    bool playing() const { return playing_; }
    // How far the drawn picture trails the last simulation tick, in seconds.
    float displayLag() const { return playing_ && !paused ? std::max(0.0f, kTick - accumulator_) : 0.0f; }
    bool activeCamera(CameraView& view);

    Entity instantiate(const std::string& prefab, const Vec3* position = nullptr, const Quat* rotation = nullptr);
    void requestDestroy(Entity e) { destroyQueue_.push_back(e); }
    void requestScene(const std::string& path) { nextScene_ = path; }
    void clearPrefabCache() { prefabs_.clear(); }

    Scene scene;
    AssetLibrary assets;
    PhysicsWorld physics;
    AudioEngine audio;
    ParticleSystem particles;
    AnimationSystem animation;
    Input input;
    ScriptEngine scripts;

    LineList debugLines;
    std::vector<UiItem> ui;
    float aspect = 16.0f / 9.0f;
    bool paused = false;
    float timeScale = 1.0f;
    double time = 0.0;
    std::uint64_t ticks = 0;
    bool quitRequested = false;

private:
    void flushDestroyed();
    void startAudio();

    bool playing_ = false;
    unsigned seed_ = 1234;
    float accumulator_ = 0.0f;
    std::vector<Entity> interpolated_;
    std::vector<Entity> destroyQueue_;
    std::string nextScene_;
    std::unordered_map<std::string, Json> prefabs_;
    std::unordered_map<Entity, std::uint32_t> voices_;
};

}  // namespace orange
