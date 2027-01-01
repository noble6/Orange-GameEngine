#include "engine/runtime/WorldState.h"

namespace orange {

std::size_t WorldState::bytes() const {
    // Components with their texts, and a body with its contacts, come to about this.
    return scripts.image.bytes.size() + scene.entityCount() * 1200 + physics.bodyCount() * 1200;
}

bool World::keep(WorldState& s) const {
    if (!playing_ || !scripts.keep(s.scripts)) return false;
    s.scene.copyFrom(scene);
    s.physics = physics;
    s.particles = particles;
    s.terrains = terrains;
    s.shapes = shapes;
    s.scatters = scatters;
    s.paths = paths;
    navigation.keep(s.navigation);
    s.sequences = sequences;
    s.ragdolls = ragdolls;
    s.zones = zones;
    s.limbs = limbs;
    s.input = input;
    s.saves = saves.values;
    s.players = players;
    s.debugLines = debugLines;
    s.ui = ui;
    s.sounds = audio.ids();
    s.music = audio.playingMusic(&s.musicVolume);
    s.gamePaused = gamePaused;
    s.aspect = aspect;
    s.timeScale = timeScale;
    s.time = time;
    s.ticks = ticks;
    s.own = {playerCopy_, cameraCopy_, interpolated_, destroyQueue_, nextScene_, sinceSave_, seed_, voices_};
    return true;
}

void World::putBack(const WorldState& s, bool sounds) {
    playing_ = true;
    scripts.putBack(s.scripts);
    scene.copyFrom(s.scene);
    scene.consumeMoved();
    physics = s.physics;
    particles = s.particles;
    terrains = s.terrains;
    shapes = s.shapes;
    scatters = s.scatters;
    paths = s.paths;
    navigation.putBack(s.navigation);
    sequences = s.sequences;
    ragdolls = s.ragdolls;
    zones = s.zones;
    limbs = s.limbs;
    input = s.input;
    saves.values = s.saves;
    players = s.players;
    debugLines = s.debugLines;
    ui = s.ui;
    gamePaused = s.gamePaused;
    aspect = s.aspect;
    timeScale = s.timeScale;
    time = s.time;
    ticks = s.ticks;
    if (!sounds) accumulator_ = 0;
    quitRequested = false;
    wish = {};
    playerCopy_ = s.own.playerCopy;
    cameraCopy_ = s.own.cameraCopy;
    interpolated_ = s.own.interpolated;
    destroyQueue_ = s.own.destroyQueue;
    nextScene_ = s.own.nextScene;
    sinceSave_ = s.own.sinceSave;
    seed_ = s.own.seed;
    if (sounds) {
        voices_ = s.own.voices;
        audio.setIds(s.sounds);
        return;
    }
    slips_.clear();
    // Sounds are not wound back. What goes on and on is started again, and what was short is over.
    audio.stopAll(true);
    carried_.clear();
    voices_.clear();
    static std::uint32_t apart = 1u << 31;  // Scripts may know the numbers of sounds, so theirs go on as they did.
    audio.setIds(apart);
    for (const auto& [e, voice] : s.own.voices) {
        voices_[e] = {};
        const AudioSource* a = scene.get<AudioSource>(e);
        if (voice.id != 0 && a != nullptr && a->loop) startSource(e);
    }
    float volume = 1;
    if (audio.playingMusic(&volume) != s.music) audio.music(s.music, s.musicVolume, 0.3f);
    apart = audio.ids();
    audio.setIds(s.sounds);
}

}  // namespace orange
