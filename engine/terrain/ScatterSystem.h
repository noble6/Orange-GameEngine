#pragma once

#include <array>
#include <unordered_map>
#include <vector>

#include "engine/scene/Scene.h"

namespace orange {

class AssetLibrary;
class PathSystem;

// Plants the things of every Scatter as hidden children of its entity. They are ordinary objects to everything else:
// culled, simplified and shadowed like any mesh, and solid when their source has colliders.
class ScatterSystem {
public:
    // Nothing grows on the roads of the paths.
    void sync(Scene& scene, AssetLibrary& assets, const PathSystem* paths = nullptr);
    void replant() {  // After prefabs changed.
        for (auto& [e, s] : spawned_) s.waited = -1;
    }
    std::size_t planted(Entity e) const {
        const auto it = spawned_.find(e);
        return it != spawned_.end() ? it->second.places : 0;
    }

    struct Part {
        Vec3 position;
        Quat rotation;
        Vec3 scale;
        MeshRenderer mesh;
        Collider collider;
        bool hasMesh = false;
        bool solid = false;
    };
    // What one thing is made of: a prefab, a model or a mesh.
    static std::vector<Part> parts(Scene& scene, AssetLibrary& assets, const Scatter& recipe);

private:
    // Everything that decides where things stand.
    struct Cause {
        Scatter recipe;
        std::array<float, 16> world{};
        std::uint64_t ground = 0;  // Sum of the versions of all terrains.
        std::uint64_t water = 0;
        std::uint64_t roads = 0;
        bool operator==(const Cause&) const = default;
    };
    struct Spawned {
        Cause planted;
        Cause seen;
        int waited = -1;  // Frames since the cause last changed. -1 before the first planting.
        std::size_t places = 0;
        std::vector<Entity> things;
    };
    void plant(Scene& scene, AssetLibrary& assets, Entity e, Spawned& s, const PathSystem* paths);
    std::unordered_map<Entity, Spawned> spawned_;
};

}  // namespace orange
