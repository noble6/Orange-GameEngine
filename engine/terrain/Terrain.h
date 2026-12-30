#pragma once

#include <filesystem>
#include <memory>
#include <string>

#include "engine/physics/HeightField.h"

namespace orange {

struct MeshAsset;

// The ground of a level: heights, and how much of four materials lies on every point. Lives in a .terrain file.
// It is drawn as chunks of 64 by 64 cells with their own detail levels, which are ordinary meshes to the renderer.
struct TerrainAsset : HeightField {
    static constexpr int kChunk = 64;
    static constexpr int kLayers = 4;
    static constexpr int kMaxCells = 2048;

    std::string name;
    std::vector<std::uint32_t> weights;  // One byte per layer, adding up to 255. As many as heights.
    std::uint64_t version = 1;
    std::filesystem::file_time_type modified{};
    std::vector<int> meshes;  // Asset ids by chunk.
    int weightTexture = 0;
    std::unique_ptr<CollisionMesh> collision;

    void create(int cellCount, float cellSize);
    bool read(const std::filesystem::path& file);
    bool write(const std::filesystem::path& file) const;

    int chunkSide() const { return cells / kChunk; }
    Vec3 chunkOrigin(int chunk) const;
    void buildChunk(int chunk, MeshAsset& out) const;

    std::uint32_t& weightAt(int x, int z) { return weights[static_cast<std::size_t>(z) * static_cast<std::size_t>(side()) + static_cast<std::size_t>(x)]; }
    // The layer that covers most of a place.
    int layerAt(float x, float z) const;
};

// Tools. Each works on the points of a rectangle and leaves updating blocks and meshes to the caller.
struct TerrainBrush {
    enum Mode { Raise, Lower, Smooth, Flatten, Noise, Erode, Paint };
    int mode = Raise;
    float radius = 8;
    float strength = 0.5f;
    float hardness = 0.3f;  // Part of the radius with full effect.
    int layer = 0;
    float target = 0;  // For Flatten.
    std::uint32_t seed = 1;
};
struct TerrainRect {
    int x0 = 0;
    int z0 = 0;
    int x1 = -1;  // Inclusive.
    int z1 = -1;
    bool empty() const { return x1 < x0 || z1 < z0; }
    void add(const TerrainRect& r);
};
TerrainRect applyBrush(TerrainAsset& t, const TerrainBrush& brush, const Vec2& center, float seconds);

struct TerrainRecipe {
    std::uint32_t seed = 1;
    float height = 40;
    float feature = 180;  // Size of the hills in meters.
    float ridges = 0.4f;  // From round hills to sharp mountains.
    int erosion = 60;     // Thousand drops of rain per square kilometer times ten.
    float flatMiddle = 0; // Radius of a plain around the origin.
};
void generateTerrain(TerrainAsset& t, const TerrainRecipe& recipe);
// Rain that carries soil downhill. drops fall at random inside the rectangle.
TerrainRect erodeTerrain(TerrainAsset& t, const TerrainRect& area, int drops, std::uint32_t seed);
// Ground 0 on flat land, 1 where soil gathers, 2 on steep slopes, 3 above the snow line.
void autoPaint(TerrainAsset& t, float steep, float snowLine);

}  // namespace orange
