#include <algorithm>
#include <cmath>
#include <numbers>

#include "engine/geometry/PolyMesh.h"
#include "engine/core/Calc.h"

namespace orange {
namespace {

constexpr float kPi = std::numbers::pi_v<float>;

// Around the y axis, so that it goes up. mode 0: standing. 1: its depth runs along z. 2: its depth runs along x.
void lay(PolyMesh& m, int mode, float depth) {
    for (Vec3& p : m.points) {
        if (mode == 1) p = Vec3{p.x, -p.z, p.y - depth * 0.5f};
        if (mode == 2) p = Vec3{p.y - depth * 0.5f, -p.z, -p.x};
    }
}

// From a picture of it, x to the right and y up.
PolyMesh profile(const std::vector<Vec2>& outline, float depth, int mode) {
    std::vector<Vec3> flat;
    for (const Vec2& p : outline) flat.push_back({p.x, 0, -p.y});
    PolyMesh m = prism(flat, depth);
    lay(m, mode, depth);
    return m;
}

std::vector<Vec3> circle(int sides, float rx, float rz) {
    std::vector<Vec3> out;
    for (int i = 0; i < sides; ++i) {
        const float a = 2 * kPi * static_cast<float>(i) / static_cast<float>(sides);
        out.push_back({calc::sin(a) * rx, 0, calc::cos(a) * rz});
    }
    return out;
}

// Pictures run around a round wall without a break, except once.
void wrap(PolyMesh& m, int first, int count) {
    float way = 0;
    for (int f = first; f < first + count; ++f) {
        PolyFace& g = m.faces[static_cast<std::size_t>(f)];
        const Vec3 a = m.points[static_cast<std::size_t>(g.points[0])], b = m.points[static_cast<std::size_t>(g.points[1])];
        const float wide = length(b - a);
        g.uv = {{way, -a.y}, {way + wide, -b.y}};
        if (g.points.size() == 4) g.uv.push_back({way + wide, -m.points[static_cast<std::size_t>(g.points[2])].y});
        g.uv.push_back({g.points.size() == 4 ? way : way + wide * 0.5f, -m.points[static_cast<std::size_t>(g.points.back())].y});
        way += wide;
    }
}

float roundness(int sides) { return std::clamp(360.0f / static_cast<float>(sides) + 1, 30.0f, 80.0f); }

}  // namespace

PolyMesh prism(const std::vector<Vec3>& footprint, float height) {
    PolyMesh m;
    std::vector<Vec3> p = footprint;
    float turn = 0;
    for (std::size_t i = 0; i < p.size(); ++i) turn += cross(p[i], p[(i + 1) % p.size()]).y;
    if (p.size() < 3 || turn == 0 || height == 0) return m;
    if (turn < 0) std::reverse(p.begin(), p.end());
    const int n = static_cast<int>(p.size());
    const float low = std::min(height, 0.0f), high = std::max(height, 0.0f);
    for (const Vec3& q : p) m.points.push_back({q.x, q.y + low, q.z});
    for (const Vec3& q : p) m.points.push_back({q.x, q.y + high, q.z});
    for (int i = 0; i < n; ++i) {
        PolyFace f;
        f.points = {i, (i + 1) % n, n + (i + 1) % n, n + i};
        m.faces.push_back(std::move(f));
    }
    PolyFace top, bottom;
    for (int i = 0; i < n; ++i) {
        top.points.push_back(n + i);
        bottom.points.push_back(n - 1 - i);
    }
    m.faces.push_back(std::move(top));
    m.faces.push_back(std::move(bottom));
    return m;
}

PolyMesh make(const PolyRecipe& r) {
    const Vec3 size = maxVec(r.size, Vec3{0.01f, 0.01f, 0.01f});
    const float x = size.x * 0.5f, y = size.y, z = size.z * 0.5f;
    const int sides = std::clamp(r.sides, 3, 128), steps = std::clamp(r.steps, 1, 128);
    const float thick = std::clamp(r.thick, 0.005f, std::min(x, z) * 0.95f);
    const std::vector<Vec3> square{{-x, 0, z}, {x, 0, z}, {x, 0, -z}, {-x, 0, -z}};
    PolyMesh m;
    switch (r.kind) {
        case PolyRecipe::Plane: {
            m.points = square;
            PolyFace f;
            f.points = {0, 1, 2, 3};
            m.faces.push_back(f);
            return m;
        }
        case PolyRecipe::Cylinder:
            m = prism(circle(sides, x, z), y);
            wrap(m, 0, sides);
            m.smooth = roundness(sides);
            return m;
        case PolyRecipe::Cone: {
            m.points = circle(sides, x, z);
            m.points.push_back({0, y, 0});
            PolyFace bottom;
            for (int i = 0; i < sides; ++i) {
                PolyFace f;
                f.points = {i, (i + 1) % sides, sides};
                m.faces.push_back(f);
                bottom.points.push_back(sides - 1 - i);
            }
            m.faces.push_back(bottom);
            wrap(m, 0, sides);
            m.smooth = roundness(sides);
            return m;
        }
        case PolyRecipe::Sphere: {
            const int rows = std::max(steps, 2);
            m.points.push_back({0, 0, 0});
            for (int k = 1; k < rows; ++k) {
                const float a = kPi * static_cast<float>(k) / static_cast<float>(rows);
                for (Vec3 p : circle(sides, x * calc::sin(a), z * calc::sin(a))) m.points.push_back({p.x, y * 0.5f * (1 - calc::cos(a)), p.z});
            }
            m.points.push_back({0, y, 0});
            const int top = static_cast<int>(m.points.size()) - 1;
            const float around = kPi * (x + z);
            for (int k = 0; k < rows; ++k) {
                for (int i = 0; i < sides; ++i) {
                    const int a = 1 + (k - 1) * sides + i, b = 1 + (k - 1) * sides + (i + 1) % sides;
                    const float u = around * static_cast<float>(i) / static_cast<float>(sides), w = around / static_cast<float>(sides);
                    const float v = -y * 0.5f * kPi * static_cast<float>(k) / static_cast<float>(rows), h = y * 0.5f * kPi / static_cast<float>(rows);
                    PolyFace f;
                    if (k == 0) {
                        f.points = {0, b + sides, a + sides};
                        f.uv = {{u + w * 0.5f, v}, {u + w, v - h}, {u, v - h}};
                    } else if (k == rows - 1) {
                        f.points = {a, b, top};
                        f.uv = {{u, v}, {u + w, v}, {u + w * 0.5f, v - h}};
                    } else {
                        f.points = {a, b, b + sides, a + sides};
                        f.uv = {{u, v}, {u + w, v}, {u + w, v - h}, {u, v - h}};
                    }
                    m.faces.push_back(std::move(f));
                }
            }
            m.smooth = std::max(roundness(sides), roundness(rows * 2));
            return m;
        }
        case PolyRecipe::Pipe: {
            for (const float high : {0.0f, y}) {
                for (Vec3 p : circle(sides, x, z)) m.points.push_back({p.x, high, p.z});
                for (Vec3 p : circle(sides, x - thick, z - thick)) m.points.push_back({p.x, high, p.z});
            }
            const auto quad = [&](int a, int b, int c, int d) {
                PolyFace f;
                f.points = {a, b, c, d};
                m.faces.push_back(f);
            };
            const int n = sides;
            for (int i = 0; i < n; ++i) quad(i, (i + 1) % n, 2 * n + (i + 1) % n, 2 * n + i);
            for (int i = 0; i < n; ++i) quad(n + (i + 1) % n, n + i, 3 * n + i, 3 * n + (i + 1) % n);
            for (int i = 0; i < n; ++i) quad(2 * n + i, 2 * n + (i + 1) % n, 3 * n + (i + 1) % n, 3 * n + i);
            for (int i = 0; i < n; ++i) quad((i + 1) % n, i, n + i, n + (i + 1) % n);
            wrap(m, 0, n);
            wrap(m, n, n);
            m.smooth = roundness(sides);
            return m;
        }
        case PolyRecipe::Stairs: {
            // Up and away.
            std::vector<Vec2> p{{-z, 0}, {z, 0}};
            for (int k = steps; k > 0; --k) {
                const float h = y * static_cast<float>(k) / static_cast<float>(steps);
                p.push_back({-z + size.z * static_cast<float>(k) / static_cast<float>(steps), h});
                p.push_back({-z + size.z * static_cast<float>(k - 1) / static_cast<float>(steps), h});
            }
            return profile(p, size.x, 2);
        }
        case PolyRecipe::Ramp: return profile({{-z, 0}, {z, 0}, {z, y}}, size.x, 2);
        case PolyRecipe::Arch: {
            const float wide = x - std::min(thick, x * 0.95f);
            const float high = std::min(wide, y * 0.95f);
            const float leg = std::max(y - std::min(thick, y * 0.5f) - high, 0.0f);
            const float top = std::min(leg + high, y * 0.98f) - leg;
            std::vector<Vec2> p{{-x, 0}, {-wide, 0}};
            for (int k = leg > 0 ? 0 : 1; k <= sides - (leg > 0 ? 0 : 1); ++k) {
                const float a = kPi * static_cast<float>(k) / static_cast<float>(sides);
                p.push_back({-calc::cos(a) * wide, leg + calc::sin(a) * top});
            }
            p.insert(p.end(), {{wide, 0}, {x, 0}, {x, y}, {-x, y}});
            m = profile(p, size.z, 1);
            m.smooth = roundness(sides * 2);
            return m;
        }
        case PolyRecipe::Wall: {
            const float half = std::clamp(r.opening.x * 0.5f, 0.0f, x * 0.98f), high = std::clamp(r.opening.y, 0.0f, y * 0.98f);
            if (half <= 0 || high <= 0) break;
            return profile({{-x, 0}, {-half, 0}, {-half, high}, {half, high}, {half, 0}, {x, 0}, {x, y}, {-x, y}}, size.z, 1);
        }
        case PolyRecipe::Room: {
            const float wall = std::min(thick, y * 0.45f);
            const auto box = [](const Vec3& lo, const Vec3& hi) {
                PolyMesh b = prism({{lo.x, lo.y, hi.z}, {hi.x, lo.y, hi.z}, {hi.x, lo.y, lo.z}, {lo.x, lo.y, lo.z}}, hi.y - lo.y);
                return b;
            };
            m = combine(prism(square, y), box({-x + wall, wall, -z + wall}, {x - wall, y - wall, z - wall}), Combine::Subtract);
            const float half = std::min(r.opening.x * 0.5f, (x - wall) * 0.98f), high = std::min(r.opening.y, (y - wall * 2) * 0.98f);
            if (half > 0 && high > 0) m = combine(m, box({-half, wall, z - wall * 1.5f}, {half, wall + high, z + wall}), Combine::Subtract);
            return m;
        }
        default: break;
    }
    return prism(square, y);
}

}  // namespace orange
