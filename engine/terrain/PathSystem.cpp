#include "engine/terrain/PathSystem.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>

#include "engine/assets/AssetLibrary.h"
#include "engine/assets/ImportCache.h"
#include "engine/core/CpuProfiler.h"
#include "engine/core/Log.h"
#include "engine/scene/Prefab.h"
#include "engine/terrain/ScatterSystem.h"
#include "engine/terrain/TerrainSystem.h"
#include "engine/core/Calc.h"

namespace orange {
namespace {

constexpr int kDone = 1000;
constexpr std::size_t kMostThings = 20000;

bool samePlaces(const std::vector<Vec3>& a, const std::vector<Vec3>& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const Vec3& p, const Vec3& q) { return p.x == q.x && p.y == q.y && p.z == q.z; });
}

// Turns -Z to a direction and keeps X level.
Quat facing(const Vec3& way) {
    const float flat = calc::hypot(way.x, way.z);
    const Quat turn = axisAngle(Vec3{0, 1, 0}, flat > 1e-5f ? calc::atan2(-way.x, -way.z) : 0.0f);
    return turn * axisAngle(Vec3{1, 0, 0}, calc::atan2(way.y, flat));
}

}  // namespace

std::vector<Entity> PathSystem::points(Scene& scene, Entity e) {
    std::vector<Entity> out;
    for (const Entity c : scene.transform(e).children) {
        if (!scene.info(c).transient) out.push_back(c);
    }
    return out;
}

void PathSystem::sync(Scene& scene, AssetLibrary& assets) {
    Pool<Path>& pool = scene.pool<Path>();
    if (pool.size() == 0 && paths_.empty()) return;
    bool changed = false;
    std::erase_if(paths_, [&](const auto& item) {
        if (scene.valid(item.first) && scene.get<Path>(item.first) != nullptr) return false;
        changed |= item.second.recipe.width > 0;
        if (!scene.valid(item.first)) return true;
        for (const Entity c : item.second.made) {
            if (scene.valid(c)) scene.destroy(c);
        }
        return true;
    });
    std::uint64_t ground = 0;
    for (std::size_t i = 0; i < scene.pool<Terrain>().size(); ++i) {
        const TerrainAsset* t = assets.terrain(scene.pool<Terrain>().data()[i].file);
        if (t != nullptr) ground += t->version + 1;
    }
    // A new one is looked at right away, so its points have to be where they belong.
    if (std::any_of(pool.entities().begin(), pool.entities().end(), [&](Entity e) { return paths_.count(e) == 0; })) scene.updateTransforms();
    std::vector<Vec3> now;
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Entity e = pool.entities()[i];
        const Path& recipe = pool.data()[i];
        State& s = paths_[e];
        now.clear();
        for (const Entity c : scene.transform(e).children) {
            if (!scene.info(c).transient) now.push_back(translationOf(scene.transform(c).world));
        }
        const Mat4& world = scene.transform(e).world;
        const bool lost = !s.made.empty() && !scene.valid(s.made.front());
        const bool same = s.waited >= 0 && recipe == s.recipe && samePlaces(now, s.points) && ground == s.ground && std::memcmp(s.world.data(), world.m, sizeof s.world) == 0;
        if (!same) {
            if (s.waited < 0 || !samePlaces(now, s.points) || recipe.closed != s.recipe.closed) s.curve.build(now, recipe.closed);
            s.recipe = recipe;
            s.points = now;
            s.ground = ground;
            std::memcpy(s.world.data(), world.m, sizeof s.world);
            // What lies along the path follows when somebody has finished moving a point.
            s.waited = s.waited < 0 ? 12 : 0;
        }
        if (lost) s.waited = 12;
        if (s.waited == kDone || s.waited++ < 12) continue;
        s.waited = kDone;
        make(scene, assets, e, s);
        changed = true;
    }
    if (changed) mapRoads();
}

void PathSystem::mapRoads() {
    if (roads_.empty() && std::none_of(paths_.begin(), paths_.end(), [](const auto& p) { return p.second.recipe.width > 0; })) return;
    ++roadVersion_;
    roads_.clear();
    for (const auto& [e, s] : paths_) {
        if (s.recipe.width <= 0 || !s.recipe.onGround || s.curve.empty()) continue;
        const int count = std::clamp(static_cast<int>(std::ceil(s.curve.length())), 1, 20000);
        const float step = s.curve.length() / static_cast<float>(count);
        const float half = s.recipe.width * 0.5f;
        const float reach = half + 2;
        const auto tile = [](float v) { return static_cast<int>(std::floor(v / kTile)); };
        Vec3 a = s.curve.at(0);
        for (int i = 1; i <= count; ++i) {
            const Vec3 b = i < count || s.curve.closed() ? s.curve.at(static_cast<float>(i) * step) : s.curve.at(s.curve.length());
            for (int z = tile(std::min(a.z, b.z) - reach); z <= tile(std::max(a.z, b.z) + reach); ++z) {
                for (int x = tile(std::min(a.x, b.x) - reach); x <= tile(std::max(a.x, b.x) + reach); ++x) roads_[key(x, z)].push_back({{a.x, a.z}, {b.x, b.z}, half});
            }
            a = b;
        }
    }
}

