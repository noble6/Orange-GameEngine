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

ZoneSystem::State ZoneSystem::measure(World& world, Entity zone, const std::vector<Entity>& all) {
    Scene& scene = world.scene;
    State state;
    state.low = state.high = translationOf(scene.transform(zone).world);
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
    return state;
}

void ZoneSystem::take(World& world, const std::vector<Entity>& fresh) {
    Scene& scene = world.scene;
    const auto insideOf = [&](Entity e, Entity zone) {
        while (scene.valid(e) && e != zone) e = scene.transform(e).parent;
        return e == zone;
    };
    for (const Entity e : fresh) {
        if (scene.get<Zone>(e) == nullptr) continue;
        bool inside = false;
        for (Entity p = scene.transform(e).parent; scene.valid(p); p = scene.transform(p).parent) inside |= scene.get<Zone>(p) != nullptr;
        if (!inside) open_.push_back(e);
    }
    if (open_.empty()) return;
    scene.updateTransforms();
    world.shapes.sync(scene, world.assets);
    std::erase_if(open_, [&](Entity zone) {
        if (insideOf(fresh.back(), zone)) return false;  // There may be more of it.
        std::vector<Entity> all;
        scene.collectSubtree(zone, all);
        // What these make has to be there first. start() packs them.
        if (std::any_of(all.begin(), all.end(), [&](Entity e) { return scene.get<Scatter>(e) != nullptr || scene.get<Path>(e) != nullptr || scene.get<Terrain>(e) != nullptr; })) return true;
        State& state = zones_[zone] = measure(world, zone, all);
        state.near = false;
        const std::vector<Entity> children = scene.transform(zone).children;
        for (const Entity c : children) pack(world, state, c);
        return true;
    });
    world.flushDestroyed();
    scene.consumeMoved();
}

void ZoneSystem::arrive(World& world) {
    open_.clear();
    std::erase_if(zones_, [&](const auto& z) { return !world.scene.valid(z.first) || world.scene.get<Zone>(z.first) == nullptr; });
    if (zones_.empty()) return;
    std::vector<Vec3> eyes;
    world.viewers(eyes);
    for (auto& [e, state] : zones_) {
        state.near = eyes.empty() || distanceTo(eyes, state.low, state.high) <= world.scene.get<Zone>(e)->distance;
        while (state.near && !state.parts.empty()) unpack(world, e, state);
    }
    world.scene.updateTransforms();
}

void ZoneSystem::start(World& world) {
    Scene& scene = world.scene;
    if (scene.pool<Zone>().size() == 0) return;
    std::vector<Vec3> eyes;
    world.viewers(eyes);
    std::vector<Entity> found;
    for (const Entity e : scene.pool<Zone>().entities()) {
        if (zones_.count(e) != 0) continue;  // Packed while it was read.
        bool inside = false;
        for (Entity p = scene.transform(e).parent; scene.valid(p); p = scene.transform(p).parent) inside |= scene.get<Zone>(p) != nullptr;
        if (inside) {
            ORANGE_WARN("%s is a zone inside of a zone, and comes and goes with that one", scene.info(e).name.c_str());
            continue;
        }
        std::vector<Entity> all;
        scene.collectSubtree(e, all);
        zones_[e] = measure(world, e, all);
        found.push_back(e);
    }
    // Before the first tick there is no hurry, and nothing has started that would have to be stopped.
    for (const Entity e : found) {
        State& state = zones_[e];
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
    Json kept = Json::array();  // What scripts returned from pack().
    for (const Entity e : all) {
        if (scene.get<Script>(e) == nullptr) continue;
        if (Json own = world.scripts.pack(e); !own.is_null()) kept.push_back({uuidToString(scene.info(e).uuid), std::move(own)});
    }
    if (!scene.valid(child)) return 0;  // A script may have done anything.
    Json whole = scene.saveSubtree(child);
    const std::uint32_t count = static_cast<std::uint32_t>(whole["entities"].size());
    if (!kept.empty()) whole["kept"] = std::move(kept);
    std::vector<std::uint8_t> bytes = packer_->pack(whole);
    bytes.shrink_to_fit();
    state.parts.push_back({std::make_shared<const std::vector<std::uint8_t>>(std::move(bytes)), count});
    world.requestDestroy(child);
    return all.size();
}

std::size_t ZoneSystem::unpack(World& world, Entity zone, State& state) {
    Scene& scene = world.scene;
    const Part part = std::move(state.parts.back());
    state.parts.pop_back();
    Json whole = packer_->unpack(*part.bytes);
    scene.loadSubtree(whole, zone, true);
    if (const auto kept = whole.find("kept"); kept != whole.end()) {
        for (Json& own : *kept) {
            if (Script* s = scene.get<Script>(scene.findUuid(uuidFromString(own[0].get<std::string>())))) s->kept = std::move(own[1]);
        }
    }
    return part.count;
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
        for (const Part& p : state.parts) n += p.count;
    }
    return n;
}

std::size_t ZoneSystem::packedBytes() const {
    std::size_t n = 0;
    for (const auto& [e, state] : zones_) {
        for (const Part& p : state.parts) n += p.bytes->size();
    }
    return n;
}

void ZoneSystem::clear() {
    open_.clear();
    zones_.clear();
    packer_ = std::make_shared<JsonPacker>();  // Kept moments may still need the old one.
}

}  // namespace orange
