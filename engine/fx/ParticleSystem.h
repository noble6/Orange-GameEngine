#pragma once
// Particles have no state. Every tick an emitter notes how many were born, where, and with which settings. From that
// and the time that has passed, the GPU works out where each one is now. So a million of them cost the CPU as much as
// ten, they move smoothly at any frame rate, and going back in time shows the same sparks again.
//
// Bouncing works the same way. A few guides fly ahead of the particles and note what flat pieces of the world are in
// reach. They belong to the birth, and the moment in which a particle meets one of them follows from the formula.

#include <array>
#include <deque>
#include <map>
#include <memory>
#include <vector>

#include "engine/scene/Scene.h"

namespace orange {

class PhysicsWorld;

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
    std::uint32_t surfaces;  // Where they start among the looks, times 32, and how many there are.
    float bounce, grip;      // What is left of the speed into a surface, and what is lost along it.
    float keep;              // Distance of the middle of a particle to what it lies on.
};

// How all particles of an emitter look. Matches the GPU layout.
struct ParticleLook {
    Vec4 start, end;
    float sizeStart, sizeEnd, glow, additive;
};

// A flat piece that particles bounce off, a rectangle. Sent in the same list as the looks, and as large as one.
struct ParticleSurface {
    Vec3 normal;
    float distance;  // Of its plane, along the normal.
    Vec3 center;
    float halfU;
    Vec3 u;          // Along one side. The other one is at right angles to this and to the normal.
    float halfV;
};
static_assert(sizeof(ParticleSurface) == sizeof(ParticleLook) && sizeof(ParticleBirth) == 112);

class ParticleSystem {
public:
    static constexpr std::uint32_t kMaxPerEmitter = 1u << 18;
    static constexpr std::uint32_t kMaxShown = 1u << 20;

    static constexpr std::size_t kMaxSurfaces = 16;

    // Without physics nothing is in the way.
    void update(Scene& scene, float dt, const PhysicsWorld* physics = nullptr);
    void clear() { emitters_.clear(); }
    void restart(Entity e) { emitters_.erase(e); }
    // What the GPU needs to show them as they were lag seconds before the last update. Returns how many there are at
    // most: those with a short life may be gone already.
    std::uint32_t write(Scene& scene, float lag, std::vector<ParticleBirth>& births, std::vector<ParticleLook>& looks, bool& ordered) const;
    std::size_t count() const;
    // The formula that the shader uses, for one of them. False if it is not alive. Surfaces are found among the looks.
    static bool place(const ParticleBirth& birth, std::uint32_t index, Vec3& position, float& aged, const std::vector<ParticleLook>* looks = nullptr);

private:
    using Surfaces = std::vector<ParticleSurface>;
    static constexpr std::size_t kGuides = 32;
    struct Born {
        double time;  // At the end of their tick.
        ParticleBirth birth;
        std::shared_ptr<const Surfaces> surfaces;
    };
    struct Emitter {
        std::deque<Born> births;
        std::array<Surfaces, kGuides> guides;  // What each of them met the last time.
        std::shared_ptr<const Surfaces> surfaces;
        std::uint32_t nextGuide = 0;
        bool guided = false;
        double time = 0;
        float debt = 0;
        std::uint32_t alive = 0;
        std::uint32_t number = 0;
        bool burstDone = false;
        bool placed = false;
        Vec3 last{};
    };
    static void guide(Emitter& em, const ParticleBirth& b, const PhysicsWorld& physics);

    std::map<Entity, Emitter> emitters_;  // Ordered, so that every run draws the same.
};

}  // namespace orange