bool PathSystem::onRoad(float x, float z, float margin) const {
    const std::vector<RoadPiece>* near = roadsIn(static_cast<int>(std::floor(x / kTile)), static_cast<int>(std::floor(z / kTile)));
    if (near == nullptr) return false;
    return std::any_of(near->begin(), near->end(), [&](const RoadPiece& r) {
        const float dx = r.to.x - r.from.x;
        const float dz = r.to.y - r.from.y;
        const float t = std::clamp(((x - r.from.x) * dx + (z - r.from.y) * dz) / std::max(dx * dx + dz * dz, 1e-8f), 0.0f, 1.0f);
        return calc::hypot(r.from.x + dx * t - x, r.from.y + dz * t - z) < r.half + margin;
    });
}

void PathSystem::make(Scene& scene, AssetLibrary& assets, Entity e, State& s) {
    ORANGE_PROFILE("paths");
    for (const Entity c : s.made) {
        if (scene.valid(c)) scene.destroy(c);
    }
    s.made.clear();
    s.places = 0;
    if (s.curve.empty()) return;
    placeThings(scene, assets, e, s);
    layRoad(scene, assets, e, s);
    if (!s.made.empty()) scene.updateTransforms();
}

void PathSystem::placeThings(Scene& scene, AssetLibrary& assets, Entity e, State& s) {
    const Path r = s.recipe;
    Scatter plant;
    plant.thing = r.thing;
    plant.material = r.material;
    plant.solid = r.solid;
    const std::vector<ScatterSystem::Part> source = ScatterSystem::parts(scene, assets, plant);
    if (source.empty()) return;
    const Mat4 world = scene.transform(e).world;
    const Mat4 back = inverse(world);
    Vec3 middle;
    Quat turned;
    Vec3 scaled;
    decomposeTransform(world, middle, turned, scaled);
    const float shrink = 1 / std::max({std::fabs(scaled.x), std::fabs(scaled.y), std::fabs(scaled.z), 1e-4f});
    const Quat unturn = conjugate(turned);
    const float spacing = std::max(r.spacing, 0.1f);
    // Stretched a little, so that the last one is at the end.
    const int gaps = std::max(1, static_cast<int>(std::lround(s.curve.length() / spacing)));
    const float step = s.curve.length() / static_cast<float>(gaps);
    const int count = r.join || s.curve.closed() ? gaps : gaps + 1;
    const auto place = [&](int i) {
        Vec3 at = s.curve.at(static_cast<float>(i) * step);
        const Vec3 way = s.curve.direction(static_cast<float>(i) * step);
        at += normalizedOrZero(cross(way, Vec3{0, 1, 0})) * r.side;
        Vec3 ground;
        Vec3 normal;
        if (r.onGround && TerrainSystem::ground(scene, assets, at.x, at.z, ground, normal)) at.y = ground.y;
        return at;
    };
    const std::string name = std::filesystem::path(r.thing.substr(r.thing.find(':') + 1)).stem().string();
    const Quat extra = axisAngle(Vec3{0, 1, 0}, radians(r.turn));
    for (int i = 0; i < count; ++i) {
        if (s.made.size() + source.size() > kMostThings) {
            ORANGE_WARN("%s: stopped at %zu things. Use a wider spacing", scene.info(e).name.c_str(), s.places);
            return;
        }
        Vec3 at = place(i);
        Vec3 way = s.curve.direction(static_cast<float>(i) * step);
        float stretch = 1;
        if (r.join) {
            const Vec3 next = place(i + 1);
            way = next - at;
            stretch = length(way) / spacing;
            at = (at + next) * 0.5f;
        } else {
            way.y = 0;  // Lamps stand upright on a slope.
        }
        const Quat q = facing(way);
        ++s.places;
        for (const ScatterSystem::Part& p : source) {
            const Entity c = scene.create(name, e, prefabId(scene.info(e).uuid, 0x9a7400000000ull + s.made.size()));
            scene.info(c).transient = true;
            // The turned thing, stretched along the path. A stretch at an angle would skew it, which a transform cannot say.
            const Quat own = extra * p.rotation;
            const Vec3 offset = rotate(extra, p.position);
            const Vec3 along = rotate(conjugate(own), Vec3{0, 0, 1});
            const Vec3 size{1 + std::fabs(along.x) * (stretch - 1), 1 + std::fabs(along.y) * (stretch - 1), 1 + std::fabs(along.z) * (stretch - 1)};
            Transform& t = scene.transform(c);
            t.position = transformPoint(back, at + rotate(q, Vec3{offset.x, offset.y, offset.z * stretch}));
            t.rotation = normalized(unturn * q * own);
            t.scale = p.scale * size * shrink;
            scene.markDirty(c);
            if (p.hasMesh) scene.add<MeshRenderer>(c) = p.mesh;
            if (p.solid) scene.add<Collider>(c) = p.collider;
            s.made.push_back(c);
        }
    }
}

