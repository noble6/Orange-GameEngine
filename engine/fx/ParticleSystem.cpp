#include "engine/fx/ParticleSystem.h"

#include <algorithm>
#include <bit>
#include <cmath>

#include "engine/physics/PhysicsWorld.h"
#include "engine/core/Calc.h"

namespace orange {
namespace {

// The same as in particles.comp.
std::uint32_t mixBits(std::uint32_t v) {
    v = v * 747796405u + 2891336453u;
    v = ((v >> ((v >> 28) + 4)) ^ v) * 277803737u;
    return (v >> 22) ^ v;
}

// How far speed (x) and gravity (y) have carried something after t seconds with drag k.
Vec2 carried(float k, float t) {
    const float kt = k * t;
    if (kt < 1e-2f) return {t * (1 - kt * (0.5f - kt / 6)), 0.5f * t * t * (1 - kt / 3)};
    const float gone = (1 - calc::exp(-kt)) / k;
    return {gone, (t - gone) / k};
}

// When something that is height above a surface and rises with speed meets it. Below 0 if not before the end.
// The height over time bends only one way, so Newton's method cannot go wrong if it starts on the right side.
float meets(float height, float speed, float fall, float k, float end) {
    float t = 0;
    if (k * speed + fall > 0) {
        if (fall <= 0) return -1;
        const Vec2 c = carried(k, end);
        if (height + speed * c.x - fall * c.y >= 0) return -1;
        t = std::min(end, (speed + std::sqrt(speed * speed + 2 * fall * height)) / fall);
        const float gone = carried(k, t).x;
        if (speed * (1 - k * gone) - fall * gone >= 0) t = end;
    } else if (speed >= 0) {
        return -1;
    }
    for (int i = 0; i < 6; ++i) {
        const Vec2 c = carried(k, t);
        const float slope = speed * (1 - k * c.x) - fall * c.x;
        if (slope >= 0) return -1;
        t = std::max(0.0f, t - (height + speed * c.x - fall * c.y) / slope);
        if (t > end * 2) return -1;
    }
    return t <= end ? t : -1;
}

// Where something is after t seconds that starts at p with speed v.
Vec3 fly(Vec3 p, Vec3 v, float t, const ParticleBirth& b, const ParticleSurface* surfaces, std::uint32_t count) {
    const float k = b.drag;
    for (int bounces = 0; count > 0 && bounces < 8; ++bounces) {
        float first = t;
        int which = -1;
        for (std::uint32_t i = 0; i < count; ++i) {
            const ParticleSurface& s = surfaces[i];
            const float height = dot(s.normal, p) - s.distance - b.keep;
            if (height < -b.keep - 0.01f) continue;  // It comes from behind.
            const float hit = meets(std::max(height, 0.0f), dot(s.normal, v), s.normal.y * b.gravity, k, first);
            if (hit < 0) continue;
            const Vec2 c = carried(k, hit);
            const Vec3 off = p + v * c.x - Vec3{0, b.gravity * c.y, 0} - s.center;
            if (std::fabs(dot(off, s.u)) > s.halfU || std::fabs(dot(off, cross(s.normal, s.u))) > s.halfV) continue;
            first = hit;
            which = static_cast<int>(i);
        }
        if (which < 0) break;
        const Vec3 n = surfaces[which].normal;
        const Vec2 c = carried(k, first);
        p = p + v * c.x - Vec3{0, b.gravity * c.y, 0};
        v = v * (1 - k * c.x) - Vec3{0, b.gravity * c.x, 0};
        const float into = std::min(dot(v, n), 0.0f);
        t -= first;
        const float back = -into * b.bounce;
        if (back < n.y * b.gravity * 0.04f || bounces == 7) return p;  // It would hardly leave it again.
        v = (v - n * into) * (1 - b.grip) + n * back;
    }
    const Vec2 c = carried(k, t);
    return p + v * c.x - Vec3{0, b.gravity * c.y, 0};
}

// Makes the list cover a piece. True if it did not before.
bool cover(std::vector<ParticleSurface>& list, const ParticleSurface& s) {
    const Vec3 v = cross(s.normal, s.u);
    for (ParticleSurface& o : list) {
        if (dot(o.normal, s.normal) < 0.999f || std::fabs(dot(o.normal, s.center) - o.distance) > 0.03f) continue;
        const Vec3 ov = cross(o.normal, o.u);
        // How much of the other one sticks out, measured along the sides of this one.
        const float hu = std::fabs(dot(s.u, o.u)) * s.halfU + std::fabs(dot(v, o.u)) * s.halfV;
        const float hv = std::fabs(dot(s.u, ov)) * s.halfU + std::fabs(dot(v, ov)) * s.halfV;
        const float cu = dot(s.center - o.center, o.u);
        const float cv = dot(s.center - o.center, ov);
        if (std::fabs(cu) > o.halfU + hu + 0.05f || std::fabs(cv) > o.halfV + hv + 0.05f) continue;  // Apart from each other.
        const float u0 = std::min(-o.halfU, cu - hu), u1 = std::max(o.halfU, cu + hu);
        const float v0 = std::min(-o.halfV, cv - hv), v1 = std::max(o.halfV, cv + hv);
        if (u1 - u0 < o.halfU * 2 + 0.01f && v1 - v0 < o.halfV * 2 + 0.01f) return false;
        // A frame around a hole or an L would be filled in, so both have to line up. Otherwise it is one more piece.
        const bool wide = v1 - v0 < o.halfV * 2 + 0.01f && hv > o.halfV - 0.01f;
        const bool high = u1 - u0 < o.halfU * 2 + 0.01f && hu > o.halfU - 0.01f;
        if (!wide && !high) continue;
        o.center += o.u * ((u0 + u1) * 0.5f) + ov * ((v0 + v1) * 0.5f);
        o.halfU = (u1 - u0) * 0.5f;
        o.halfV = (v1 - v0) * 0.5f;
        return true;
    }
    if (list.size() >= ParticleSystem::kMaxSurfaces) return false;
    list.push_back(s);
    return true;
}

}  // namespace

// Guides fly like the particles do, spread evenly, and look where they are going. All at the start, then a few in each
// tick, so that a door that opens is noticed soon.
void ParticleSystem::guide(Emitter& em, const ParticleBirth& b, const PhysicsWorld& physics) {
    constexpr int kSteps = 14;
    const std::uint32_t count = em.guided ? 4 : static_cast<std::uint32_t>(kGuides);
    em.guided = true;
    for (std::uint32_t n = 0; n < count; ++n) {
        const std::uint32_t g = em.nextGuide++ % static_cast<std::uint32_t>(kGuides);
        Surfaces& met = em.guides[g];
        met.clear();
        const float part = (static_cast<float>(g) + 0.5f) / static_cast<float>(kGuides);
        const float a = static_cast<float>(g) * 2.3999632f;  // The golden angle.
        const float z = mathLerp(1.0f, b.cosSpread, part);
        const float r = std::sqrt(std::max(0.0f, 1 - z * z));
        const float speed = b.speed * (1 - b.speedJitter * static_cast<float>(g % 3) * 0.5f);
        const float out = std::sqrt(static_cast<float>(g * 7 % kGuides) / static_cast<float>(kGuides)) * b.radius;
        const Vec3 start = b.origin + rotate(b.turn, Vec3{out * calc::cos(a * 3), 0, out * calc::sin(a * 3)});
        const Vec3 v = rotate(b.turn, Vec3{r * calc::cos(a), z, r * calc::sin(a)}) * speed;
        Vec3 from = start;
        int found = 0;
        for (int i = 1; i <= kSteps; ++i) {
            // Closer together at the start, where things are fast.
            const float f = static_cast<float>(i) / kSteps;
            const Vec3 to = fly(start, v, b.lifetime * f * (0.4f + 0.6f * f), b, met.data(), static_cast<std::uint32_t>(met.size()));
            const float way = length(to - from);
            ParticleSurface s;
            if (way > 1e-4f && physics.surface(from, (to - from) * (1 / way), way + b.keep, em.surfaces.get(), s) && found < 6 && cover(met, s)) {
                // Once more up to here, now that it is known.
                ++found;
                --i;
                continue;
            }
            from = to;
        }
    }
    Surfaces all;
    for (const Surfaces& met : em.guides) {
        for (const ParticleSurface& s : met) cover(all, s);
    }
    const auto same = [](const ParticleSurface& x, const ParticleSurface& y) { return lengthSquared(x.center - y.center) < 1e-6f && dot(x.normal, y.normal) > 0.99999f && std::fabs(x.halfU - y.halfU) + std::fabs(x.halfV - y.halfV) < 1e-3f; };
    if (em.surfaces == nullptr || !std::equal(all.begin(), all.end(), em.surfaces->begin(), em.surfaces->end(), same)) em.surfaces = std::make_shared<const Surfaces>(std::move(all));
}

void ParticleSystem::update(Scene& scene, float dt, const PhysicsWorld* physics) {
    std::erase_if(emitters_, [&](const auto& e) { return scene.get<ParticleEmitter>(e.first) == nullptr; });
    Pool<ParticleEmitter>& pool = scene.pool<ParticleEmitter>();
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Entity e = pool.entities()[i];
        const ParticleEmitter& p = pool.data()[i];
        Emitter& em = emitters_[e];

        const bool live = p.emitting && scene.activeInHierarchy(e) && (p.duration <= 0 || em.time < static_cast<double>(p.duration));
        em.time += static_cast<double>(dt);
        while (!em.births.empty() && em.time - em.births.front().time > static_cast<double>(em.births.front().birth.lifetime)) {
            em.alive -= em.births.front().birth.count;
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
        b.cosSpread = calc::cos(radians(p.spread));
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
        b.surfaces = 0;
        b.bounce = std::clamp(p.bounce, 0.0f, 1.0f);
        b.grip = std::clamp(p.grip, 0.0f, 1.0f);
        b.keep = std::min(p.sizeStart * 0.5f, 0.2f);
        if (p.collide && physics != nullptr) guide(em, b, *physics);
        else em.surfaces = nullptr;
        em.alive += count;
        em.births.push_back({em.time, b, em.surfaces});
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
        const auto look = static_cast<std::uint32_t>(looks.size());
        looks.emplace_back();
        const Surfaces* sent = nullptr;
        std::uint32_t where = 0;
        for (const auto& [time, birth, surfaces] : em.births) {
            if (total + birth.count > kMaxShown) break;
            ParticleBirth b = birth;
            b.age = static_cast<float>(em.time - time) - lag;
            b.first = total;
            b.look = look;
            if (surfaces != nullptr && !surfaces->empty()) {
                if (surfaces.get() != sent) {  // Most births share them with the one before.
                    where = static_cast<std::uint32_t>(looks.size()) * 32 + static_cast<std::uint32_t>(surfaces->size());
                    for (const ParticleSurface& s : *surfaces) looks.push_back(std::bit_cast<ParticleLook>(s));
                    sent = surfaces.get();
                }
                b.surfaces = where;
            }
            total += b.count;
            births.push_back(b);
        }
        ordered |= !p->additive;
        looks[look] = {p->colorStart, p->colorEnd, p->sizeStart, p->sizeEnd, p->glow, p->additive ? 1.0f : 0.0f};
    }
    return total;
}

bool ParticleSystem::place(const ParticleBirth& b, std::uint32_t index, Vec3& position, float& aged, const std::vector<ParticleLook>* looks) {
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
    const Vec3 start = b.origin - b.travel * early + rotate(b.turn, Vec3{out * calc::cos(around), 0, out * calc::sin(around)});
    const Vec3 v = rotate(b.turn, Vec3{r * calc::cos(a), z, r * calc::sin(a)}) * speed;
    std::array<ParticleSurface, kMaxSurfaces> surfaces;
    const std::uint32_t count = looks != nullptr ? b.surfaces % 32 : 0;
    for (std::uint32_t i = 0; i < count; ++i) surfaces[i] = std::bit_cast<ParticleSurface>((*looks)[b.surfaces / 32 + i]);
    position = fly(start, v, t, b, surfaces.data(), count);
    return true;
}

}  // namespace orange
