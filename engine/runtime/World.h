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
#include "engine/terrain/PathSystem.h"
#include "engine/terrain/ScatterSystem.h"
#include "engine/terrain/TerrainSystem.h"
#include "engine/geometry/ShapeParts.h"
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
class Session;
class Finder;
class MeetingList;
struct FoundGame;
struct WorldState;

class World {
public:
    // Somebody who plays along, here or on another machine.
    struct Player {
        int number = 0;
        Input input;
        float aspect = 16.0f / 9.0f;
        Entity entity = kNoEntity;
        Entity camera = kNoEntity;
        // How far from their true places this player saw the others when this tick's keys were pressed, by number.
        std::array<Vec3, 9> seen{};
    };
    // Like Physics.raycast, but the other players are where the one whose script this is saw them, at most so far off.
    // off: how far the one that was hit was from there.
    bool aim(Entity script, const Vec3& origin, const Vec3& direction, float distance, RayHit& hit, Entity ignore, float most, Vec3& off);
    Vec3 shownAt(Entity e);  // On the screen after this tick, which may still slide to where it is.
    bool aims = false;         // Whether scripts use this. Only then the places are sent.
    std::uint32_t aimed = 0;   // In this tick: a bit for each player.
    static constexpr float kTick = 1.0f / 60.0f;

    World() : scripts(*this) {
        animation.ragdolls = &ragdolls;
        animation.limbs = &limbs;
        scene.prefabs = [this](const std::string& file) { return prefabEntities(file); };
    }

    // For a game: zones are packed up while the file is read, and only what is near is ever there. The editor and whoever
    // needs all of a scene uses scene.loadFile.
    bool loadScene(const std::string& path);
    void startPlay(unsigned seed = 1234);
    void stopPlay(bool keepMusic = false);
    void frame(float dt);  // Real time: runs as many ticks as needed.
    void tick();           // Exactly one tick.

    bool playing() const { return playing_; }
    // How far the drawn picture trails the last simulation tick, in seconds.
    float displayLag() const { return playing_ && !paused ? std::max(0.0f, kTick - accumulator_) : 0.0f; }
    bool activeCamera(CameraView& view);
    // Where the game is looked at from, by everyone who plays. The same on all of their machines.
    void viewers(std::vector<Vec3>& out);

    // Empty unless several people play together, see Session.
    std::vector<Player> players;
    // What a script asked for. Whoever runs the world does it between two ticks, see player/main.cpp.
    struct Wish {
        enum { Nothing, Host, Join, Leave } what = Nothing;
        std::string address;  // Or the scene to host.
        int port = 0;
        std::string title{};  // Of the game to host.
        std::string password{};
        int online = 0;  // Session::Online.
    } wish;
    // Games in the local network, while nobody plays together here. For the menu.
    std::vector<FoundGame> findGames(const std::vector<int>& ports, bool online = false);  // Online: also at the relay.
    std::string relay;  // Of the project.
    std::string sessionTrouble;  // Why the last one did not start or ended.
    int localPlayer = 0;  // The number of the one in front of this screen.
    Session* session = nullptr;
    Player* playerOf(Entity e);  // Whose entity this is or belongs to. Null if it is nobody's.
    Player* playerWith(int number);
    // What the script of this entity listens to.
    Input& inputFor(Entity e) { Player* p = playerOf(e); return p != nullptr ? p->input : (players.empty() ? input : players.front().input); }
    float aspectFor(Entity e) { Player* p = playerOf(e); return p != nullptr ? p->aspect : (players.empty() ? aspect : players.front().aspect); }
    // False for the menus and sounds of somebody else.
    bool shownHere(Entity e) { Player* p = playerOf(e); return p == nullptr || p->number == localPlayer; }
    Entity mainCamera();  // The first one, or the one marked as primary.
    void addPlayer(int number, const Json& actions);
    void removePlayer(int number);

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
        models_ = assets.modelVersion;
        scatters.replant();
        paths.renew();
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
    ShapeParts shapes;
    ScatterSystem scatters;
    PathSystem paths;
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

    // Between two ticks. False if this cannot be done.
    bool keep(WorldState& out) const;
    // sounds: what is heard goes on, as this is only to do a few ticks again. See Session.
    void putBack(const WorldState& state, bool sounds = false);
    struct SourceVoice {
        std::uint32_t id = 0;
        float volume = 0;
        float pitch = 0;
    };
    struct Private {
        Json playerCopy, cameraCopy;
        std::vector<Entity> interpolated, destroyQueue;
        std::string nextScene;
        int sinceSave = 0;
        unsigned seed = 0;
        std::unordered_map<Entity, SourceVoice> voices;
    };

private:
    friend class Session;
    std::shared_ptr<Finder> finder_;
    std::shared_ptr<MeetingList> list_;
    std::uint64_t content_ = 0;
    bool guessing_ = false;  // This tick may be taken back, so the scene is not changed in it.
    // Where things are drawn beside their place, after it turned out to be another one. Goes away within moments.
    struct Slip {
        Entity entity;
        std::uint64_t uuid;
        Vec3 offset;
    };
    std::vector<Slip> slips_;
    std::vector<Slip> places();  // Of everything that is in motion.
    void slipFrom(const std::vector<Slip>& before);
    void placePlayer(Player& player);
    void endInput();
    Json playerCopy_;  // The player and the camera as they are in the scene.
    Json cameraCopy_;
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
    std::uint64_t models_ = 1;  // How often models had been read again by then.
    std::vector<std::string> loadingPrefabs_;
    std::unordered_map<Entity, SourceVoice> voices_;  // Of every AudioSource, 0 if it is silent.
    std::vector<std::pair<Entity, std::uint32_t>> carried_;  // Sounds that go where an entity goes.
};

}  // namespace orange
