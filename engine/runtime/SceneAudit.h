#pragma once

#include <functional>
#include <string>
#include <vector>

#include "engine/assets/AssetLibrary.h"
#include "engine/scene/Scene.h"

namespace orange {

// Something in a scene that is broken, or that costs time without adding to the picture.
struct Finding {
    enum Level { Error, Warning, Hint };
    Level level = Hint;
    std::string code;  // Stable name for scripts, e.g. "missing-mesh".
    std::string title;
    std::string detail;
    std::vector<Entity> entities;
    std::string asset;     // The file to change, if any.
    std::string fixLabel;  // Empty when only a person can decide.
    std::function<void(Scene&)> fix;  // Touches nothing but the listed entities.
};

struct MeshCost {
    std::string mesh;
    std::uint32_t instances = 0;
    std::uint64_t triangles = 0;  // Of one instance at full detail.
    std::uint64_t bytes = 0;      // Vertices and indices, shared by all instances.
    int lods = 0;
    std::vector<Entity> entities;
};

struct SceneAudit {
    std::vector<Finding> findings;
    std::vector<MeshCost> meshes;  // Most expensive first.
    std::uint64_t textureBytes = 0;
    std::uint64_t meshBytes = 0;
    int errors() const;
};

// Works without a GPU, so it can also gate a build: orange_player project --audit
// Pictures that are still being imported count as nothing, unless it waits for them.
SceneAudit auditScene(Scene& scene, AssetLibrary& assets, bool wait = false);

}  // namespace orange
