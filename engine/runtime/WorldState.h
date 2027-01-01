#pragma once
// Everything that a running game is, at one moment. Put back, the game goes on from there as it did the first time:
// bodies, characters, scripts with their variables and waiting tasks, zones, sequences and particles.

#include <memory>

#include "engine/runtime/World.h"

namespace orange {

struct WorldState {
    std::size_t bytes() const;  // About how much memory it takes.

    Scene scene;
    PhysicsWorld physics;
    ParticleSystem particles;
    TerrainSystem terrains;
    ShapeParts shapes;
    ScatterSystem scatters;
    PathSystem paths;
    NavSystem::State navigation;
    SequenceSystem sequences;
    RagdollSystem ragdolls;
    ZoneSystem zones;
    LimbSystem limbs;
    ScriptEngine::State scripts;
    Input input;
    Json saves;
    std::vector<World::Player> players;
    LineList debugLines;
    std::vector<UiItem> ui;
    std::string music;
    float musicVolume = 1;
    std::uint32_t sounds = 1;
    bool gamePaused = false;
    float aspect = 1, timeScale = 1;
    double time = 0;
    std::uint64_t ticks = 0;
    World::Private own;
};

}  // namespace orange
