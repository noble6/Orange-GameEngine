#include <algorithm>
#include <cmath>

#include "engine/assets/AssetLibrary.h"
#include "engine/assets/Primitives.h"
#include "engine/core/Calc.h"

namespace orange {
namespace {

struct Random {
    std::uint32_t state;
    float next() {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        return static_cast<float>(state >> 8) / 16777216.0f;
    }
    Vec3 direction() {
        const float y = next() * 2 - 1;
        const float a = next() * 2 * kPi;
        const float r = std::sqrt(std::max(1 - y * y, 0.0f));
        return Vec3{calc::cos(a) * r, y, calc::sin(a) * r};
    }
};

struct Leaf {
    Vec3 position;
    Vec3 along;   // From stem to tip.
    Vec3 light;   // Normal for lighting. Leaves of one branch are lit alike, which is what makes a crown look round.
    float length = 0.1f;
    float width = 0.05f;
};

}  // namespace

// Simplifying separate leaves only tears holes. Here every detail level has half as many leaves, each larger by
// as much as keeps the covered area the same.
bool AssetLibrary::generateFoliage(const std::string& name, MeshAsset& mesh) {
    std::vector<Leaf> leaves;
    std::vector<std::pair<Vec3, float>> lobes;
    Random r{name == "builtin:pine" ? 77u : 4242u};
    if (name == "builtin:crown") {
        lobes.emplace_back(Vec3{0, 0.02f, 0}, 0.3f);
        for (int i = 0; i < 13; ++i) {
            const float a = static_cast<float>(i) * 2.39996f;
            const float y = 1 - (static_cast<float>(i) + 0.5f) / 13 * 1.75f;
            const float ring = std::sqrt(std::max(1 - y * y, 0.0f));
            lobes.emplace_back(Vec3{calc::cos(a) * ring, y * 0.8f, calc::sin(a) * ring} * 0.29f, 0.15f + 0.05f * r.next());
        }
        for (int i = 0; i < 3584; ++i) {
            const auto& [center, radius] = lobes[1 + static_cast<std::size_t>(i) % (lobes.size() - 1)];
            const Vec3 d = r.direction();
            const Vec3 at = center + d * (radius * (0.76f + 0.32f * r.next()));
            const Vec3 out = normalizedOrZero(d * 0.6f + normalizedOrZero(at));
            leaves.push_back({at, normalizedOrZero(cross(d, r.direction()) + d * 0.35f + Vec3{0, -0.35f, 0}), out, 0.04f + 0.018f * r.next(), 0.027f});
        }
    } else if (name == "builtin:pine") {
        for (int i = 0; i < 4096; ++i) {
            const float k = calc::pow(r.next(), 0.62f);  // More branches where the tree is wide.
            const float tier = std::floor((1 - k) * 12) / 12;
            const float height = 0.16f + 0.84f * tier;
            const float reach = 0.24f * calc::pow(1 - tier, 0.85f) + 0.012f;
            const float a = std::floor(r.next() * (13 - tier * 6)) / (13 - tier * 6) * 2 * kPi + tier * 40 + (r.next() - 0.5f) * 0.32f;
            const float d = 0.12f + 0.88f * std::sqrt(r.next());
            const Vec3 out{calc::cos(a), 0, calc::sin(a)};
            const Vec3 at = out * (reach * d) + Vec3{0, height - reach * d * 0.42f + 0.05f * (1 - d), 0};
            const Vec3 side = cross(out, Vec3{0, 1, 0}) * (r.next() < 0.5f ? 1.0f : -1.0f);
            leaves.push_back({at, normalizedOrZero(out * 0.8f + side * (0.75f * (1.1f - d)) + Vec3{0, -0.3f, 0}), normalizedOrZero(out * 0.55f + Vec3{0, 0.75f, 0}), 0.04f + 0.02f * r.next(), 0.0145f});
        }
    } else {
        return false;
    }

    mesh.name = name;
    // A dark inside, so that nobody looks through the crown.
    std::vector<std::uint32_t> inside;
    const auto blob = [&](const Vec3& center, const Vec3& size, int nu, int nv, bool cone) {
        const std::uint32_t base = static_cast<std::uint32_t>(mesh.vertices.size());
        for (int j = 0; j <= nv; ++j) {
            for (int i = 0; i <= nu; ++i) {
                const float phi = (static_cast<float>(j) / static_cast<float>(nv) - 0.5f) * kPi;
                const float a = static_cast<float>(i % nu) / static_cast<float>(nu) * 2 * kPi;
                const float ring = cone ? 1 - static_cast<float>(j) / static_cast<float>(nv) : calc::cos(phi);
                const Vec3 d{calc::sin(a) * ring, cone ? static_cast<float>(j) / static_cast<float>(nv) : calc::sin(phi), calc::cos(a) * ring};
                mesh.vertices.push_back(pack({center + Vec3{d.x * size.x, d.y * size.y, d.z * size.z}, normalizedOrZero(Vec3{d.x, -0.25f, d.z}), Vec2{d.x, d.y}}));
            }
        }
        const std::uint32_t row = static_cast<std::uint32_t>(nu) + 1;
        for (std::uint32_t j = 0; j < static_cast<std::uint32_t>(nv); ++j) {
            for (std::uint32_t i = 0; i < row - 1; ++i) {
                const std::uint32_t a = base + j * row + i;
                for (const std::uint32_t k : {a, a + 1, a + row + 1, a, a + row + 1, a + row}) inside.push_back(k);
            }
        }
    };
    if (lobes.empty()) blob(Vec3{0, 0.14f, 0}, Vec3{0.05f, 0.8f, 0.05f}, 8, 4, true);
    for (const auto& [center, radius] : lobes) blob(center, Vec3{radius, radius, radius} * 0.74f, 8, 5, false);

    std::size_t count = leaves.size();
    float grown = 1;
    for (int level = 0; level < kMaxLods; ++level) {
        const std::uint32_t first = static_cast<std::uint32_t>(mesh.indices.size());
        mesh.indices.insert(mesh.indices.end(), inside.begin(), inside.end());
        for (std::size_t i = 0; i < count; ++i) {
            const Leaf& l = leaves[i];
            const Vec3 across = normalizedOrZero(cross(l.along, l.light)) * (l.width * grown * 0.5f);
            const Vec3 tip = l.position + l.along * (l.length * grown);
            const Vec3 middle = l.position + l.along * (l.length * grown * 0.45f);
            const std::uint32_t base = static_cast<std::uint32_t>(mesh.vertices.size());
            const Vec2 uv{l.position.x * 2 + l.position.y, l.position.z * 2 + l.position.y};
            for (const Vec3& p : {l.position, middle - across, middle + across, tip}) mesh.vertices.push_back(pack({p, l.light, uv}));
            // Both sides, lit by the same normal.
            for (const std::uint32_t k : {0u, 1u, 2u, 2u, 1u, 3u, 2u, 1u, 0u, 3u, 1u, 2u}) mesh.indices.push_back(base + k);
        }
        mesh.lods.push_back(MeshLod{first, static_cast<std::uint32_t>(mesh.indices.size()) - first, level == 0 ? 0.0f : leaves[0].length * (grown - 1) * 0.35f});
        count /= 2;
        grown *= 1.36f;
    }
    mesh.boundsMin = mesh.boundsMax = mesh.vertices[0].position;
    for (const PackedVertex& v : mesh.vertices) {
        mesh.boundsMin = minVec(mesh.boundsMin, v.position);
        mesh.boundsMax = maxVec(mesh.boundsMax, v.position);
    }
    mesh.center = (mesh.boundsMin + mesh.boundsMax) * 0.5f;
    for (const PackedVertex& v : mesh.vertices) mesh.radius = std::max(mesh.radius, length(v.position - mesh.center));
    return true;
}

}  // namespace orange
