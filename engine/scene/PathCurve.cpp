#include "engine/scene/PathCurve.h"

#include <algorithm>
#include <cmath>

namespace orange {

void PathCurve::build(std::vector<Vec3> points, bool closed) {
    // Two points in one place have no direction.
    points.erase(std::unique(points.begin(), points.end(), [](const Vec3& a, const Vec3& b) { return lengthSquared(a - b) < 1e-6f; }), points.end());
    if (closed && points.size() > 1 && lengthSquared(points.front() - points.back()) < 1e-6f) points.pop_back();
    points_ = std::move(points);
    closed_ = closed && points_.size() > 2;
    places_.clear();
    along_.clear();
    const int count = static_cast<int>(points_.size());
    if (count < 2) return;
    const auto point = [&](int i) {
        if (closed_) return points_[static_cast<std::size_t>((i % count + count) % count)];
        // Beyond the ends the line goes straight on.
        if (i < 0) return points_[0] * 2.0f - points_[1];
        if (i >= count) return points_[static_cast<std::size_t>(count - 1)] * 2.0f - points_[static_cast<std::size_t>(count - 2)];
        return points_[static_cast<std::size_t>(i)];
    };
    const auto add = [&](const Vec3& p) {
        along_.push_back(places_.empty() ? 0.0f : along_.back() + ::length(p - places_.back()));
        places_.push_back(p);
    };
    add(points_[0]);
    for (int i = 0; i < (closed_ ? count : count - 1); ++i) {
        // Catmull-Rom with knots by the root of the distance: no loops and no overshoot, however unequal the gaps are.
        const Vec3 p[4] = {point(i - 1), point(i), point(i + 1), point(i + 2)};
        float t[4] = {0, 0, 0, 0};
        for (int k = 1; k < 4; ++k) t[k] = t[k - 1] + std::max(std::sqrt(::length(p[k] - p[k - 1])), 1e-3f);
        const int steps = std::clamp(static_cast<int>(std::ceil(::length(p[2] - p[1]) * 4)), 8, 512);
        for (int s = 1; s <= steps; ++s) {
            if (s == steps) {
                add(p[2]);
                break;
            }
            const float u = t[1] + (t[2] - t[1]) * static_cast<float>(s) / static_cast<float>(steps);
            const auto mix = [&](const Vec3& a, const Vec3& b, float from, float to) { return a * ((to - u) / (to - from)) + b * ((u - from) / (to - from)); };
            const Vec3 a = mix(p[0], p[1], t[0], t[1]);
            const Vec3 b = mix(p[1], p[2], t[1], t[2]);
            const Vec3 c = mix(p[2], p[3], t[2], t[3]);
            add(mix(mix(a, b, t[0], t[2]), mix(b, c, t[1], t[3]), t[1], t[2]));
        }
    }
}

float PathCurve::wrap(float distance) const {
    if (!std::isfinite(distance)) return 0;
    const float all = length();
    if (!closed_) return std::clamp(distance, 0.0f, all);
    const float rest = std::fmod(distance, all);
    return rest < 0 ? rest + all : rest;
}

std::size_t PathCurve::segment(float distance) const {
    const auto next = std::upper_bound(along_.begin(), along_.end(), distance);
    return std::clamp<std::size_t>(static_cast<std::size_t>(next - along_.begin()), 1, along_.size() - 1) - 1;
}

Vec3 PathCurve::at(float distance) const {
    if (empty()) return points_.empty() ? Vec3{} : points_[0];
    const float d = wrap(distance);
    const std::size_t i = segment(d);
    const float gap = along_[i + 1] - along_[i];
    const float t = gap > 0 ? (d - along_[i]) / gap : 0;
    return places_[i] + (places_[i + 1] - places_[i]) * t;
}

Vec3 PathCurve::direction(float distance) const {
    if (empty()) return Vec3{0, 0, -1};
    // Over a short piece, so that it turns smoothly.
    const float d = wrap(distance);
    const float reach = std::min(0.25f, length() * 0.25f);
    const Vec3 way = at(closed_ ? d + reach : std::min(d + reach, length())) - at(closed_ ? d - reach : std::max(d - reach, 0.0f));
    return lengthSquared(way) > 1e-12f ? normalizedOrZero(way) : normalizedOrZero(places_[segment(d) + 1] - places_[segment(d)]);
}

float PathCurve::nearest(const Vec3& point) const {
    float best = 0;
    float closest = INFINITY;
    for (std::size_t i = 0; i + 1 < places_.size(); ++i) {
        const Vec3 way = places_[i + 1] - places_[i];
        const float whole = lengthSquared(way);
        const float t = whole > 0 ? std::clamp(dot(point - places_[i], way) / whole, 0.0f, 1.0f) : 0.0f;
        const float d = lengthSquared(places_[i] + way * t - point);
        if (d >= closest) continue;
        closest = d;
        best = along_[i] + (along_[i + 1] - along_[i]) * t;
    }
    return best;
}

}  // namespace orange
