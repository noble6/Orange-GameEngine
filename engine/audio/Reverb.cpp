#include "engine/audio/Reverb.h"

#include <algorithm>
#include <cmath>

namespace orange {
namespace {
// Prime lengths, so that the echoes of the lines never fall together.
constexpr int kLength[] = {1129, 1361, 1597, 1873, 2207, 2593, 3011, 3511};
constexpr float kRate = 48000;
}  // namespace

Reverb::Reverb() : early_(kEarly, 0.0f) {
    for (std::size_t i = 0; i < lines_.size(); ++i) lines_[i].data.assign(static_cast<std::size_t>(kLength[i]), 0.0f);
}

void Reverb::clear() {
    for (Line& l : lines_) {
        std::fill(l.data.begin(), l.data.end(), 0.0f);
        l.low = 0;
    }
    std::fill(early_.begin(), early_.end(), 0.0f);
    quiet_ = 1 << 30;
}

void Reverb::set(const RoomSound& room) {
    if (blend_ < 1) {  // Let a change that is under way finish first, or taps would jump.
        next_.level = room.level;
        next_.decay = room.decay;
        next_.damping = room.damping;
        return;
    }
    now_ = next_;
    next_ = room;
    blend_ = 0;
}

void Reverb::process(const float* in, float* out, int frames) {
    bool heard = false;
    for (int i = 0; i < frames && !heard; ++i) heard = in[i] != 0;
    quiet_ = heard ? 0 : std::min(quiet_ + frames, 1 << 30);
    if (silent()) {
        blend_ = 1;
        level_ = next_.level;
        decay_ = next_.decay;
        return;
    }
    const float follow = 1 - std::exp(-static_cast<float>(frames) / kRate * 4);
    const float before = level_;
    level_ += (next_.level - level_) * follow;
    decay_ += (next_.decay - decay_) * follow;
    float feedback[kLines];
    for (int i = 0; i < kLines; ++i) feedback[i] = std::pow(10.0f, -3.0f * static_cast<float>(kLength[i]) / (std::max(decay_, 0.05f) * kRate));
    const float damping = std::clamp(next_.damping, 0.0f, 0.95f);
    std::size_t from[RoomSound::kReflections];
    std::size_t to[RoomSound::kReflections];
    for (std::size_t i = 0; i < RoomSound::kReflections; ++i) {
        const auto delay = [](float s) { return static_cast<std::size_t>(std::clamp(s * kRate, 1.0f, static_cast<float>(kEarly - 1))); };
        from[i] = delay(now_.reflections[i].seconds);
        to[i] = delay(next_.reflections[i].seconds);
    }
    const float blendStep = 1 / (0.15f * kRate);
    for (int n = 0; n < frames; ++n) {
        early_[earlyAt_] = in[n];
        blend_ = std::min(1.0f, blend_ + blendStep);
        float left = 0;
        float right = 0;
        for (std::size_t i = 0; i < RoomSound::kReflections; ++i) {
            if (blend_ < 1) {
                const float a = early_[(earlyAt_ - from[i]) & (kEarly - 1)] * (1 - blend_);
                left += a * now_.reflections[i].left;
                right += a * now_.reflections[i].right;
            }
            const float b = early_[(earlyAt_ - to[i]) & (kEarly - 1)] * blend_;
            left += b * next_.reflections[i].left;
            right += b * next_.reflections[i].right;
        }
        earlyAt_ = (earlyAt_ + 1) & (kEarly - 1);

        float value[kLines];
        float sum = 0;
        for (std::size_t i = 0; i < kLines; ++i) {
            Line& l = lines_[i];
            l.low += (l.data[l.at] - l.low) * (1 - damping);
            value[i] = l.low * feedback[i];
            sum += value[i];
        }
        sum *= 2.0f / kLines;  // Every line feeds all others, and no energy is made or lost by that.
        const float level = before + (level_ - before) * static_cast<float>(n) / static_cast<float>(frames);
        for (std::size_t i = 0; i < kLines; ++i) {
            Line& l = lines_[i];
            l.data[l.at] = in[n] + value[i] - sum + 1e-20f;
            l.at = l.at + 1 == l.data.size() ? 0 : l.at + 1;
            (i % 2 == 0 ? left : right) += value[i] * (i % 4 < 2 ? 0.5f : -0.5f) * level;
        }
        out[n * 2] += left;
        out[n * 2 + 1] += right;
    }
}

}  // namespace orange
