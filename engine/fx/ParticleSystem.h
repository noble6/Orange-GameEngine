#pragma once

#include <unordered_map>
#include <vector>

#include "engine/scene/Scene.h"

namespace orange {

// Matches the GPU layout.
struct ParticleInstance {
    Vec3 position;
    float size;
    Vec4 color;  // rgb is premultiplied HDR color, w is coverage (0 for additive).
};

class ParticleSystem {
public:
    void update(Scene& scene, float dt);
    void clear();
    void restart(Entity e);
    // Back to front from the eye.
    void gather(Scene& scene, const Vec3& eye, std::vector<ParticleInstance>& out) const;
    std::size_t count() const;

private:
    struct Particle {
        Vec3 position;
        Vec3 velocity;
        float age;
        float life;
    };
    struct Emitter {
        std::vector<Particle> particles;
        float debt = 0.0f;
        float time = 0.0f;
        bool burstDone = false;
    };
    float random();

    std::unordered_map<Entity, Emitter> emitters_;
    std::uint32_t rng_ = 0x9E3779B9u;
};

}  // namespace orange
