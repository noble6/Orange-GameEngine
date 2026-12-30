#include "engine/runtime/Zones.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "engine/core/CpuProfiler.h"
#include "engine/core/Log.h"
#include "engine/runtime/World.h"

namespace orange {
namespace {

// Of the nearest one.
float distanceTo(const std::vector<Vec3>& eyes, const Vec3& low, const Vec3& high) {
    float nearest = std::numeric_limits<float>::max();
    for (const Vec3& p : eyes) nearest = std::min(nearest, length(maxVec(maxVec(low - p, p - high), Vec3{})));
    return nearest;
}

}  // namespace

void ZoneSystem::start(World& world) {
    zones_.clear();
    Scene& scene = world.scene;
    if (scene.pool<Zone>().size() == 0) return;
    std::vector<Vec3> eyes;
    world.viewers(eyes);
    for (const Entity e : scene.pool<Zone>().entities()) {
        bool inside = false;
        for (Entity p = scene.transform(e).parent; scene.valid(p); p = scene.transform(p).parent) inside |= scene.get<Zone>(p) != nullptr;
        if (inside) {
            ORANGE_WARN("%s is a zone inside of a zone, and comes and goes with that one", scene.info(e).name.c_str());
            continue;
        }
        State state;
        state.low = state.high = translationOf(scene.transform(e).world);
        std::vector<Entity> all;
        scene.collectSubtree(e, all);
        for (const Entity c : all) {
            const Mat4& m = scene.transform(c).world;
            Vec3 center = translationOf(m);
            float radius = 0;
            if (const MeshRenderer* r = scene.get<MeshRenderer>(c)) {
                const MeshAsset& mesh = world.assets.meshes()[static_cast<std::size_t>(world.assets.mesh(r->mesh))];
                center = transformPoint(m, mesh.center);
                radius = mesh.radius * std::sqrt(std::max({lengthSquared(Vec3{m.m[0][0], m.m[0][1], m.m[0][2]}), lengthSquared(Vec3{m.m[1][0], m.m[1][1], m.m[1][2]}), lengthSquared(Vec3{m.m[2][0], m.m[2][1], m.m[2][2]})}));
            }
            state.low = minVec(state.low, center - Vec3{radius, radius, radius});
            state.high = maxVec(state.high, center + Vec3{radius, radius, radius});
        }
        zones_[e] = std::move(state);
    }
    // Before the first tick there is no hurry, and nothing has started that would have to be stopped.
    for (auto& [e, state] : zones_) {
        state.near = eyes.empty() || distanceTo(eyes, state.low, state.high) <= scene.get<Zone>(e)->distance;
        if (state.near) continue;
        const std::vector<Entity> children = scene.transform(e).children;
        for (const Entity c : children) pack(world, state, c);
    }
    world.flushDestroyed();
}

std::size_t ZoneSystem::pack(World& world, State& state, Entity child) {
    Scene& scene = world.scene;
    if (scene.info(child).transient) return 0;
    std::vector<Entity> all;
    scene.collectSubtree(child, all);
    Part part;
    for (const Entity e : all) {
        if (scene.get<Script>(e) == nullptr) continue;
        if (Json kept = world.scripts.pack(e); !kept.is_null()) part.kept.emplace_back(scene.info(e).uuid, std::move(kept));
    }
    if (!scene.valid(child)) return 0;  // A script may have done anything.
    part.entities = scene.saveSubtree(child);
    state.parts.push_back(std::move(part));
    world.requestDestroy(child);
    return all.size();
}

std::size_t ZoneSystem::unpack(World& world, Entity zone, State& state) {
    Scene& scene = world.scene;
    const Part part = std::move(state.parts.back());
    state.parts.pop_back();
    scene.loadSubtree(part.entities, zone, true);
    for (const auto& [id, kept] : part.kept) {
        if (Script* s = scene.get<Script>(scene.findUuid(id))) s->kept = kept;
    }
    return part.entities["entities"].size();
}

void ZoneSystem::update(World& world) {
    if (zones_.empty()) return;
    world.scene.updateTransforms();
    std::vector<Vec3> eyes;
    world.viewers(eyes);
    if (eyes.empty()) return;
    ORANGE_PROFILE("zones");
    Scene& scene = world.scene;
    std::erase_if(zones_, [&](const auto& z) { return !scene.valid(z.first) || scene.get<Zone>(z.first) == nullptr; });
    std::vector<std::pair<float, Entity>> order;
    for (auto& [e, state] : zones_) {
        const float reach = scene.get<Zone>(e)->distance;
        const float d = distanceTo(eyes, state.low, state.high);
        // Further out than in, so that walking along the border does not make it come and go.
        state.near = d <= (state.near ? reach * 1.15f + 2 : reach);
        order.emplace_back(d, e);
    }
    std::sort(order.begin(), order.end());
    std::size_t spent = 0;
    for (const auto& [d, e] : order) {
        State& state = zones_[e];
        if (!state.near) continue;
        // Somebody who was put right into it needs a floor now, whatever it takes.
        while (!state.parts.empty() && (spent < kPerTick || d <= 0)) spent += unpack(world, e, state);
    }
    for (auto it = order.rbegin(); it != order.rend() && spent < kPerTick; ++it) {
        State& state = zones_[it->second];
        if (state.near) continue;
        const std::vector<Entity> children = scene.transform(it->second).children;
        for (auto c = children.rbegin(); c != children.rend() && spent < kPerTick; ++c) spent += pack(world, state, *c);
    }
    world.flushDestroyed();
    scene.updateTransforms();
}

int ZoneSystem::packedZones() const {
    return static_cast<int>(std::count_if(zones_.begin(), zones_.end(), [](const auto& z) { return !z.second.parts.empty(); }));
}

std::size_t ZoneSystem::packedEntities() const {
    std::size_t n = 0;
    for (const auto& [e, state] : zones_) {
        for (const Part& p : state.parts) n += p.entities["entities"].size();
    }
    return n;
}

}  // namespace orange
