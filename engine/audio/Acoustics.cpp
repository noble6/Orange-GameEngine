#include "engine/audio/Acoustics.h"

#include <algorithm>
#include <cmath>

#include "engine/core/CpuProfiler.h"
#include "engine/physics/PhysicsWorld.h"

namespace orange {
namespace {

constexpr float kAbsorbed = 0.22f;  // By plaster, wood, carpet and people, taken together.

// Evenly over the sphere, in an order in which any few that follow each other look in very different directions.
Vec3 directionOf(int i) {
    const int n = (i * 27) % Acoustics::kRays;
    const float y = 1 - (static_cast<float>(n) + 0.5f) * 2 / Acoustics::kRays;
    const float r = std::sqrt(1 - y * y);
    const float a = static_cast<float>(n) * 2.39996323f;
    return Vec3{r * std::cos(a), y, r * std::sin(a)};
}

}  // namespace

void Acoustics::clear() { *this = Acoustics{}; }

void Acoustics::look(const PhysicsWorld& physics, const Vec3& ear, int ray) {
    distance_[static_cast<std::size_t>(ray)] = physics.wallDistance(ear, directionOf(ray), kFar);
}

void Acoustics::judge() {
    int walls = 0;
    float sum = 0;
    float volume = 0;
    float surface = 0;
    for (const float d : distance_) {
        if (d >= kFar) continue;
        ++walls;
        sum += d;
        volume += d * d * d / 3;
        surface += d * d * 1.5f;  // Walls are met at an angle, and are that much larger than the piece of a sphere.
    }
    open = 1 - static_cast<float>(walls) / kRays;
    size = walls > 0 ? sum / static_cast<float>(walls) : kFar;
    // Sabine: 0.161 seconds times volume over absorption. What leaves through an opening never comes back.
    const float lost = surface > 0 ? surface * kAbsorbed + surface / static_cast<float>(std::max(walls, 1)) * static_cast<float>(kRays - walls) : 1.0f;
    seconds = std::clamp(0.161f * volume / lost, 0.1f, 7.0f);
}

void Acoustics::survey(const PhysicsWorld& physics, const Vec3& ear) {
    for (int i = 0; i < kRays; ++i) look(physics, ear, i);
    judge();
}

RoomSound Acoustics::sound(const Vec3& right) const {
    RoomSound s;
    const float closed = 1 - open;
    s.level = 0.32f * closed * closed * closed;  // The ground alone, half of all directions, hardly has an echo.
    s.decay = seconds;
    s.damping = std::clamp(0.2f + size * 0.01f, 0.2f, 0.6f);  // Air swallows high tones on long ways.
    // One reflection from the nearest wall in each eighth of the directions.
    struct Near {
        float distance = kFar;
        Vec3 direction{};
    };
    std::array<Near, RoomSound::kReflections> nearest{};
    for (int i = 0; i < kRays; ++i) {
        const Vec3 d = directionOf(i);
        Near& n = nearest[static_cast<std::size_t>((d.x > 0 ? 1 : 0) + (d.y > 0 ? 2 : 0) + (d.z > 0 ? 4 : 0))];
        const float distance = distance_[static_cast<std::size_t>(i)];
        if (distance < n.distance) n = {distance, d};
    }
    for (std::size_t i = 0; i < nearest.size(); ++i) {
        const Near& n = nearest[i];
        RoomSound::Reflection& r = s.reflections[i];
        r.seconds = 2 * n.distance / 343 + 0.0007f * static_cast<float>(i);
        // The ground is always there. As an echo it only makes things sound hollow.
        if (n.distance >= kFar || n.direction.y < -0.5f) continue;
        const float gain = 0.5f * (1 - kAbsorbed) / (1 + 0.35f * n.distance);
        const float pan = dot(n.direction, right) * 0.7f;
        r.left = gain * std::sqrt(0.5f * (1 - pan));
        r.right = gain * std::sqrt(0.5f * (1 + pan));
    }
    return s;
}

void Acoustics::update(const PhysicsWorld& physics, AudioEngine& audio, const Vec3& ear, const Vec3& right) {
    ORANGE_PROFILE("acoustics");
    audio.setListener(ear, right);
    if (fresh_ || lengthSquared(ear - last_) > 9) {
        survey(physics, ear);
        audio.setRoom(sound(right));
        fresh_ = false;
        next_ = 0;
    } else {
        for (int i = 0; i < kPerTick; ++i) look(physics, ear, next_ + i);
        next_ = (next_ + kPerTick) % kRays;
        if (next_ == 0) {
            judge();
            audio.setRoom(sound(right));
        }
    }
    last_ = ear;

    // What stands between the ear and the sounds, for a few of them per tick.
    audio.spatialVoices(voices_);
    for (std::size_t n = 0; n < std::min<std::size_t>(voices_.size(), 6); ++n) {
        const AudioEngine::Spatial& v = voices_[voice_++ % voices_.size()];
        const Vec3 to = v.position - ear;
        const float distance = length(to);
        int blocked = 0;
        if (distance > 0.8f) {
            // Past an edge some of the sound still gets through, so look from a little to both sides as well.
            const Vec3 side = normalizedOrZero(cross(to, Vec3{0, 1, 0})) * std::min(0.6f, distance * 0.25f);
            for (const Vec3& from : {ear, ear + side, ear - side}) blocked += !physics.openBetween(from, v.position);
        }
        audio.setBlocked(v.id, static_cast<float>(blocked) / 3);
    }
}

}  // namespace orange
