#pragma once
// Particles have no state. Every tick an emitter notes how many were born, where, and with which settings. From that
// and the time that has passed, the GPU works out where each one is now. So a million of them cost the CPU as much as
// ten, they move smoothly at any frame rate, and going back in time shows the same sparks again.

#include <deque>
#include <map>
#include <vector>

#include "engine/scene/Scene.h"

namespace orange {

// What was born in one tick. Matches the GPU layout.
struct ParticleBirth {
    Vec3 origin;
    float age;     // Of the youngest one, in seconds. Below 0: not born yet at the moment that is shown.
    Quat turn;     // Up is the middle of the cone.
    Vec3 travel;   // Of the emitter during this tick.
    float step;    // How long the tick was.
    float speed, cosSpread, radius, lifetime;
    float gravity, drag, speedJitter, lifetimeJitter;
    std::uint32_t first, count, seed, look;
};

// How all particles of an emitter look. Matches the GPU layout.
struct ParticleLook {
    Vec4 start, end;
    float sizeStart, sizeEnd, glow, additive;
};

class ParticleSystem {
public:
    static constexpr std::uint32_t kMaxPerEmitter = 1u << 18;
    static constexpr std::uint32_t kMaxShown = 1u << 20;

    void update(Scene& scene, float dt);
    void clear() { emitters_.clear(); }
    void restart(Entity e) { emitters_.erase(e); }
    // What the GPU needs to show them as they were lag seconds before the last update. Returns how many there are at
    // most: those with a short life may be gone already.
    std::uint32_t write(Scene& scene, float lag, std::vector<ParticleBirth>& births, std::vector<ParticleLook>& looks, bool& ordered) const;
    std::size_t count() const;
    // The formula that the shader uses, for one of them. False if it is not alive.
    static bool place(const ParticleBirth& birth, std::uint32_t index, Vec3& position, float& aged);

private:
    struct Emitter {
        std::deque<std::pair<double, ParticleBirth>> births;  // With the time at the end of their tick.
        double time = 0;
        float debt = 0;
        std::uint32_t alive = 0;
        std::uint32_t number = 0;
        bool burstDone = false;
        bool placed = false;
        Vec3 last{};
    };
    std::map<Entity, Emitter> emitters_;  // Ordered, so that every run draws the same.
};

}  // namespace orange
