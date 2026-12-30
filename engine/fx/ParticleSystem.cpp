#include "engine/fx/ParticleSystem.h"

#include <algorithm>
#include <cmath>

namespace orange {
namespace {

// The same as in particles.comp.
std::uint32_t mixBits(std::uint32_t v) {
    v = v * 747796405u + 2891336453u;
    v = ((v >> ((v >> 28) + 4)) ^ v) * 277803737u;
    return (v >> 22) ^ v;
}

}  // namespace

void ParticleSystem::update(Scene& scene, float dt) {
    std::erase_if(emitters_, [&](const auto& e) { return scene.get<ParticleEmitter>(e.first) == nullptr; });
    Pool<ParticleEmitter>& pool = scene.pool<ParticleEmitter>();
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Entity e = pool.entities()[i];
        const ParticleEmitter& p = pool.data()[i];
        Emitter& em = emitters_[e];

        const bool live = p.emitting && scene.activeInHierarchy(e) && (p.duration <= 0 || em.time < static_cast<double>(p.duration));
        em.time += static_cast<double>(dt);
        while (!em.births.empty() && em.time - em.births.front().first > static_cast<double>(em.births.front().second.lifetime)) {
            em.alive -= em.births.front().second.count;
            em.births.pop_front();
        }

        Vec3 origin;
        Quat turn;
        Vec3 scale;
        decomposeTransform(scene.transform(e).world, origin, turn, scale);
        Vec3 travel = em.placed ? origin - em.last : Vec3{};
        if (lengthSquared(travel) > 25) travel = Vec3{};  // It was put somewhere else and did not fly there.
        em.last = origin;
        em.placed = true;
        if (!live) continue;

        em.debt += p.rate * dt;
        if (!em.burstDone) {
            em.debt += p.burst;
            em.burstDone = true;
        }
        const std::uint32_t count = std::min(static_cast<std::uint32_t>(std::max(em.debt, 0.0f)), kMaxPerEmitter - em.alive);
        em.debt = std::min(em.debt - static_cast<float>(count), 1.0f);
        if (count == 0) continue;
        ParticleBirth b;
        b.origin = origin;
        b.age = 0;
        b.turn = turn;
        b.travel = travel;
        b.step = dt;
        b.speed = p.speed;
        b.cosSpread = std::cos(radians(p.spread));
        b.radius = p.radius;
        b.lifetime = std::max(p.lifetime, 0.01f);
        b.gravity = p.gravity;
        b.drag = p.drag;
        b.speedJitter = p.speedJitter;
        b.lifetimeJitter = p.lifetimeJitter;
        b.first = 0;
        b.count = count;
        b.seed = mixBits(static_cast<std::uint32_t>(scene.info(e).uuid ^ (scene.info(e).uuid >> 32)) + ++em.number);
        b.look = 0;
        em.alive += count;
        em.births.emplace_back(em.time, b);
    }
}

std::size_t ParticleSystem::count() const {
    std::size_t n = 0;
    for (const auto& [e, em] : emitters_) n += em.alive;
    return n;
}

std::uint32_t ParticleSystem::write(Scene& scene, float lag, std::vector<ParticleBirth>& births, std::vector<ParticleLook>& looks, bool& ordered) const {
    births.clear();
    looks.clear();
    ordered = false;
    std::uint32_t total = 0;
    for (const auto& [e, em] : emitters_) {
        const ParticleEmitter* p = scene.get<ParticleEmitter>(e);
        if (p == nullptr || em.births.empty()) continue;
        for (const auto& [time, birth] : em.births) {
            if (total + birth.count > kMaxShown) break;
            ParticleBirth b = birth;
            b.age = static_cast<float>(em.time - time) - lag;
            b.first = total;
            b.look = static_cast<std::uint32_t>(looks.size());
            total += b.count;
            births.push_back(b);
        }
        ordered |= !p->additive;
        looks.push_back({p->colorStart, p->colorEnd, p->sizeStart, p->sizeEnd, p->glow, p->additive ? 1.0f : 0.0f});
    }
    return total;
}

bool ParticleSystem::place(const ParticleBirth& b, std::uint32_t index, Vec3& position, float& aged) {
    std::uint32_t state = mixBits(b.seed + index);
    const auto random = [&] {
        state = mixBits(state);
        return static_cast<float>(state >> 8) / 16777216.0f;
    };
    const float early = random();
    const float t = b.age + early * b.step;
    const float life = std::max(0.01f, b.lifetime * (1 - b.lifetimeJitter * random()));
    aged = t / life;
    if (t < 0 || t >= life) return false;
    const float z = mathLerp(b.cosSpread, 1.0f, random());
    const float a = random() * 2 * kPi;
    const float r = std::sqrt(std::max(0.0f, 1 - z * z));
    const float around = random() * 2 * kPi;
    const float out = std::sqrt(random()) * b.radius;
    const float speed = b.speed * (1 - b.speedJitter * random());
    const Vec3 start = b.origin - b.travel * early + rotate(b.turn, Vec3{out * std::cos(around), 0, out * std::sin(around)});
    const Vec3 v = rotate(b.turn, Vec3{r * std::cos(a), z, r * std::sin(a)}) * speed;
    // Drag slows it down towards the speed at which gravity and drag are equal.
    const float k = b.drag;
    if (k * t > 1e-3f) {
        const float gone = (1 - std::exp(-k * t)) / k;
        position = start + v * gone - Vec3{0, b.gravity * (t - gone) / k, 0};
    } else {
        position = start + v * t - Vec3{0, 0.5f * b.gravity * t * t, 0};
    }
    return true;
}

}  // namespace orange
