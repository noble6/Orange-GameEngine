#pragma once
// The surface of water. Drawing, floating and scripts all follow the waves computed here.

#include <array>

#include "engine/scene/Scene.h"

namespace orange {

constexpr int kWaves = 8;

// The surface at (x, z) moves by amplitude * sin(x * x + z * z - phase), and sideways towards the crests.
struct Wave {
    float x = 0, z = 0;  // Direction times radians per meter.
    float amplitude = 0;
    float phase = 0;
};
std::array<Wave, kWaves> wavesOf(const Water& water, double time);

// Whether the area of the water covers this place.
bool coversWater(const Water& water, const Mat4& world, float x, float z);

// Height of the highest surface over a place. False without water there.
bool waterAt(Scene& scene, double time, float x, float z, float& height, Vec3* normal = nullptr);

// The same without waves.
bool waterLevel(Scene& scene, float x, float z, float& height);

// Changes whenever the water in a scene moves or gets another size.
std::uint64_t waterShape(Scene& scene);

}  // namespace orange
