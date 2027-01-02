#include "engine/water/Water.h"
#include "engine/core/Calc.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace orange {

std::array<Wave, kWaves> wavesOf(const Water& w, double time) {
    // Offsets of the direction in degrees, and phases, so that the pattern never lines up.
    static constexpr float kTurn[kWaves] = {0, 24, -31, 47, -13, -58, 71, 9};
    static constexpr float kStart[kWaves] = {0.0f, 1.7f, 4.1f, 2.6f, 5.3f, 0.9f, 3.4f, 5.9f};
    std::array<Wave, kWaves> out;
    float length = std::max(w.waveLength, 0.1f);
    float total = 0;
    std::array<float, kWaves> share{};
    for (int i = 0; i < kWaves; ++i) total += share[static_cast<std::size_t>(i)] = calc::pow(0.66f, static_cast<float>(i) * 1.15f);
    for (int i = 0; i < kWaves; ++i) {
        Wave& o = out[static_cast<std::size_t>(i)];
        const float k = 6.2831853f / length;
        const float a = radians(w.waveDirection + kTurn[i] * w.spread);
        o.x = calc::sin(a) * k;
        o.z = -calc::cos(a) * k;
        // In deep water long waves travel faster.
        const double turns = std::sqrt(9.81 * static_cast<double>(k)) * static_cast<double>(w.waveSpeed) * time;
        o.phase = static_cast<float>(std::fmod(turns, 6.283185307179586)) + kStart[i];
        o.amplitude = 0.5f * w.waveHeight * share[static_cast<std::size_t>(i)] / total * 1.6f;
        length *= 0.66f;
    }
    return out;
}

bool coversWater(const Water& w, const Mat4& m, float x, float z) {
    const float sx = calc::hypot(m.m[0][0], m.m[0][2]);
    const float sz = calc::hypot(m.m[2][0], m.m[2][2]);
    if (sx < 1e-6f || sz < 1e-6f) return false;
    const float dx = x - m.m[3][0];
    const float dz = z - m.m[3][2];
    return std::fabs(dx * m.m[0][0] + dz * m.m[0][2]) <= w.width * 0.5f * sx && std::fabs(dx * m.m[2][0] + dz * m.m[2][2]) <= w.length * 0.5f * sz;
}

bool waterLevel(Scene& scene, float x, float z, float& height) {
    Pool<Water>& pool = scene.pool<Water>();
    bool found = false;
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Entity e = pool.entities()[i];
        const Mat4& m = scene.transform(e).world;
        if (!scene.activeInHierarchy(e) || !coversWater(pool.data()[i], m, x, z) || (found && m.m[3][1] <= height)) continue;
        found = true;
        height = m.m[3][1];
    }
    return found;
}

std::uint64_t waterShape(Scene& scene) {
    Pool<Water>& pool = scene.pool<Water>();
    std::uint64_t h = 1469598103934665603ull;
    const auto add = [&](float v) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &v, 4);
        h = (h ^ bits) * 1099511628211ull;
    };
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Entity e = pool.entities()[i];
        const Mat4& m = scene.transform(e).world;
        add(scene.activeInHierarchy(e) ? pool.data()[i].width : 0);
        add(pool.data()[i].length);
        for (const float v : {m.m[0][0], m.m[0][2], m.m[2][0], m.m[2][2], m.m[3][0], m.m[3][1], m.m[3][2]}) add(v);
    }
    return h;
}

bool waterAt(Scene& scene, double time, float x, float z, float& height, Vec3* normal) {
    Pool<Water>& pool = scene.pool<Water>();
    bool found = false;
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Water& w = pool.data()[i];
        const Entity e = pool.entities()[i];
        const Mat4& m = scene.transform(e).world;
        if (!scene.activeInHierarchy(e) || !coversWater(w, m, x, z)) continue;
        const std::array<Wave, kWaves> waves = wavesOf(w, time);
        // The surface over (x, z) started somewhere beside it, so search for the place it came from.
        float px = x;
        float pz = z;
        for (int step = 0; step < 4; ++step) {
            float sx = 0;
            float sz = 0;
            for (const Wave& o : waves) {
                const float k = calc::hypot(o.x, o.z);
                const float c = calc::cos(o.x * px + o.z * pz - o.phase) * o.amplitude * w.choppiness / k;
                sx += o.x * c;
                sz += o.z * c;
            }
            px = x - sx;
            pz = z - sz;
        }
        float h = m.m[3][1];
        Vec3 n{0, 1, 0};
        for (const Wave& o : waves) {
            const float a = o.x * px + o.z * pz - o.phase;
            h += calc::sin(a) * o.amplitude;
            n.x -= o.x * calc::cos(a) * o.amplitude;
            n.z -= o.z * calc::cos(a) * o.amplitude;
        }
        if (found && h <= height) continue;
        found = true;
        height = h;
        if (normal != nullptr) *normal = normalizedOrZero(n);
    }
    return found;
}

}  // namespace orange
