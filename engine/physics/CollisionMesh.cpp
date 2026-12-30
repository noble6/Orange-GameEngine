#include "engine/physics/CollisionMesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>

#include "engine/physics/HeightField.h"

namespace orange {
namespace {

float axisOf(const Vec3& v, int i) {
    return i == 0 ? v.x : (i == 1 ? v.y : v.z);
}

bool rayBox(const Vec3& o, const Vec3& inv, const Vec3& lo, const Vec3& hi, float limit, float& entry) {
    float near = 0;
    float far = limit;
    for (int i = 0; i < 3; ++i) {
        float a = (axisOf(lo, i) - axisOf(o, i)) * axisOf(inv, i);
        float b = (axisOf(hi, i) - axisOf(o, i)) * axisOf(inv, i);
        if (a > b) std::swap(a, b);
        near = a > near ? a : near;  // Written so a NaN from 0 * inf leaves the interval alone.
        far = b < far ? b : far;
    }
    entry = near;
    return near <= far;
}

}  // namespace

CollisionMesh::CollisionMesh(const std::vector<Vec3>& positions, const std::vector<std::uint32_t>& indices) {
    // Vertices are split where normals or texture coordinates differ, so weld by position to find neighbours.
    std::map<std::array<float, 3>, std::uint32_t> welded;
    std::vector<std::uint32_t> ids(positions.size());
    for (std::size_t i = 0; i < positions.size(); ++i) {
        const Vec3& p = positions[i];
        ids[i] = welded.try_emplace({p.x + 0.0f, p.y + 0.0f, p.z + 0.0f}, static_cast<std::uint32_t>(welded.size())).first->second;
    }
    struct Side {
        int triangle;
        int edge;
    };
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::vector<Side>> edges;
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        Triangle t;
        std::uint32_t id[3];
        for (std::size_t k = 0; k < 3; ++k) {
            t.v[k] = positions[indices[i + k]];
            id[k] = ids[indices[i + k]];
        }
        t.normal = normalizedOrZero(cross(t.v[1] - t.v[0], t.v[2] - t.v[0]));
        if (lengthSquared(t.normal) < 0.5f) continue;  // Degenerate.
        t.activeEdges = 7;
        const int self = static_cast<int>(triangles_.size());
        triangles_.push_back(t);
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t a = id[k];
            const std::uint32_t b = id[(k + 1) % 3];
            edges[{std::min(a, b), std::max(a, b)}].push_back({self, k});
        }
    }
    for (const auto& [key, sides] : edges) {
        if (sides.size() != 2) continue;  // An open border sticks out, and so does anything irregular.
        Triangle& a = triangles_[static_cast<std::size_t>(sides[0].triangle)];
        Triangle& b = triangles_[static_cast<std::size_t>(sides[1].triangle)];
        const Vec3 far = b.v[(sides[1].edge + 2) % 3] - a.v[sides[0].edge];
        const bool concave = dot(far, a.normal) > -1e-4f * length(far);
        if (concave || dot(a.normal, b.normal) > 0.9986f) {  // Under 3 degrees counts as flat.
            a.activeEdges &= ~(1u << sides[0].edge);
            b.activeEdges &= ~(1u << sides[1].edge);
        }
    }
    if (!triangles_.empty()) {
        nodes_.reserve(triangles_.size());
        nodes_.emplace_back();
        build(0, 0, static_cast<int>(triangles_.size()));
    }
}

