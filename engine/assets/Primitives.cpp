#include "engine/assets/Primitives.h"
#include "engine/core/Calc.h"

#include <functional>

namespace orange {
namespace {

using Vertices = std::vector<SourceVertex>;
using Indices = std::vector<std::uint32_t>;

// Tessellated parametric surface. Triangles wind counter clockwise when (du x dv) points outward.
void surface(Vertices& v, Indices& idx, int nu, int nv, const std::function<SourceVertex(float, float)>& f) {
    const std::uint32_t base = static_cast<std::uint32_t>(v.size());
    for (int j = 0; j <= nv; ++j) {
        for (int i = 0; i <= nu; ++i) {
            v.push_back(f(static_cast<float>(i) / static_cast<float>(nu), static_cast<float>(j) / static_cast<float>(nv)));
        }
    }
    const std::uint32_t stride = static_cast<std::uint32_t>(nu) + 1;
    for (int j = 0; j < nv; ++j) {
        for (int i = 0; i < nu; ++i) {
            const std::uint32_t a = base + static_cast<std::uint32_t>(j) * stride + static_cast<std::uint32_t>(i);
            for (const std::uint32_t k : {a, a + 1, a + stride + 1, a, a + stride + 1, a + stride}) {
                idx.push_back(k);
            }
        }
    }
}

void quad(Vertices& v, Indices& idx, Vec3 center, Vec3 du, Vec3 dv, int n = 1) {
    const Vec3 normal = normalizedOrZero(cross(du, dv));
    surface(v, idx, n, n, [&](float s, float t) {
        return SourceVertex{center + du * (s * 2 - 1) + dv * (t * 2 - 1), normal, Vec2{s, 1 - t}};
    });
}

void disc(Vertices& v, Indices& idx, float y, float radius, bool up, int n) {
    surface(v, idx, n, 1, [&](float s, float t) {
        const float a = s >= 1 ? 0.0f : s * 2 * kPi * (up ? 1.0f : -1.0f);
        const Vec3 d{calc::sin(a), 0, calc::cos(a)};
        const float r = radius * (1 - t);
        return SourceVertex{Vec3{d.x * r, y, d.z * r}, Vec3{0, up ? 1.0f : -1.0f, 0},
                            Vec2{0.5f + d.x * r, 0.5f + d.z * r}};
    });
}

Vec3 polar(float s, float phi) {
    const float a = s >= 1 ? 0.0f : s * 2 * kPi;  // Close the seam exactly, or pixels leak through it.
    return Vec3{calc::sin(a) * calc::cos(phi), calc::sin(phi), calc::cos(a) * calc::cos(phi)};
}

float hash(int x, int y) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393u + static_cast<std::uint32_t>(y) * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return static_cast<float>((h ^ (h >> 16)) & 0xFFFF) / 65535.0f;
}

float tiledNoise(float x, float y, int period) {
    const int xi = static_cast<int>(std::floor(x));
    const int yi = static_cast<int>(std::floor(y));
    const float fx = x - static_cast<float>(xi);
    const float fy = y - static_cast<float>(yi);
    const float ux = fx * fx * (3 - 2 * fx);
    const float uy = fy * fy * (3 - 2 * fy);
    const auto at = [&](int i, int j) { return hash((i % period + period) % period, (j % period + period) % period); };
    return mathLerp(mathLerp(at(xi, yi), at(xi + 1, yi), ux), mathLerp(at(xi, yi + 1), at(xi + 1, yi + 1), ux), uy);
}

float fbm(float u, float v, int period) {
    float sum = 0;
    float amplitude = 0.5f;
    for (int octave = 0; octave < 5; ++octave) {
        sum += amplitude * tiledNoise(u * static_cast<float>(period), v * static_cast<float>(period), period);
        period *= 2;
        amplitude *= 0.5f;
    }
    return sum;
}

}  // namespace

