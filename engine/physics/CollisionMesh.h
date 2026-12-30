#pragma once

#include <cstdint>
#include <vector>

#include "engine/core/Math.h"

namespace orange {

// Triangle geometry for static and kinematic colliders, with a bounding volume hierarchy so a query
// only looks at the triangles near it. Built once per mesh and shared by every body that uses it.
class CollisionMesh {
public:
    struct Triangle {
        Vec3 v[3];
        Vec3 normal{};
        // Bit i: the edge from v[i] to v[i + 1] sticks out. Bodies sliding over a flat or concave
        // seam must not catch on it, so contacts on the other edges use the face normal.
        std::uint32_t activeEdges = 0;
    };

    CollisionMesh(const std::vector<Vec3>& positions, const std::vector<std::uint32_t>& indices);

    const std::vector<Triangle>& triangles() const { return triangles_; }
    Vec3 boundsMin() const { return nodes_.empty() ? Vec3{} : nodes_[0].lo; }
    Vec3 boundsMax() const { return nodes_.empty() ? Vec3{} : nodes_[0].hi; }

    // Calls fn(triangle index) for every triangle whose bounds touch the box.
    template <class Fn>
    void query(const Vec3& lo, const Vec3& hi, Fn&& fn) const {
        if (nodes_.empty()) return;
        int stack[kMaxDepth];
        int top = 0;
        stack[top++] = 0;
        while (top > 0) {
            const Node& n = nodes_[static_cast<std::size_t>(stack[--top])];
            if (n.lo.x > hi.x || n.hi.x < lo.x || n.lo.y > hi.y || n.hi.y < lo.y || n.lo.z > hi.z || n.hi.z < lo.z) continue;
            if (n.count > 0) {
                for (int i = 0; i < n.count; ++i) {
                    const Triangle& t = triangles_[static_cast<std::size_t>(n.first + i)];
                    const Vec3 a = minVec(t.v[0], minVec(t.v[1], t.v[2]));
                    const Vec3 b = maxVec(t.v[0], maxVec(t.v[1], t.v[2]));
                    if (a.x <= hi.x && b.x >= lo.x && a.y <= hi.y && b.y >= lo.y && a.z <= hi.z && b.z >= lo.z) fn(n.first + i);
                }
            } else {
                stack[top++] = n.first + 1;
                stack[top++] = n.first;
            }
        }
    }

    // Nearest hit from either side. The direction does not have to be normalized; distance is in its units.
    bool raycast(const Vec3& origin, const Vec3& direction, float& distance, Vec3& normal) const;

private:
    static constexpr int kMaxDepth = 64;
    static constexpr int kLeaf = 4;
    struct Node {
        Vec3 lo{};
        Vec3 hi{};
        int first = 0;  // First triangle of a leaf, or the left child. The right child follows it.
        int count = 0;
    };
    void build(std::size_t node, int first, int count);

    std::vector<Triangle> triangles_;
    std::vector<Node> nodes_;
};

}  // namespace orange
