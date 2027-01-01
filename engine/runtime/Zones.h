#pragma once
// Large worlds: what is below an entity with a Zone is packed up while the camera is far away. It then has no
// bodies, scripts, sounds or instances, and costs nothing per tick. Near the camera it comes back as it was.

#include <map>
#include <memory>
#include <vector>

#include "engine/core/JsonPacker.h"
#include "engine/scene/Scene.h"

namespace orange {

class World;

class ZoneSystem {
public:
    static constexpr std::size_t kPerTick = 48;  // Entities that come or go in one tick, so that none takes long.

    // While a scene is being read: packs zones up as soon as they are complete, so that a world that is mostly far away
    // is never in memory as a whole.
    void take(World& world, const std::vector<Entity>& fresh);
    void arrive(World& world);  // Before everything else starts: brings back those that are near.
    void start(World& world);
    void update(World& world);
    void clear();
    int packedZones() const;
    std::size_t packedEntities() const;
    std::size_t packedBytes() const;

private:
    // One child of a zone, with all that is below it.
    struct Part {
        std::shared_ptr<const std::vector<std::uint8_t>> bytes;  // Shared with the moments of the game that are kept.
        std::uint32_t count = 0;
    };
    struct State {
        Vec3 low{}, high{};  // Around everything that was in it at the start.
        std::vector<Part> parts;
        bool near = true;
    };
    static State measure(World& world, Entity zone, const std::vector<Entity>& all);
    std::size_t pack(World& world, State& zone, Entity child);
    std::size_t unpack(World& world, Entity zone, State& state);
    std::shared_ptr<JsonPacker> packer_ = std::make_shared<JsonPacker>();
    std::vector<Entity> open_;  // Still being read.
    std::map<Entity, State> zones_;  // Ordered, so that every run does the same.
};

}  // namespace orange