bool generatePrimitive(const std::string& name, Vertices& v, Indices& idx) {
    if (name == "builtin:cube") {
        const float h = 0.5f;
        quad(v, idx, {h, 0, 0}, {0, 0, -h}, {0, h, 0});
        quad(v, idx, {-h, 0, 0}, {0, 0, h}, {0, h, 0});
        quad(v, idx, {0, h, 0}, {h, 0, 0}, {0, 0, -h});
        quad(v, idx, {0, -h, 0}, {h, 0, 0}, {0, 0, h});
        quad(v, idx, {0, 0, h}, {h, 0, 0}, {0, h, 0});
        quad(v, idx, {0, 0, -h}, {-h, 0, 0}, {0, h, 0});
    } else if (name == "builtin:plane") {
        quad(v, idx, {0, 0, 0}, {0.5f, 0, 0}, {0, 0, -0.5f});
    } else if (name == "builtin:sphere") {
        surface(v, idx, 48, 24, [](float s, float t) {
            const Vec3 n = polar(s, (t - 0.5f) * kPi);
            return SourceVertex{n * 0.5f, n, Vec2{s, 1 - t}};
        });
    } else if (name == "builtin:capsule") {
        // Total height 2, radius 0.5, matching the default capsule collider.
        surface(v, idx, 32, 21, [](float s, float t) {
            const int row = static_cast<int>(t * 21 + 0.5f);
            const bool top = row > 10;
            const float phi = (static_cast<float>(top ? row - 11 : row - 10) / 10.0f) * kPi * 0.5f;
            const Vec3 n = polar(s, phi);
            return SourceVertex{n * 0.5f + Vec3{0, top ? 0.5f : -0.5f, 0}, n, Vec2{s, 1 - t}};
        });
    } else if (name == "builtin:cylinder") {
        surface(v, idx, 40, 1, [](float s, float t) {
            const Vec3 n = polar(s, 0);
            return SourceVertex{Vec3{n.x * 0.5f, t - 0.5f, n.z * 0.5f}, n, Vec2{s, 1 - t}};
        });
        disc(v, idx, 0.5f, 0.5f, true, 40);
        disc(v, idx, -0.5f, 0.5f, false, 40);
    } else if (name == "builtin:cone") {
        surface(v, idx, 40, 8, [](float s, float t) {
            const Vec3 d = polar(s, 0);
            const Vec3 n = normalizedOrZero(Vec3{d.x, 0.5f, d.z});
            return SourceVertex{Vec3{d.x * 0.5f * (1 - t), t - 0.5f, d.z * 0.5f * (1 - t)}, n, Vec2{s, 1 - t}};
        });
        disc(v, idx, -0.5f, 0.5f, false, 40);
    } else if (name == "builtin:torus") {
        surface(v, idx, 64, 24, [](float s, float t) {
            const Vec3 d = polar(s, 0);
            const float b = t >= 1 ? 0.0f : t * 2 * kPi;
            const Vec3 n{d.x * calc::cos(b), calc::sin(b), d.z * calc::cos(b)};
            return SourceVertex{d * 0.375f + n * 0.125f, n, Vec2{s * 3, t}};
        });
    } else if (name == "builtin:trunk") {
        // Stands on the origin, a little crooked, with a foot that widens into the ground.
        surface(v, idx, 14, 10, [](float s, float t) {
            const Vec3 d = polar(s, 0);
            const float foot = calc::exp(-t * 14) * 0.3f;
            const float r = 0.36f - 0.2f * t + foot * (1 + 0.35f * calc::cos(s * 2 * kPi * 5));
            const Vec3 bend{calc::sin(t * 4.2f) * 0.1f, 0, calc::sin(t * 3.1f + 0.5f) * 0.12f - 0.0575f};
            return SourceVertex{Vec3{d.x * r + bend.x, t, d.z * r + bend.z}, normalizedOrZero(Vec3{d.x, 0.1f + foot * 2, d.z}), Vec2{s * 2, t * 3}};
        });
    } else if (name == "builtin:rock") {
        surface(v, idx, 64, 32, [](float s, float t) {
            const Vec3 n = polar(s, (t - 0.5f) * kPi);
            float r = 0.42f;
            r += 0.09f * calc::sin(n.x * 3 + 1.3f) * calc::cos(n.y * 2.5f) * calc::sin(n.z * 3.5f + 0.4f);
            r += 0.018f * calc::sin(n.x * 8 + n.y * 6) * calc::cos(n.z * 7);
            return SourceVertex{n * r, n, Vec2{s * 2, 1 - t}};
        });
        // Displaced surface, so rebuild the normals from the triangles.
        for (SourceVertex& p : v) p.normal = Vec3{};
        for (std::size_t i = 0; i < idx.size(); i += 3) {
            const Vec3 n = cross(v[idx[i + 1]].position - v[idx[i]].position, v[idx[i + 2]].position - v[idx[i]].position);
            for (std::size_t k = 0; k < 3; ++k) v[idx[i + k]].normal += n;
        }
        for (int j = 0; j <= 32; ++j) {  // Weld the seam.
            const std::size_t a = static_cast<std::size_t>(j) * 65;
            const Vec3 n = v[a].normal + v[a + 64].normal;
            v[a].normal = v[a + 64].normal = n;
        }
        for (SourceVertex& p : v) {
            const Vec3 n = normalizedOrZero(p.normal);
            p.normal = lengthSquared(n) > 0 ? n : normalizedOrZero(p.position);
        }
    } else {
        return false;
    }
    return true;
}

