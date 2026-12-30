#pragma once
// Listens to the level: a few rays per tick from the ear tell how large the room is, how open, and where the
// walls are that throw something back. Nobody has to place zones or choose presets.

#include <array>
#include <vector>

#include "engine/audio/AudioEngine.h"

namespace orange {

class PhysicsWorld;

class Acoustics {
public:
    static constexpr int kRays = 64;
    static constexpr int kPerTick = 8;
    static constexpr float kFar = 100;

    void update(const PhysicsWorld& physics, AudioEngine& audio, const Vec3& ear, const Vec3& right);
    void clear();
    // From all rays at once, for tests and for a listener that has jumped.
    void survey(const PhysicsWorld& physics, const Vec3& ear);
    RoomSound sound(const Vec3& right) const;

    float open = 1;    // Share of directions with nothing in them.
    float size = 0;    // How far away walls are, on average.
    float seconds = 0;  // Of echo.

private:
    void look(const PhysicsWorld& physics, const Vec3& ear, int ray);
    void judge();
    std::array<float, kRays> distance_{};  // kFar: nothing.
    int next_ = 0;
    bool fresh_ = true;
    Vec3 last_{};
    std::size_t voice_ = 0;
    std::vector<AudioEngine::Spatial> voices_;
};

}  // namespace orange
