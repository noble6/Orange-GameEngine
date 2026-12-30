#pragma once
// Echo of a room: a few first reflections from where the walls really are, and a tail of eight delay lines.

#include <array>
#include <vector>

namespace orange {

struct RoomSound {
    struct Reflection {
        float seconds = 0;
        float left = 0;
        float right = 0;
    };
    static constexpr int kReflections = 8;
    float level = 0;    // How loud the tail is. 0: outdoors.
    float decay = 0.3f;  // Seconds until it is 60 dB down.
    float damping = 0.4f;  // How much faster high tones go, 0 to 1.
    std::array<Reflection, kReflections> reflections{};
};

class Reverb {
public:
    Reverb();
    void set(const RoomSound& room);
    // Adds to stereo out. in is mono.
    void process(const float* in, float* out, int frames);
    void clear();
    bool silent() const { return quiet_ > 48000 * 8; }

private:
    static constexpr int kLines = 8;
    static constexpr int kEarly = 1 << 15;  // 0.68 seconds, a wall 110 m away.
    struct Line {
        std::vector<float> data;
        std::size_t at = 0;
        float low = 0;
    };
    std::array<Line, kLines> lines_;
    std::vector<float> early_;
    std::size_t earlyAt_ = 0;
    RoomSound now_;
    RoomSound next_;
    float blend_ = 1;  // From the reflections of now_ to those of next_.
    float level_ = 0;
    float decay_ = 0.3f;
    int quiet_ = 1 << 30;
};

}  // namespace orange