bool generateTexture(const std::string& name, TextureAsset& tex) {
    const std::uint32_t n = name == "builtin:white" || name == "builtin:flat" ? 4 : 512;
    tex.width = tex.height = n;
    tex.mips = 1;
    tex.data.resize(static_cast<std::size_t>(n) * n * 4);
    const auto fill = [&](auto&& f) {
        for (std::uint32_t y = 0; y < n; ++y) {
            for (std::uint32_t x = 0; x < n; ++x) {
                const Vec3 c = f(static_cast<int>(x), static_cast<int>(y));
                std::uint8_t* p = &tex.data[(static_cast<std::size_t>(y) * n + x) * 4];
                p[0] = static_cast<std::uint8_t>(std::clamp(c.x, 0.0f, 1.0f) * 255.0f + 0.5f);
                p[1] = static_cast<std::uint8_t>(std::clamp(c.y, 0.0f, 1.0f) * 255.0f + 0.5f);
                p[2] = static_cast<std::uint8_t>(std::clamp(c.z, 0.0f, 1.0f) * 255.0f + 0.5f);
                p[3] = 255;
            }
        }
    };
    const auto grey = [](float g) { return Vec3{g, g, g}; };
    const auto height = [](int x, int y) {
        return fbm(static_cast<float>(x) / 512.0f, static_cast<float>(y) / 512.0f, 8);
    };
    if (name == "builtin:white") {
        fill([&](int, int) { return grey(1); });
    } else if (name == "builtin:flat") {
        fill([](int, int) { return Vec3{0.5f, 0.5f, 1.0f}; });
    } else if (name == "builtin:checker") {
        fill([&](int x, int y) { return grey(((x / 64) + (y / 64)) % 2 == 0 ? 0.92f : 0.55f); });
    } else if (name == "builtin:grid") {
        fill([&](int x, int y) {
            const int mx = std::min(x % 128, 127 - x % 128);
            const int my = std::min(y % 128, 127 - y % 128);
            const int ex = std::min(x, 511 - x);
            const int ey = std::min(y, 511 - y);
            if (ex < 4 || ey < 4) return grey(1.0f);
            if (mx < 1 || my < 1) return grey(0.86f);
            return grey(((x / 128) + (y / 128)) % 2 == 0 ? 0.68f : 0.72f);
        });
    } else if (name == "builtin:noise") {
        fill([&](int x, int y) { return grey(0.55f + 0.5f * height(x, y)); });
    } else if (name == "builtin:bumps") {
        fill([&](int x, int y) {
            const float dx = (height(x + 1, y) - height(x - 1, y)) * 12.0f;
            const float dy = (height(x, y + 1) - height(x, y - 1)) * 12.0f;
            const Vec3 m = normalizedOrZero(Vec3{-dx, dy, 1.0f});
            return Vec3{m.x * 0.5f + 0.5f, m.y * 0.5f + 0.5f, m.z * 0.5f + 0.5f};
        });
    } else if (name == "builtin:bricks" || name == "builtin:bricks_normal") {
        const auto brick = [&](int x, int y) {
            const int row = y / 64;
            const int bx = (x + (row % 2) * 64) % 512;
            const int lx = bx % 128;
            const int ly = y % 64;
            const float edge = static_cast<float>(std::min({lx, 127 - lx, ly, 63 - ly}));
            return std::pair<float, float>{std::clamp((edge - 2.0f) / 4.0f, 0.0f, 1.0f), hash(bx / 128, row)};
        };
        if (name == "builtin:bricks") {
            fill([&](int x, int y) {
                const auto [m, id] = brick(x, y);
                return grey(mathLerp(0.42f, 0.68f + 0.27f * id, m) * (0.8f + 0.4f * height(x, y)));
            });
        } else {
            fill([&](int x, int y) {
                const auto h = [&](int px, int py) {
                    return brick((px + 512) % 512, (py + 512) % 512).first + 0.6f * height(px, py);
                };
                const Vec3 m = normalizedOrZero(Vec3{h(x - 1, y) - h(x + 1, y), h(x, y + 1) - h(x, y - 1), 0.5f});
                return Vec3{m.x * 0.5f + 0.5f, m.y * 0.5f + 0.5f, m.z * 0.5f + 0.5f};
            });
        }
    } else if (name == "builtin:splat" || name == "builtin:hole" || name == "builtin:scorch") {
        // Shapes for decals: the picture is in the alpha channel.
        for (std::uint32_t y = 0; y < n; ++y) {
            for (std::uint32_t x = 0; x < n; ++x) {
                const float dx = (static_cast<float>(x) + 0.5f) / 256.0f - 1.0f;
                const float dy = (static_cast<float>(y) + 0.5f) / 256.0f - 1.0f;
                const float r = std::sqrt(dx * dx + dy * dy);
                const float angle = calc::atan2(dy, dx) / 6.2831853f + 0.5f;
                const float grain = height(static_cast<int>(x), static_cast<int>(y));
                const float rim = std::clamp((1.0f - r) * 8.0f, 0.0f, 1.0f);
                float light = 1;
                float alpha = 0;
                if (name == "builtin:splat") {
                    // Drops thrown out from the middle.
                    const float arms = fbm(angle, 0.37f, 9);
                    alpha = std::clamp((0.3f + 0.75f * arms * arms + 0.35f * (grain - 0.5f) - r) * 14.0f, 0.0f, 1.0f);
                    const float ring = std::clamp((fbm(static_cast<float>(x) / 512.0f, static_cast<float>(y) / 512.0f, 24) - 0.62f - 0.22f * r) * 20.0f, 0.0f, 1.0f);
                    alpha = std::max(alpha, ring);
                    light = 0.85f + 0.3f * grain;
                } else if (name == "builtin:hole") {
                    const float edge = 0.17f + 0.08f * (fbm(angle, 0.71f, 14) - 0.5f);
                    const float ray = calc::pow(1.0f - std::fabs(2.0f * fbm(angle, 0.13f, 11) - 1.0f), 14.0f) * std::clamp(1.0f - r * 1.15f, 0.0f, 1.0f);
                    const float chip = std::clamp((0.42f + 0.25f * (grain - 0.5f) - r) * 9.0f, 0.0f, 1.0f);
                    const float core = std::clamp((edge - r) * 30.0f, 0.0f, 1.0f);
                    light = mathLerp(0.62f + 0.3f * grain, 0.03f, std::max(core, ray * 0.9f));
                    alpha = std::max({core, chip * 0.8f, ray});
                } else {
                    alpha = calc::pow(std::clamp(1.0f - r * (0.85f + 0.5f * grain), 0.0f, 1.0f), 0.8f);
                    light = 0.05f + 0.1f * grain;
                }
                std::uint8_t* p = &tex.data[(static_cast<std::size_t>(y) * n + x) * 4];
                p[0] = p[1] = p[2] = static_cast<std::uint8_t>(std::clamp(light, 0.0f, 1.0f) * 255.0f + 0.5f);
                p[3] = static_cast<std::uint8_t>(alpha * rim * 255.0f + 0.5f);
            }
        }
    } else {
        return false;
    }
    return true;
}

}  // namespace orange
