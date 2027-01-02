#pragma once

#include <algorithm>
#include <cmath>

#include "engine/core/Calc.h"

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

struct Vec4 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 0.0f;
};

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

inline Vec3 operator+(const Vec3& a, const Vec3& b) noexcept {
    return Vec3{a.x + b.x, a.y + b.y, a.z + b.z};
}

inline Vec3 operator-(const Vec3& a, const Vec3& b) noexcept {
    return Vec3{a.x - b.x, a.y - b.y, a.z - b.z};
}

inline Vec3 operator*(const Vec3& v, float scalar) noexcept {
    return Vec3{v.x * scalar, v.y * scalar, v.z * scalar};
}

inline float dot(const Vec3& a, const Vec3& b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline float lengthSquared(const Vec3& v) noexcept {
    return dot(v, v);
}

inline float distanceSquared(const Vec3& a, const Vec3& b) noexcept {
    return lengthSquared(a - b);
}

inline Vec3 normalizedOrZero(const Vec3& v) noexcept {
    const float lenSq = lengthSquared(v);
    if (lenSq <= 1e-10f) {
        return Vec3{};
    }

    const float invLen = 1.0f / std::sqrt(lenSq);
    return v * invLen;
}

inline Vec3 cross(const Vec3& a, const Vec3& b) noexcept {
    return Vec3{
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

inline float mathLerp(float a, float b, float t) noexcept {
    return a + (b - a) * t;
}

inline Vec3 mathLerp(const Vec3& a, const Vec3& b, float t) noexcept {
    return Vec3{
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t
    };
}

struct Mat4 {
    float m[4][4] = {
        {1.0f, 0.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 0.0f, 1.0f}
    };
};

inline Mat4 lookAt(const Vec3& eye, const Vec3& center, const Vec3& up) noexcept {
    Vec3 f = normalizedOrZero(center - eye);
    Vec3 s = normalizedOrZero(cross(f, up));
    Vec3 u = cross(s, f);

    Mat4 Result;
    Result.m[0][0] = s.x;
    Result.m[1][0] = s.y;
    Result.m[2][0] = s.z;
    Result.m[0][1] = u.x;
    Result.m[1][1] = u.y;
    Result.m[2][1] = u.z;
    Result.m[0][2] = -f.x;
    Result.m[1][2] = -f.y;
    Result.m[2][2] = -f.z;
    Result.m[3][0] = -dot(s, eye);
    Result.m[3][1] = -dot(u, eye);
    Result.m[3][2] = dot(f, eye);
    return Result;
}

inline Mat4 perspective(float fovY, float aspect, float zNear, float zFar) noexcept {
    const float tanHalfFovy = orange::calc::tan(fovY * 0.5f);
    Mat4 Result;
    Result.m[0][0] = 0.0f;
    Result.m[1][1] = 0.0f;
    Result.m[2][2] = 0.0f;
    Result.m[3][3] = 0.0f;

    Result.m[0][0] = 1.0f / (aspect * tanHalfFovy);
    Result.m[1][1] = 1.0f / (tanHalfFovy);
    Result.m[2][2] = zFar / (zNear - zFar);
    Result.m[2][3] = -1.0f;
    Result.m[3][2] = -(zFar * zNear) / (zFar - zNear);

    // Result.m[1][1] *= -1.0f; // Vulkan Y-flip (Commented out for SDL2 software output)
    return Result;
}

// Projection with reversed depth (near = 1, infinity = 0). Keeps float depth precision usable at range.
inline Mat4 perspectiveReverseZ(float fovY, float aspect, float zNear) noexcept {
    const float f = 1.0f / orange::calc::tan(fovY * 0.5f);
    Mat4 r;
    r.m[0][0] = f / aspect;
    r.m[1][1] = f;
    r.m[2][2] = 0.0f;
    r.m[2][3] = -1.0f;
    r.m[3][2] = zNear;
    r.m[3][3] = 0.0f;
    return r;
}

// Maps depth 0..1 between zNear and zFar (right handed, looking down -Z).
inline Mat4 orthographic(float left, float right, float bottom, float top, float zNear, float zFar) noexcept {
    Mat4 r;
    r.m[0][0] = 2.0f / (right - left);
    r.m[1][1] = 2.0f / (top - bottom);
    r.m[2][2] = -1.0f / (zFar - zNear);
    r.m[3][0] = -(right + left) / (right - left);
    r.m[3][1] = -(top + bottom) / (top - bottom);
    r.m[3][2] = -zNear / (zFar - zNear);
    return r;
}

inline Mat4 operator*(const Mat4& a, const Mat4& b) noexcept {
    Mat4 r;
    for (int c = 0; c < 4; ++c) {
        for (int i = 0; i < 4; ++i) {
            r.m[c][i] = a.m[0][i] * b.m[c][0] + a.m[1][i] * b.m[c][1] + a.m[2][i] * b.m[c][2] + a.m[3][i] * b.m[c][3];
        }
    }
    return r;
}

inline Vec4 operator*(const Mat4& a, const Vec4& v) noexcept {
    return Vec4{a.m[0][0] * v.x + a.m[1][0] * v.y + a.m[2][0] * v.z + a.m[3][0] * v.w,
                a.m[0][1] * v.x + a.m[1][1] * v.y + a.m[2][1] * v.z + a.m[3][1] * v.w,
                a.m[0][2] * v.x + a.m[1][2] * v.y + a.m[2][2] * v.z + a.m[3][2] * v.w,
                a.m[0][3] * v.x + a.m[1][3] * v.y + a.m[2][3] * v.z + a.m[3][3] * v.w};
}

inline Vec3 transformPoint(const Mat4& m, const Vec3& p) noexcept {
    const Vec4 r = m * Vec4{p.x, p.y, p.z, 1.0f};
    return Vec3{r.x, r.y, r.z};
}

inline Vec3 translationOf(const Mat4& m) noexcept { return Vec3{m.m[3][0], m.m[3][1], m.m[3][2]}; }

inline Vec3 transformDirection(const Mat4& m, const Vec3& d) noexcept {
    const Vec4 r = m * Vec4{d.x, d.y, d.z, 0.0f};
    return Vec3{r.x, r.y, r.z};
}

inline Mat4 inverse(const Mat4& mat) noexcept {
    const float* m = &mat.m[0][0];
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    const float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    Mat4 r;
    if (det == 0.0f) {
        return r;
    }
    for (int i = 0; i < 16; ++i) {
        (&r.m[0][0])[i] = inv[i] / det;
    }
    return r;
}

inline float length(const Vec3& v) noexcept {
    return std::sqrt(lengthSquared(v));
}

inline Vec3 operator-(const Vec3& v) noexcept {
    return Vec3{-v.x, -v.y, -v.z};
}

inline Vec3 operator*(const Vec3& a, const Vec3& b) noexcept {
    return Vec3{a.x * b.x, a.y * b.y, a.z * b.z};
}

inline Vec3& operator+=(Vec3& a, const Vec3& b) noexcept {
    a = a + b;
    return a;
}

inline Vec3& operator-=(Vec3& a, const Vec3& b) noexcept {
    a = a - b;
    return a;
}

inline Vec3 minVec(const Vec3& a, const Vec3& b) noexcept {
    return Vec3{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
}

inline Vec3 maxVec(const Vec3& a, const Vec3& b) noexcept {
    return Vec3{std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
}

constexpr float kPi = 3.14159265358979f;

inline float radians(float degrees) noexcept {
    return degrees * (kPi / 180.0f);
}

inline float degrees(float rad) noexcept {
    return rad * (180.0f / kPi);
}

struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;
};

inline Quat operator*(const Quat& a, const Quat& b) noexcept {
    return Quat{a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

inline Quat conjugate(const Quat& q) noexcept {
    return Quat{-q.x, -q.y, -q.z, q.w};
}

inline Quat normalized(const Quat& q) noexcept {
    const float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return l > 1e-12f ? Quat{q.x / l, q.y / l, q.z / l, q.w / l} : Quat{};
}

inline Vec3 rotate(const Quat& q, const Vec3& v) noexcept {
    const Vec3 u{q.x, q.y, q.z};
    const Vec3 t = cross(u, v) * 2.0f;
    return v + t * q.w + cross(u, t);
}

inline Quat axisAngle(const Vec3& axis, float angle) noexcept {
    const Vec3 a = normalizedOrZero(axis) * orange::calc::sin(angle * 0.5f);
    return Quat{a.x, a.y, a.z, orange::calc::cos(angle * 0.5f)};
}

// The shortest turn that brings one unit vector to another.
inline Quat fromTo(const Vec3& a, const Vec3& b) noexcept {
    const float d = dot(a, b);
    if (d < -0.9999f) return axisAngle(std::fabs(a.x) < 0.7f ? normalizedOrZero(cross(a, Vec3{1, 0, 0})) : normalizedOrZero(cross(a, Vec3{0, 0, 1})), 3.14159265f);
    const Vec3 c = cross(a, b);
    return normalized(Quat{c.x, c.y, c.z, 1 + d});
}

// Euler angles in degrees, applied as yaw (Y), then pitch (X), then roll (Z).
inline Quat fromEuler(const Vec3& deg) noexcept {
    return axisAngle(Vec3{0, 1, 0}, radians(deg.y)) * axisAngle(Vec3{1, 0, 0}, radians(deg.x)) *
           axisAngle(Vec3{0, 0, 1}, radians(deg.z));
}

inline Vec3 toEuler(const Quat& q) noexcept {
    const float sinPitch = std::clamp(2.0f * (q.w * q.x - q.y * q.z), -1.0f, 1.0f);
    if (std::fabs(sinPitch) > 0.99999f) {
        return Vec3{degrees(orange::calc::asin(sinPitch)), degrees(2.0f * orange::calc::atan2(q.y, q.w)), 0.0f};
    }
    return Vec3{degrees(orange::calc::asin(sinPitch)),
                degrees(orange::calc::atan2(2.0f * (q.x * q.z + q.w * q.y), 1.0f - 2.0f * (q.x * q.x + q.y * q.y))),
                degrees(orange::calc::atan2(2.0f * (q.x * q.y + q.w * q.z), 1.0f - 2.0f * (q.x * q.x + q.z * q.z)))};
}

inline Mat4 composeTransform(const Vec3& t, const Quat& q, const Vec3& s) noexcept {
    const Vec3 x = rotate(q, Vec3{1, 0, 0}) * s.x;
    const Vec3 y = rotate(q, Vec3{0, 1, 0}) * s.y;
    const Vec3 z = rotate(q, Vec3{0, 0, 1}) * s.z;
    Mat4 r;
    r.m[0][0] = x.x; r.m[0][1] = x.y; r.m[0][2] = x.z;
    r.m[1][0] = y.x; r.m[1][1] = y.y; r.m[1][2] = y.z;
    r.m[2][0] = z.x; r.m[2][1] = z.y; r.m[2][2] = z.z;
    r.m[3][0] = t.x; r.m[3][1] = t.y; r.m[3][2] = t.z;
    return r;
}

inline void decomposeTransform(const Mat4& m, Vec3& t, Quat& q, Vec3& s) noexcept {
    t = Vec3{m.m[3][0], m.m[3][1], m.m[3][2]};
    Vec3 x{m.m[0][0], m.m[0][1], m.m[0][2]};
    Vec3 y{m.m[1][0], m.m[1][1], m.m[1][2]};
    Vec3 z{m.m[2][0], m.m[2][1], m.m[2][2]};
    s = Vec3{length(x), length(y), length(z)};
    if (dot(cross(x, y), z) < 0.0f) {
        s.x = -s.x;
    }
    x = x * (s.x != 0.0f ? 1.0f / s.x : 0.0f);
    y = y * (s.y != 0.0f ? 1.0f / s.y : 0.0f);
    z = z * (s.z != 0.0f ? 1.0f / s.z : 0.0f);
    const float trace = x.x + y.y + z.z;
    if (trace > 0.0f) {
        const float k = 0.5f / std::sqrt(trace + 1.0f);
        q = Quat{(y.z - z.y) * k, (z.x - x.z) * k, (x.y - y.x) * k, 0.25f / k};
    } else if (x.x > y.y && x.x > z.z) {
        const float k = 2.0f * std::sqrt(1.0f + x.x - y.y - z.z);
        q = Quat{0.25f * k, (y.x + x.y) / k, (z.x + x.z) / k, (y.z - z.y) / k};
    } else if (y.y > z.z) {
        const float k = 2.0f * std::sqrt(1.0f + y.y - x.x - z.z);
        q = Quat{(y.x + x.y) / k, 0.25f * k, (z.y + y.z) / k, (z.x - x.z) / k};
    } else {
        const float k = 2.0f * std::sqrt(1.0f + z.z - x.x - y.y);
        q = Quat{(z.x + x.z) / k, (z.y + y.z) / k, 0.25f * k, (x.y - y.x) / k};
    }
    q = normalized(q);
}
