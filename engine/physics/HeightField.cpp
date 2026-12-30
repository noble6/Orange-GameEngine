#include "engine/physics/HeightField.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace orange {

void HeightField::resize(int cellCount, float cellSize) {
    cells = cellCount;
    cell = cellSize;
    heights.assign(static_cast<std::size_t>(side()) * static_cast<std::size_t>(side()), 0.0f);
    blocks_.assign(static_cast<std::size_t>(blockSide()) * static_cast<std::size_t>(blockSide()), Vec2{0, 0});
}

float HeightField::clamped(int x, int z) const { return at(std::clamp(x, 0, cells), std::clamp(z, 0, cells)); }

Vec3 HeightField::normal(int x, int z) const {
    const int l = std::max(x - 1, 0);
    const int r = std::min(x + 1, cells);
    const int b = std::max(z - 1, 0);
    const int f = std::min(z + 1, cells);
    return normalizedOrZero(Vec3{(at(l, z) - at(r, z)) / (static_cast<float>(r - l) * cell), 1, (at(x, b) - at(x, f)) / (static_cast<float>(f - b) * cell)});
}

float HeightField::height(float px, float pz, Vec3* normal) const {
    if (cells == 0) return 0;
    const float gx = std::clamp(px / cell + static_cast<float>(cells) * 0.5f, 0.0f, static_cast<float>(cells));
    const float gz = std::clamp(pz / cell + static_cast<float>(cells) * 0.5f, 0.0f, static_cast<float>(cells));
    const int x = std::min(static_cast<int>(gx), cells - 1);
    const int z = std::min(static_cast<int>(gz), cells - 1);
    const float u = gx - static_cast<float>(x);
    const float v = gz - static_cast<float>(z);
    const float a = at(x, z);
    const float d = at(x + 1, z + 1);
    float dx = 0;
    float dz = 0;
    if (v >= u) {
        dz = at(x, z + 1) - a;
        dx = d - at(x, z + 1);
    } else {
        dx = at(x + 1, z) - a;
        dz = d - at(x + 1, z);
    }
    if (normal != nullptr) *normal = normalizedOrZero(Vec3{-dx / cell, 1, -dz / cell});
    return a + dx * u + dz * v;
}

void HeightField::updateBlocks(int x0, int z0, int x1, int z1) {
    const int n = blockSide();
    const int last = n - 1;
    for (int bz = std::max((z0 - 1) / kBlock, 0); bz <= std::min(z1 / kBlock, last); ++bz) {
        for (int bx = std::max((x0 - 1) / kBlock, 0); bx <= std::min(x1 / kBlock, last); ++bx) {
            Vec2 r{FLT_MAX, -FLT_MAX};
            for (int z = bz * kBlock; z <= std::min((bz + 1) * kBlock, cells); ++z) {
                for (int x = bx * kBlock; x <= std::min((bx + 1) * kBlock, cells); ++x) {
                    r.x = std::min(r.x, at(x, z));
                    r.y = std::max(r.y, at(x, z));
                }
            }
            blocks_[static_cast<std::size_t>(bz * n + bx)] = r;
        }
    }
}

Vec2 HeightField::range(int x0, int z0, int x1, int z1) const {
    Vec2 r{FLT_MAX, -FLT_MAX};
    for (int bz = z0 / kBlock; bz <= (z1 - 1) / kBlock; ++bz) {
        for (int bx = x0 / kBlock; bx <= (x1 - 1) / kBlock; ++bx) {
            const Vec2& b = blocks_[static_cast<std::size_t>(bz * blockSide() + bx)];
            r.x = std::min(r.x, b.x);
            r.y = std::max(r.y, b.y);
        }
    }
    return r;
}

Vec2 HeightField::range() const { return cells > 0 ? range(0, 0, cells, cells) : Vec2{0, 0}; }

