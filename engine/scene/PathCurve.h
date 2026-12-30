#pragma once
// A smooth line through points, measured by its length.

#include <vector>

#include "engine/core/Math.h"

namespace orange {

class PathCurve {
public:
    void build(std::vector<Vec3> points, bool closed);
    bool empty() const { return places_.size() < 2; }
    bool closed() const { return closed_; }
    float length() const { return along_.empty() ? 0.0f : along_.back(); }
    // Meters from the start. Before the start and behind the end it stays there, on a closed line it goes around.
    Vec3 at(float distance) const;
    Vec3 direction(float distance) const;  // Of length 1.
    // The distance of the place that is nearest to a point.
    float nearest(const Vec3& point) const;
    const std::vector<Vec3>& points() const { return points_; }

private:
    float wrap(float distance) const;
    std::size_t segment(float distance) const;
    bool closed_ = false;
    std::vector<Vec3> points_;
    std::vector<Vec3> places_;  // Close to each other, with straight lines between them.
    std::vector<float> along_;  // How far each of them is from the start.
};

}  // namespace orange
