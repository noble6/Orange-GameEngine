#pragma once

#include <map>
#include <vector>

#include "engine/scene/Scene.h"

namespace orange {

class AssetLibrary;

// A mesh is drawn with one material. So a shape with several of them gets a hidden child for each one after the first,
// and culling, shadows and batching treat those like any other mesh.
class ShapeParts {
public:
    void sync(Scene& scene, AssetLibrary& assets);

private:
    void update(Scene& scene, AssetLibrary& assets, Entity e);
    std::map<Entity, std::vector<Entity>> shapes_;  // Everything that shows a shape, and the children it got.
    std::uint64_t seen_ = 0;
    std::uint64_t version_ = 0;
    std::vector<Entity> changed_;
};

}  // namespace orange
