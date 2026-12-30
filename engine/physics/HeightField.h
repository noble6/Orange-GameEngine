#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "engine/physics/CollisionMesh.h"

namespace orange {

// A square of heights around the origin. The triangles for physics and rays come straight from the grid, so
// nothing has to be built and an edit costs nothing but the edit.
struct HeightField {
    static constexpr int kBlock = 16;  // Cells per side of a block with a known height range.

    int cells = 0;  // Per side.
    float cell = 1;
    std::vector<float> heights;  // (cells + 1) squared, rows along x.

    void resize(int cellCount, float cellSize);
    int side() const { return cells + 1; }
    float size() const { return static_cast<float>(cells) * cell; }
    float& at(int x, int z) { return heights[static_cast<std::size_t>(z) * static_cast<std::size_t>(side()) + static_cast<std::size_t>(x)]; }
    float at(int x, int z) const { return heights[static_cast<std::size_t>(z) * static_cast<std::size_t>(side()) + static_cast<std::size_t>(x)]; }
    float clamped(int x, int z) const;
    Vec3 point(int x, int z) const { return Vec3{(static_cast<float>(x) - static_cast<float>(cells) * 0.5f) * cell, clamped(x, z), (static_cast<float>(z) - static_cast<float>(cells) * 0.5f) * cell}; }
    Vec3 normal(int x, int z) const;
    // On the triangles, as physics sees it. Outside, the height of the nearest border.
    float height(float x, float z, Vec3* normal = nullptr) const;

    void updateBlocks(int x0, int z0, int x1, int z1);  // After heights in this range of points changed.
    Vec2 range(int x0, int z0, int x1, int z1) const;   // Lowest and highest point of a range of cells.
    Vec2 range() const;

    CollisionMesh::Triangle triangle(int x, int z, int which) const;
    bool raycast(const Vec3& origin, const Vec3& direction, float& distance, Vec3& normal) const;

    template <class Fn>
    void query(const Vec3& lo, const Vec3& hi, Fn&& fn) const {
        const float half = static_cast<float>(cells) * 0.5f;
        const auto cellOf = [&](float v) { return static_cast<int>(std::floor(std::fmin(std::fmax(v / cell + half, -1.0f), static_cast<float>(cells) + 1.0f))); };
        const int x1 = std::min(cellOf(hi.x), cells - 1);
        const int z1 = std::min(cellOf(hi.z), cells - 1);
        for (int z = std::max(cellOf(lo.z), 0); z <= z1; ++z) {
            for (int x = std::max(cellOf(lo.x), 0); x <= x1; ++x) {
                const float a = at(x, z);
                const float b = at(x + 1, z);
                const float c = at(x, z + 1);
                const float d = at(x + 1, z + 1);
                if (std::max(std::max(a, b), std::max(c, d)) < lo.y || std::min(std::min(a, b), std::min(c, d)) > hi.y) continue;
                fn(triangle(x, z, 0));
                fn(triangle(x, z, 1));
            }
        }
    }

private:
    std::vector<Vec2> blocks_;  // Lowest and highest.
    int blockSide() const { return (cells + kBlock - 1) / kBlock; }
};

template <class Fn>
void CollisionMesh::query(const Vec3& lo, const Vec3& hi, Fn&& fn) const {
    if (field_ != nullptr) field_->query(lo, hi, fn);
    else queryTree(lo, hi, fn);
}

}  // namespace orange