CollisionMesh::Triangle HeightField::triangle(int x, int z, int which) const {
    CollisionMesh::Triangle t;
    t.v[0] = point(x, z);
    t.v[1] = which == 0 ? point(x, z + 1) : point(x + 1, z + 1);
    t.v[2] = which == 0 ? point(x + 1, z + 1) : point(x + 1, z);
    t.normal = normalizedOrZero(cross(t.v[1] - t.v[0], t.v[2] - t.v[0]));
    // The corner across each edge tells whether the ground bends down there. Only then can a body catch on it.
    const int across[2][3][2] = {{{x - 1, z}, {x + 1, z + 2}, {x + 1, z}}, {{x, z + 1}, {x + 2, z + 1}, {x, z - 1}}};
    for (int k = 0; k < 3; ++k) {
        const int ax = across[which][k][0];
        const int az = across[which][k][1];
        if (ax < 0 || az < 0 || ax > cells || az > cells) {
            t.activeEdges |= 1u << k;
            continue;
        }
        const Vec3 far = point(ax, az) - t.v[k];
        if (dot(far, t.normal) < -0.05f * length(far)) t.activeEdges |= 1u << k;
    }
    return t;
}

bool HeightField::raycast(const Vec3& o, const Vec3& d, float& distance, Vec3& normal) const {
    if (cells == 0) return false;
    // In cells, with the first corner at zero.
    const float half = static_cast<float>(cells) * 0.5f;
    const float px = o.x / cell + half;
    const float pz = o.z / cell + half;
    const float dx = d.x / cell;
    const float dz = d.z / cell;
    float start = 0;
    float end = distance;
    const auto clip = [&](float p, float v) {
        if (std::fabs(v) < 1e-12f) {
            if (p < 0 || p > static_cast<float>(cells)) end = -1;
            return;
        }
        const float a = -p / v;
        const float b = (static_cast<float>(cells) - p) / v;
        start = std::max(start, std::min(a, b));
        end = std::min(end, std::max(a, b));
    };
    clip(px, dx);
    clip(pz, dz);
    if (start > end) return false;

    // Steps through squares of the given size between two distances, until fn says that it is done.
    const auto walk = [&](float square, float from, float to, int limit, auto&& fn) {
        const float qx = px / square;
        const float qz = pz / square;
        const float vx = dx / square;
        const float vz = dz / square;
        int x = std::clamp(static_cast<int>(std::floor(qx + vx * from + (vx < 0 ? -1e-5f : 1e-5f))), 0, limit - 1);
        int z = std::clamp(static_cast<int>(std::floor(qz + vz * from + (vz < 0 ? -1e-5f : 1e-5f))), 0, limit - 1);
        const int sx = vx > 0 ? 1 : -1;
        const int sz = vz > 0 ? 1 : -1;
        const auto next = [](float q, float v, int c) { return std::fabs(v) < 1e-12f ? FLT_MAX : (static_cast<float>(v > 0 ? c + 1 : c) - q) / v; };
        float enter = from;
        for (int guard = 0; guard < limit * 2 + 4; ++guard) {
            const float tx = next(qx, vx, x);
            const float tz = next(qz, vz, z);
            const float leave = std::min(std::min(tx, tz), to);
            if (fn(x, z, enter, leave)) return true;
            if (leave >= to) return false;
            if (tx < tz) x += sx;
            else z += sz;
            if (x < 0 || z < 0 || x >= limit || z >= limit) return false;
            enter = leave;
        }
        return false;
    };
    return walk(static_cast<float>(kBlock), start, end, blockSide(), [&](int bx, int bz, float a, float b) {
        const Vec2& r = blocks_[static_cast<std::size_t>(bz * blockSide() + bx)];
        const float ya = o.y + d.y * a;
        const float yb = o.y + d.y * b;
        if (std::min(ya, yb) > r.y + 1e-3f || std::max(ya, yb) < r.x - 1e-3f) return false;
        return walk(1, a, b, cells, [&](int x, int z, float, float) {
            bool hit = false;
            for (int k = 0; k < 2; ++k) {
                const CollisionMesh::Triangle t = triangle(x, z, k);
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
                if (u < -1e-5f || v < -1e-5f || u + v > 1.00001f || at < 0 || at >= distance) continue;
                distance = at;
                normal = dot(t.normal, d) > 0 ? -t.normal : t.normal;
                hit = true;
            }
            return hit;
        });
    });
}

}  // namespace orange