void PathSystem::layRoad(Scene& scene, AssetLibrary& assets, Entity e, State& s) {
    const Path r = s.recipe;
    if (r.width <= 0) return;
    const float all = s.curve.length();
    const int rows = std::clamp(static_cast<int>(std::ceil(all)), 2, 20000);
    const int columns = std::clamp(static_cast<int>(std::ceil(r.width)), 2, 24);
    const float step = all / static_cast<float>(rows);
    constexpr int kPiece = 48;  // Rows of one mesh, so that what is behind the camera can be left out.
    const Mat4 back = inverse(scene.transform(e).world);
    Vec3 middle;
    Quat turned;
    Vec3 scaled;
    decomposeTransform(scene.transform(e).world, middle, turned, scaled);
    for (int first = 0; first < rows; first += kPiece) {
        const int last = std::min(first + kPiece, rows);
        const Vec3 origin = s.curve.at((static_cast<float>(first + last) * 0.5f) * step);
        std::vector<SourceVertex> v;
        std::vector<std::uint32_t> index;
        for (int i = first; i <= last; ++i) {
            const float d = static_cast<float>(i) * step;
            const Vec3 at = s.curve.at(d);
            const Vec3 way = s.curve.direction(d);
            const Vec3 side = normalizedOrZero(cross(way, Vec3{0, 1, 0}));
            for (int k = 0; k <= columns; ++k) {
                const float u = static_cast<float>(k) / static_cast<float>(columns);
                Vec3 p = at + side * ((u - 0.5f) * r.width);
                Vec3 normal = normalizedOrZero(cross(side, way));
                Vec3 ground;
                Vec3 up;
                if (r.onGround && TerrainSystem::ground(scene, assets, p.x, p.z, ground, up)) {
                    p.y = ground.y;
                    normal = up;
                }
                p.y += r.lift;
                SourceVertex x;
                x.position = p - origin;
                x.normal = normal;
                x.uv = Vec2{u, d / r.width};
                v.push_back(x);
            }
        }
        const std::uint32_t wide = static_cast<std::uint32_t>(columns) + 1;
        for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(last - first); ++i) {
            for (std::uint32_t k = 0; k < static_cast<std::uint32_t>(columns); ++k) {
                const std::uint32_t a = i * wide + k;
                for (const std::uint32_t n : {a, a + 1, a + wide, a + 1, a + wide + 1, a + wide}) index.push_back(n);
            }
        }
        // Named by what is in it, so undo finds the one from before.
        const std::string name = "path:" + uuidToString(ImportCache::hash(v.data(), v.size() * sizeof(SourceVertex)));
        assets.keepMesh(name, std::move(v), std::move(index));
        const Entity c = scene.create("Road", e, prefabId(scene.info(e).uuid, 0x9a7480000000ull + static_cast<std::uint64_t>(first / kPiece)));
        scene.info(c).transient = true;
        Transform& t = scene.transform(c);
        t.position = transformPoint(back, origin);
        t.rotation = conjugate(turned);
        t.scale = Vec3{1 / std::max(std::fabs(scaled.x), 1e-4f), 1 / std::max(std::fabs(scaled.y), 1e-4f), 1 / std::max(std::fabs(scaled.z), 1e-4f)};
        scene.markDirty(c);
        MeshRenderer& m = scene.add<MeshRenderer>(c);
        m.mesh = name;
        m.material = r.surface.empty() ? "builtin:default" : r.surface;
        m.castShadows = !r.onGround;
        if (r.solid) scene.add<Collider>(c).shape = Collider::Mesh;
        s.made.push_back(c);
    }
}

}  // namespace orange