void CollisionMesh::build(std::size_t node, int first, int count) {
    const auto begin = triangles_.begin() + first;
    const auto middle = [](const Triangle& t, int axis) { return axisOf(t.v[0], axis) + axisOf(t.v[1], axis) + axisOf(t.v[2], axis); };
    Vec3 lo{1e30f, 1e30f, 1e30f};
    Vec3 hi = -lo;
    Vec3 centerLo = lo;
    Vec3 centerHi = hi;
    for (auto t = begin; t != begin + count; ++t) {
        for (const Vec3& v : t->v) {
            lo = minVec(lo, v);
            hi = maxVec(hi, v);
        }
        const Vec3 c{middle(*t, 0), middle(*t, 1), middle(*t, 2)};
        centerLo = minVec(centerLo, c);
        centerHi = maxVec(centerHi, c);
    }
    nodes_[node].lo = lo;
    nodes_[node].hi = hi;
    if (count <= kLeaf) {
        nodes_[node].first = first;
        nodes_[node].count = count;
        return;
    }
    const Vec3 size = centerHi - centerLo;
    const int axis = size.x >= size.y && size.x >= size.z ? 0 : (size.y >= size.z ? 1 : 2);
    // Halving keeps the tree balanced, which bounds the traversal stack.
    const int half = count / 2;
    std::nth_element(begin, begin + half, begin + count, [&](const Triangle& a, const Triangle& b) { return middle(a, axis) < middle(b, axis); });
    const std::size_t left = nodes_.size();
    nodes_.emplace_back();
    nodes_.emplace_back();
    nodes_[node].first = static_cast<int>(left);
    nodes_[node].count = 0;
    build(left, first, half);
    build(left + 1, first + half, count - half);
}

Vec3 CollisionMesh::boundsMin() const {
    if (field_ != nullptr) return Vec3{-field_->size() * 0.5f, field_->range().x, -field_->size() * 0.5f};
    return nodes_.empty() ? Vec3{} : nodes_[0].lo;
}

Vec3 CollisionMesh::boundsMax() const {
    if (field_ != nullptr) return Vec3{field_->size() * 0.5f, field_->range().y, field_->size() * 0.5f};
    return nodes_.empty() ? Vec3{} : nodes_[0].hi;
}

bool CollisionMesh::raycast(const Vec3& o, const Vec3& d, float& distance, Vec3& normal) const {
    if (field_ != nullptr) return field_->raycast(o, d, distance, normal);
    if (nodes_.empty()) return false;
    const Vec3 inv{1.0f / d.x, 1.0f / d.y, 1.0f / d.z};
    bool hit = false;
    int stack[kMaxDepth];
    int top = 0;
    stack[top++] = 0;
    while (top > 0) {
        const Node& n = nodes_[static_cast<std::size_t>(stack[--top])];
        float entry = 0;
        if (!rayBox(o, inv, n.lo, n.hi, distance, entry)) continue;
        if (n.count == 0) {
            float left = 0;
            float right = 0;
            const Node& l = nodes_[static_cast<std::size_t>(n.first)];
            const Node& r = nodes_[static_cast<std::size_t>(n.first + 1)];
            const bool hitLeft = rayBox(o, inv, l.lo, l.hi, distance, left);
            const bool hitRight = rayBox(o, inv, r.lo, r.hi, distance, right);
            const bool leftFirst = left <= right;  // The nearer child goes on top of the stack.
            if (leftFirst ? hitRight : hitLeft) stack[top++] = n.first + (leftFirst ? 1 : 0);
            if (leftFirst ? hitLeft : hitRight) stack[top++] = n.first + (leftFirst ? 0 : 1);
            continue;
        }
        for (int i = 0; i < n.count; ++i) {
            const Triangle& t = triangles_[static_cast<std::size_t>(n.first + i)];
            const Vec3 e1 = t.v[1] - t.v[0];
            const Vec3 e2 = t.v[2] - t.v[0];
            const Vec3 p = cross(d, e2);
            const float det = dot(e1, p);
            if (std::fabs(det) < 1e-12f) continue;
            const Vec3 s = o - t.v[0];
            const float u = dot(s, p) / det;
            const Vec3 q = cross(s, e1);
            const float v = dot(d, q) / det;
            const float at = dot(e2, q) / det;
            if (u >= 0 && v >= 0 && u + v <= 1 && at >= 0 && at < distance) {
                distance = at;
                normal = dot(t.normal, d) > 0 ? -t.normal : t.normal;
                hit = true;
            }
        }
    }
    return hit;
}

}  // namespace orange
