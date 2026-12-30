#pragma once

#include <unordered_map>
#include <vector>

#include "engine/scene/Scene.h"

namespace orange {

class AssetLibrary;

// Keeps the chunks of every Terrain as hidden children of its entity, so that culling, shadows, detail levels and
// bounce light treat them like any other mesh.
class TerrainSystem {
public:
    void sync(Scene& scene, AssetLibrary& assets);
    // The ground under a point in the world. Returns false where there is none.
    static bool ground(Scene& scene, AssetLibrary& assets, float x, float z, Vec3& point, Vec3& normal, int* layer = nullptr, Entity* terrain = nullptr);

private:
    struct Spawned {
        std::string file;
        std::uint64_t version = 0;
        std::vector<Entity> chunks;
    };
    std::unordered_map<Entity, Spawned> spawned_;
};

}  // namespace orange
