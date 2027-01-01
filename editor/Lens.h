#pragma once

#include <imgui.h>

#include <algorithm>
#include <cmath>

#include "editor/Editor.h"

namespace orange {

// From the world to the picture, and how large things are there.
struct Lens {
    Mat4 m;
    Vec3 eye;
    ImVec2 origin, size;
    float scale = 1;
    Lens(const CameraView& v, const ImVec2& o, const ImVec2& s, const Mat4& world) : eye(v.position), origin(o), size(s) {
        m = gizmoProjection(v.fov, s.x / s.y) * SceneRenderer::viewMatrix(v) * world;
        scale = s.y / (2 * std::tan(radians(v.fov) * 0.5f));
    }
    Vec4 clip(const Vec3& p) const { return m * Vec4{p.x, p.y, p.z, 1}; }
    ImVec2 on(const Vec4& c) const { return {origin.x + (c.x / c.w * 0.5f + 0.5f) * size.x, origin.y + (0.5f - c.y / c.w * 0.5f) * size.y}; }
    bool at(const Vec3& p, ImVec2& out) const {
        const Vec4 c = clip(p);
        if (c.w < 0.02f) return false;
        out = on(c);
        return true;
    }
    // What is left of a line in front of the eye.
    bool line(const Vec3& a, const Vec3& b, ImVec2& x, ImVec2& y) const {
        Vec4 p = clip(a), q = clip(b);
        constexpr float kNear = 0.02f;
        if (p.w < kNear && q.w < kNear) return false;
        const auto cut = [&](Vec4& from, const Vec4& to) {
            if (from.w >= kNear) return;
            const float t = (kNear - from.w) / (to.w - from.w);
            from = Vec4{from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t, 0, kNear};
        };
        cut(p, q);
        cut(q, p);
        x = on(p);
        y = on(q);
        return true;
    }
};

inline float toSegment(const ImVec2& p, const ImVec2& a, const ImVec2& b, float& t) {
    const ImVec2 d(b.x - a.x, b.y - a.y);
    const float l = d.x * d.x + d.y * d.y;
    t = l > 0 ? std::clamp(((p.x - a.x) * d.x + (p.y - a.y) * d.y) / l, 0.0f, 1.0f) : 0;
    return std::hypot(p.x - a.x - d.x * t, p.y - a.y - d.y * t);
}

inline float worldScale(const Mat4& m) {
    return std::cbrt(length(transformDirection(m, {1, 0, 0})) * length(transformDirection(m, {0, 1, 0})) * length(transformDirection(m, {0, 0, 1})));
}

// The nearest face of a shape that looks this way, or -1. Triangles: of each face, as PolyMesh::triangles() has them.
int rayFace(const PolyMesh& m, const std::vector<std::vector<int>>& triangles, const Vec3& from, const Vec3& way, float& distance);

}  // namespace orange
