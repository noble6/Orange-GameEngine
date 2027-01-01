#pragma once
// Writes entities as a .glb file, which Blender and most other programs open: meshes in full detail, materials with
// their pictures, characters with their bones and clips, and the same tree of objects. What is used several times is stored once.

#include <filesystem>
#include <string>
#include <vector>

#include "engine/scene/Scene.h"

namespace orange {

class AssetLibrary;

struct GltfReport {
    int objects = 0;
    int meshes = 0;
    int materials = 0;
    int pictures = 0;
    int clips = 0;
    std::size_t triangles = 0;
    std::size_t bytes = 0;
    std::vector<std::string> notes;  // What could not be taken along.
};

// An empty text if it worked, otherwise why not. Then no file was changed.
std::string writeGltf(Scene& scene, AssetLibrary& assets, const std::vector<Entity>& roots, const std::filesystem::path& file, GltfReport* report = nullptr);

}  // namespace orange
