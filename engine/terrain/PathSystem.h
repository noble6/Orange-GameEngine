#pragma once

#include <array>
#include <unordered_map>
#include <vector>

#include "engine/scene/PathCurve.h"
#include "engine/scene/Scene.h"

namespace orange {

class AssetLibrary;

// Keeps the curve of every Path, and what lies along it: things such as fences and lamps, and the surface of a road.
// Both are hidden children of its entity, like the plants of a Scatter.
class PathSystem {
public:
    void sync(Scene& scene, AssetLibrary& assets);
    void renew() {  // After prefabs changed.
        for (auto& [e, s] : paths_) s.waited = -1;
    }
    // Null if there is no path or it has less than two points.
    const PathCurve* curve(Entity e) const {
        const auto it = paths_.find(e);
        return it != paths_.end() && !it->second.curve.empty() ? &it->second.curve : nullptr;
    }
    // Its points: the children of the entity.
    static std::vector<Entity> points(Scene& scene, Entity e);
    // Roads on the ground, cut into short straight pieces and sorted into squares of 4 by 4 meters.
    static constexpr float kTile = 4.0f;
    struct RoadPiece {
        Vec2 from;  // x and z.
        Vec2 to;
        float half = 0;  // Of the width.
    };
    const std::vector<RoadPiece>* roadsIn(int tileX, int tileZ) const {
        const auto it = roads_.find(key(tileX, tileZ));
        return it != roads_.end() ? &it->second : nullptr;
    }
    // Whether a place is on a road or nearer to it than the margin, which is at most 2 meters.
    bool onRoad(float x, float z, float margin) const;
    std::uint64_t roadVersion() const { return roadVersion_; }
    std::size_t placed(Entity e) const {
        const auto it = paths_.find(e);
        return it != paths_.end() ? it->second.places : 0;
    }

private:
    struct State {
        Path recipe;
        std::vector<Vec3> points;
        std::array<float, 16> world{};
        std::uint64_t ground = 0;
        int waited = -1;  // Frames since something changed, -1 before the first time, 1000 when all is done.
        PathCurve curve;
        std::size_t places = 0;
        std::vector<Entity> made;
    };
    void make(Scene& scene, AssetLibrary& assets, Entity e, State& s);
    void placeThings(Scene& scene, AssetLibrary& assets, Entity e, State& s);
    void layRoad(Scene& scene, AssetLibrary& assets, Entity e, State& s);
    void mapRoads();
    static std::uint64_t key(int x, int z) { return static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32 | static_cast<std::uint32_t>(z); }
    std::unordered_map<Entity, State> paths_;
    std::unordered_map<std::uint64_t, std::vector<RoadPiece>> roads_;
    std::uint64_t roadVersion_ = 0;
};

}  // namespace orange
