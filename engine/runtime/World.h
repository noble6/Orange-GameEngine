#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "engine/anim/Limbs.h"
#include "engine/anim/Ragdoll.h"
#include "engine/anim/Sequence.h"
#include "engine/assets/AssetLibrary.h"
#include "engine/audio/Acoustics.h"
#include "engine/audio/AudioEngine.h"
#include "engine/fx/ParticleSystem.h"
#include "engine/physics/PhysicsWorld.h"
#include "engine/runtime/DrawLists.h"
#include "engine/runtime/Input.h"
#include "engine/runtime/SaveData.h"
#include "engine/runtime/Tape.h"
#include "engine/nav/Navigation.h"
#include "engine/terrain/ScatterSystem.h"
#include "engine/terrain/TerrainSystem.h"
#include "engine/runtime/Zones.h"
#include "engine/scene/Scene.h"
#include "engine/script/ScriptEngine.h"

namespace orange {

struct CameraView {
    Vec3 position{0, 2, 8};
    Quat rotation{};
    float fov = 60.0f;
    float nearPlane = 0.1f;
    float focus = 0.0f;
    float focusBlur = 0.0f;
    float motionBlur = 0.0f;
};

// A scene plus everything needed to run it. The simulation advances in fixed 60 Hz ticks; drawing
// interpolates between the last two, so motion is smooth at any refresh rate and runs stay reproducible.
class World {
public:
    static constexpr float kTick = 1.0f / 60.0f;

    World() : scripts(*this) {
        animation.ragdolls = &ragdolls;
        animation.limbs = &limbs;
        scene.prefabs = [this](const std::string& file) { return prefabEntities(file); };
    }

    void startPlay(unsigned seed = 1234);
    void stopPlay(bool keepMusic = false);
    void frame(float dt);  // Real time: runs as many ticks as needed.
    void tick();           // Exactly one tick.

    bool playing() const { return playing_; }
    // How far the drawn picture trails the last simulation tick, in seconds.
    float displayLag() const { return playing_ && !paused ? std::max(0.0f, kTick - accumulator_) : 0.0f; }
    bool activeCamera(CameraView& view);

    // A linked instance follows later edits of the prefab. Games spawn plain copies, which is faster.
    Entity instantiate(const std::string& prefab, const Vec3* position = nullptr, const Quat* rotation = nullptr, bool linked = false);
    // Every entity of a prefab with all of its fields, instances inside it included. Null if it cannot be read.
    const Json* prefabEntities(const std::string& file);
    // The same, but entities of instances inside it keep their links. Reads the file every time.
    Json readPrefab(const std::string& file);
    // True once a prefab that is in use was edited or removed. Then clearPrefabCache() makes room for the new one.
    bool prefabsChanged() const;
    const std::unordered_map<std::string, Json>& loadedPrefabs() const { return sources_; }
    void requestDestroy(Entity e) { destroyQueue_.push_back(e); }
    void requestScene(const std::string& path) { nextScene_ = path; }
    void clearPrefabCache() {
        prefabs_.clear();
        sources_.clear();
        sourceTimes_.clear();
        scatters.replant();
    }

    Scene scene;
    AssetLibrary assets;
    PhysicsWorld physics;
    AudioEngine audio;
    Acoustics acoustics;
    void startSource(Entity e);  // Plays an AudioSource, from the beginning.
    void stopSource(Entity e, float fade);
    void carry(Entity e, std::uint32_t voice) { carried_.emplace_back(e, voice); }
    ParticleSystem particles;
    AnimationSystem animation;
    TerrainSystem terrains;
    ScatterSystem scatters;
    NavSystem navigation;
    SequenceSystem sequences;
    RagdollSystem ragdolls;
    ZoneSystem zones;
    LimbSystem limbs;
    Input input;
    ScriptEngine scripts;

    SaveData saves;
    bool gamePaused = false;  // By the game itself: only gui() functions of scripts run.
    LineList debugLines;
    std::vector<UiItem> ui;
    float aspect = 16.0f / 9.0f;
    bool paused = false;
    float timeScale = 1.0f;
    double time = 0.0;
    std::uint64_t ticks = 0;
    bool quitRequested = false;
    Tape* tape = nullptr;  // Records or replays the input, if there is one.
    // Where everything is, as one number. Equal runs give equal numbers.
    std::uint64_t fingerprint();

    void flushDestroyed();  // Carries out requestDestroy now.

private:
    void startAudio();

    bool playing_ = false;
    unsigned seed_ = 1234;
    float accumulator_ = 0.0f;
    std::vector<Entity> interpolated_;
    std::vector<Entity> destroyQueue_;
    void changeScene();
    void simulate();
    void cameraOf(Entity e, CameraView& view);
    bool gameCamera(CameraView& view);
    int sinceSave_ = 0;
    std::string nextScene_;
    std::unordered_map<std::string, Json> prefabs_;  // To spawn from.
    std::unordered_map<std::string, Json> sources_;  // To compare instances with. Null when missing.
    std::unordered_map<std::string, std::filesystem::file_time_type> sourceTimes_;
    std::vector<std::string> loadingPrefabs_;
    struct SourceVoice {
        std::uint32_t id = 0;
        float volume = 0;
        float pitch = 0;
    };
    std::unordered_map<Entity, SourceVoice> voices_;  // Of every AudioSource, 0 if it is silent.
    std::vector<std::pair<Entity, std::uint32_t>> carried_;  // Sounds that go where an entity goes.
};

}  // namespace orange
