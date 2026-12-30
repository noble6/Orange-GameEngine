#include "engine/fx/ParticleSystem.h"

#include <algorithm>

namespace orange {
namespace {
constexpr std::size_t kMaxPerEmitter = 20000;
}

float ParticleSystem::random() {
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    return static_cast<float>(rng_ >> 8) / 16777216.0f;
}

void ParticleSystem::update(Scene& scene, float dt) {
    for (auto it = emitters_.begin(); it != emitters_.end();) {
        it = scene.get<ParticleEmitter>(it->first) == nullptr ? emitters_.erase(it) : std::next(it);
    }
    Pool<ParticleEmitter>& pool = scene.pool<ParticleEmitter>();
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Entity e = pool.entities()[i];
        const ParticleEmitter& p = pool.data()[i];
        Emitter& em = emitters_[e];

        const float dragFactor = std::exp(-p.drag * dt);
        std::size_t kept = 0;
        for (Particle& q : em.particles) {
            q.age += dt;
            if (q.age >= q.life) continue;
            q.velocity.y -= p.gravity * dt;
            q.velocity = q.velocity * dragFactor;
            q.position += q.velocity * dt;
            em.particles[kept++] = q;
        }
        em.particles.resize(kept);

        const bool live = p.emitting && scene.activeInHierarchy(e) && (p.duration <= 0 || em.time < p.duration);
        if (!live) {
            em.time += dt;
            continue;
        }
        em.time += dt;
        em.debt += p.rate * dt;
        if (!em.burstDone) {
            em.debt += p.burst;
            em.burstDone = true;
        }
        const Mat4& world = scene.transform(e).world;
        const Vec3 origin{world.m[3][0], world.m[3][1], world.m[3][2]};
        const Vec3 up = normalizedOrZero(transformDirection(world, Vec3{0, 1, 0}));
        const Vec3 side = normalizedOrZero(std::fabs(up.y) > 0.99f ? cross(up, Vec3{1, 0, 0}) : cross(up, Vec3{0, 1, 0}));
        const Vec3 other = cross(up, side);
        const float cosSpread = std::cos(radians(p.spread));
        while (em.debt >= 1.0f && em.particles.size() < kMaxPerEmitter) {
            em.debt -= 1.0f;
            const float z = mathLerp(cosSpread, 1.0f, random());
            const float a = random() * 2 * kPi;
            const float r = std::sqrt(std::max(0.0f, 1 - z * z));
            const Vec3 direction = up * z + side * (r * std::cos(a)) + other * (r * std::sin(a));
            const float b = random() * 2 * kPi;
            const float rr = std::sqrt(random()) * p.radius;
            Particle q;
            q.position = origin + side * (rr * std::cos(b)) + other * (rr * std::sin(b));
            q.velocity = direction * (p.speed * (1 - p.speedJitter * random()));
            q.life = std::max(0.01f, p.lifetime * (1 - p.lifetimeJitter * random()));
            q.age = random() * dt;
            em.particles.push_back(q);
        }
        em.debt = std::min(em.debt, 1.0f);
    }
}

void ParticleSystem::clear() {
    emitters_.clear();
    rng_ = ParticleSystem().rng_;  // The same sparks in every run.
}

void ParticleSystem::restart(Entity e) {
    emitters_.erase(e);
}

std::size_t ParticleSystem::count() const {
    std::size_t n = 0;
    for (const auto& [e, em] : emitters_) n += em.particles.size();
    return n;
}

void ParticleSystem::gather(Scene& scene, const Vec3& eye, std::vector<ParticleInstance>& out) const {
    out.clear();
    for (const auto& [e, em] : emitters_) {
        const ParticleEmitter* p = scene.get<ParticleEmitter>(e);
        if (p == nullptr) continue;
        for (const Particle& q : em.particles) {
            const float t = q.age / q.life;
            const float alpha = mathLerp(p->colorStart.w, p->colorEnd.w, t);
            const float k = alpha * p->glow;
            out.push_back(ParticleInstance{q.position, mathLerp(p->sizeStart, p->sizeEnd, t),
                                           Vec4{mathLerp(p->colorStart.x, p->colorEnd.x, t) * k, mathLerp(p->colorStart.y, p->colorEnd.y, t) * k,
                                                mathLerp(p->colorStart.z, p->colorEnd.z, t) * k, p->additive ? 0.0f : alpha}});
        }
    }
    // Purely additive particles do not depend on order; skip the sort when nothing needs it.
    const bool ordered = std::any_of(out.begin(), out.end(), [](const ParticleInstance& p) { return p.color.w > 0; });
    if (ordered) {
        std::sort(out.begin(), out.end(), [&](const ParticleInstance& a, const ParticleInstance& b) {
            return distanceSquared(a.position, eye) > distanceSquared(b.position, eye);
        });
    }
}

}  // namespace orange
