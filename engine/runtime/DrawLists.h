#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "engine/core/Math.h"
#include "engine/core/Calc.h"

namespace orange {

struct LineVertex {
    Vec3 position;
    std::uint32_t color;
};

inline std::uint32_t packColor(const Vec4& c) {
    const auto b = [](float v) { return static_cast<std::uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return b(c.x) | (b(c.y) << 8) | (b(c.z) << 16) | (b(c.w) << 24);
}

struct LineList {
    std::vector<LineVertex> vertices;

    void line(const Vec3& a, const Vec3& b, std::uint32_t color) {
        vertices.push_back({a, color});
        vertices.push_back({b, color});
    }

    void box(const Mat4& m, const Vec3& lo, const Vec3& hi, std::uint32_t color) {
        Vec3 p[8];
        for (int i = 0; i < 8; ++i) {
            p[i] = transformPoint(m, Vec3{(i & 1) != 0 ? hi.x : lo.x, (i & 2) != 0 ? hi.y : lo.y, (i & 4) != 0 ? hi.z : lo.z});
        }
        for (int i = 0; i < 8; ++i) {
            for (const int bit : {1, 2, 4}) {
                if ((i & bit) == 0) line(p[i], p[i | bit], color);
            }
        }
    }

    void circle(const Vec3& center, const Vec3& u, const Vec3& v, float radius, std::uint32_t color, float from = 0.0f,
                float to = 2.0f * kPi) {
        constexpr int kSegments = 32;
        Vec3 last{};
        for (int i = 0; i <= kSegments; ++i) {
            const float a = from + (to - from) * static_cast<float>(i) / kSegments;
            const Vec3 p = center + u * (calc::cos(a) * radius) + v * (calc::sin(a) * radius);
            if (i > 0) line(last, p, color);
            last = p;
        }
    }
};

// Immediate mode HUD items in a virtual space that is always 720 units high.
struct UiItem {
    enum Type { Text, Rect, Image } type = Rect;
    Vec2 position{};
    Vec2 size{};
    std::uint32_t color = 0xFFFFFFFFu;
    float fontSize = 20.0f;
    float rounding = 0.0f;
    int align = 0;  // 0 left, 1 center, 2 right
    std::string text;  // For an image its file.
};

}  // namespace orange
