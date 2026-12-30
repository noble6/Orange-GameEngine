#pragma once
// Large worlds: what is below an entity with a Zone is packed up while the camera is far away. It then has no
// bodies, scripts, sounds or instances, and costs nothing per tick. Near the camera it comes back as it was.

#include <map>
#include <vector>

#include "engine/scene/Scene.h"

namespace orange {

class World;

class ZoneSystem {
public:
    static constexpr std::size_t kPerTick = 48;  // Entities that come or go in one tick, so that none takes long.

    void start(World& world);
    void update(World& world);
    void clear() { zones_.clear(); }
    int packedZones() const;
    std::size_t packedEntities() const;

private:
    // One child of a zone, with all that is below it.
    struct Part {
        Json entities;
        std::vector<std::pair<std::uint64_t, Json>> kept;  // What scripts returned from pack().
    };
    struct State {
        Vec3 low{}, high{};  // Around everything that was in it at the start.
        std::vector<Part> parts;
        bool near = true;
    };
    std::size_t pack(World& world, State& zone, Entity child);
    std::size_t unpack(World& world, Entity zone, State& state);
    std::map<Entity, State> zones_;  // Ordered, so that every run does the same.
};

}  // namespace orange
