#include "engine/terrain/ScatterSystem.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>

#include "engine/assets/AssetLibrary.h"
#include "engine/core/CpuProfiler.h"
#include "engine/core/Log.h"
#include "engine/scene/Prefab.h"
#include "engine/terrain/PathSystem.h"
#include "engine/terrain/TerrainSystem.h"
#include "engine/water/Water.h"

namespace orange {
namespace {

constexpr std::size_t kMostThings = 60000;

std::uint32_t mix(std::uint32_t a, std::uint32_t b) {
    std::uint32_t h = a * 374761393u + b * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

float unit(std::uint32_t h) { return static_cast<float>(h >> 8) / 16777216.0f; }

// Soft patches, 0 to 1.
float patches(float x, float z, std::uint32_t seed) {
    const float fx = std::floor(x);
    const float fz = std::floor(z);
    const auto at = [&](float dx, float dz) { return unit(mix(mix(static_cast<std::uint32_t>(static_cast<int>(fx + dx)), seed), static_cast<std::uint32_t>(static_cast<int>(fz + dz)))); };
    const auto smooth = [](float t) { return t * t * (3 - 2 * t); };
    const float u = smooth(x - fx);
    const float v = smooth(z - fz);
    return mathLerp(mathLerp(at(0, 0), at(1, 0), u), mathLerp(at(0, 1), at(1, 1), u), v);
}

}  // namespace

void ScatterSystem::sync(Scene& scene, AssetLibrary& assets, const PathSystem* paths) {
    Pool<Scatter>& pool = scene.pool<Scatter>();
    if (pool.size() == 0 && spawned_.empty()) return;
    std::erase_if(spawned_, [&](const auto& item) {
        if (!scene.valid(item.first)) return true;  // Its things went with it.
        if (scene.get<Scatter>(item.first) != nullptr) return false;
        for (const Entity c : item.second.things) {
            if (scene.valid(c)) scene.destroy(c);
        }
        return true;
    });
    std::uint64_t ground = 0;
    const std::uint64_t water = waterShape(scene);
    for (std::size_t i = 0; i < scene.pool<Terrain>().size(); ++i) {
        const TerrainAsset* t = assets.terrain(scene.pool<Terrain>().data()[i].file);
        if (t != nullptr) ground += t->version + 1;
    }
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Entity e = pool.entities()[i];
        Cause now;
        now.recipe = pool.data()[i];
        std::memcpy(now.world.data(), scene.transform(e).world.m, sizeof now.world);
        now.ground = ground;
        now.water = now.recipe.underwater ? 0 : water;
        now.roads = paths != nullptr ? paths->roadVersion() : 0;
        Spawned& s = spawned_[e];
        const bool lost = !s.things.empty() && !scene.valid(s.things.front());
        if (s.waited >= 0 && !lost) {
            if (now == s.planted) continue;
            // Somebody drags a value, moves the area or sculpts below it. Wait for them to finish.
            if (!(now == s.seen)) {
                s.seen = now;
                s.waited = 0;
            }
            if (++s.waited < 12) continue;
        }
        s.planted = s.seen = now;
        s.waited = 0;
        plant(scene, assets, e, s, paths);
    }
}

std::vector<ScatterSystem::Part> ScatterSystem::parts(Scene& scene, AssetLibrary& assets, const Scatter& recipe) {
    std::vector<Part> out;
    if (recipe.thing.empty()) return out;
    const std::string kind = std::filesystem::path(recipe.thing).extension().string();
    Json source;
    if (kind == ".prefab") {
        const Json* found = scene.prefabs ? scene.prefabs(recipe.thing) : nullptr;
        if (found != nullptr) source = *found;
    } else if (recipe.thing.find('#') == std::string::npos && (kind == ".gltf" || kind == ".glb" || kind == ".obj")) {
        source = assets.importModel(recipe.thing);
    }
    if (source.is_object()) {
        for (Json& entity : source["entities"]) {
            entity.erase("prefab");
            entity.erase("source");
        }
        Scene stage;  // Only to work out where every part ends up.
        const Entity top = stage.loadSubtree(source);
        if (top == kNoEntity) return out;
        stage.transform(top).position = Vec3{};
        stage.markDirty(top);
        stage.updateTransforms();
        for (std::size_t i = 0; i < stage.pool<Transform>().size(); ++i) {
            const Entity e = stage.pool<Transform>().entities()[i];
            const MeshRenderer* mesh = stage.get<MeshRenderer>(e);
            const Collider* collider = stage.get<Collider>(e);
            if ((mesh == nullptr && collider == nullptr) || !stage.activeInHierarchy(e)) continue;
            Part p;
            decomposeTransform(stage.transform(e).world, p.position, p.rotation, p.scale);
            if (mesh != nullptr) p.mesh = *mesh;
            if (collider != nullptr) p.collider = *collider;
            p.hasMesh = mesh != nullptr;
            p.solid = collider != nullptr && recipe.solid;
            if (p.hasMesh || p.solid) out.push_back(std::move(p));
        }
    } else if (kind != ".prefab") {
        Part p;
        p.scale = Vec3{1, 1, 1};
        p.mesh.mesh = recipe.thing;
        p.hasMesh = true;
        p.solid = recipe.solid;
        p.collider.shape = Collider::Mesh;
        out.push_back(std::move(p));
    }
    for (Part& p : out) {
        if (!recipe.material.empty()) p.mesh.material = recipe.material;
        p.mesh.castShadows = p.mesh.castShadows && recipe.castShadows;
    }
    return out;
}

void ScatterSystem::plant(Scene& scene, AssetLibrary& assets, Entity e, Spawned& s, const PathSystem* paths) {
    ORANGE_PROFILE("scatter");
    for (const Entity c : s.things) {
        if (scene.valid(c)) scene.destroy(c);
    }
    s.things.clear();
    s.places = 0;
    const Scatter r = s.planted.recipe;
    const std::vector<Part> source = parts(scene, assets, r);
    if (source.empty()) return;
    const bool onTerrain = scene.pool<Terrain>().size() > 0;
    const Mat4 world = scene.transform(e).world;
    const Mat4 back = inverse(world);
    Vec3 middle;
    Quat turned;
    Vec3 scaled;
    decomposeTransform(world, middle, turned, scaled);
    const float shrink = 1 / std::max({std::fabs(scaled.x), std::fabs(scaled.y), std::fabs(scaled.z), 1e-4f});
    const Quat unturn = conjugate(turned);
    const float step = std::max(r.spacing, 0.1f);
    const std::uint32_t seed = static_cast<std::uint32_t>(r.seed) * 7919u + 17u;
    const float steep = std::cos(radians(std::clamp(r.maxSlope, 0.0f, 90.0f)));
    const std::string name = std::filesystem::path(r.thing.substr(r.thing.find(':') + 1)).stem().string();
    // Places belong to the world, not to the area, so moving the area does not shuffle what stays inside.
    const auto cellOf = [&](float v) { return static_cast<int>(std::floor(v / step)); };
    for (int z = cellOf(middle.z - r.radius); z <= cellOf(middle.z + r.radius); ++z) {
        for (int x = cellOf(middle.x - r.radius); x <= cellOf(middle.x + r.radius); ++x) {
            const std::uint32_t h = mix(mix(static_cast<std::uint32_t>(x), seed), static_cast<std::uint32_t>(z));
            const auto random = [&](std::uint32_t k) { return unit(mix(h, k)); };
            Vec3 at{(static_cast<float>(x) + 0.5f + (random(1) - 0.5f) * 0.8f) * step, middle.y, (static_cast<float>(z) + 0.5f + (random(2) - 0.5f) * 0.8f) * step};
            const float away = std::hypot(at.x - middle.x, at.z - middle.z);
            if (away > r.radius || away < r.clearing) continue;
            float chance = r.coverage;
            if (r.clumps > 0) {
                const float n = patches(at.x / (step * 7), at.z / (step * 7), seed);
                chance *= mathLerp(1.0f, std::clamp((n - 0.4f) * 5, 0.0f, 1.6f), std::min(r.clumps, 1.0f));
            }
            if (random(3) >= chance) continue;
            if (paths != nullptr && paths->onRoad(at.x, at.z, 0.6f)) continue;
            Vec3 normal{0, 1, 0};
            if (onTerrain) {
                int layer = 0;
                Vec3 ground;
                if (!TerrainSystem::ground(scene, assets, at.x, at.z, ground, normal, &layer)) continue;
                if (normal.y < steep || (r.layer != Scatter::Any && layer != r.layer - 1)) continue;
                at.y = ground.y;
            }
            if (float level = 0; !r.underwater && waterLevel(scene, at.x, at.z, level) && at.y < level) continue;
            if (s.things.size() + source.size() > kMostThings) {
                ORANGE_WARN("%s: stopped at %zu things. Use a wider spacing or a smaller radius", scene.info(e).name.c_str(), s.places);
                scene.updateTransforms();
                return;
            }
            const float k = mathLerp(r.minScale, r.maxScale, random(4));
            Quat q = axisAngle(Vec3{0, 1, 0}, random(5) * 2 * kPi);
            if (r.followGround > 0) {
                const Vec3 up = normalizedOrZero(Vec3{0, 1, 0} * (1 - r.followGround) + normal * r.followGround);
                const Vec3 axis = cross(Vec3{0, 1, 0}, up);
                const float sine = length(axis);
                if (sine > 1e-4f) q = axisAngle(axis * (1 / sine), std::atan2(sine, up.y)) * q;
            }
            at.y -= r.sink * k;
            ++s.places;
            for (const Part& p : source) {
                const Entity c = scene.create(name, e, prefabId(scene.info(e).uuid, 0x5ca77e500000ull + s.things.size()));
                scene.info(c).transient = true;
                Transform& t = scene.transform(c);
                t.position = transformPoint(back, at + rotate(q, p.position * k));
                t.rotation = normalized(unturn * q * p.rotation);
                t.scale = p.scale * (k * shrink);
                scene.markDirty(c);
                if (p.hasMesh) scene.add<MeshRenderer>(c) = p.mesh;
                if (p.solid) scene.add<Collider>(c) = p.collider;
                s.things.push_back(c);
            }
        }
    }
    scene.updateTransforms();
}

}  // namespace orange
