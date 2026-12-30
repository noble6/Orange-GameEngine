#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/core/Math.h"

namespace orange {

struct AudioClip {
    std::vector<float> samples;  // Mono, 48 kHz.
};

// Software mixer over one SDL output device. Clips are .wav files or .sfx synth recipes.
class AudioEngine {
public:
    ~AudioEngine() { shutdown(); }
    bool initialize();
    void shutdown();
    void setRoot(const std::filesystem::path& root);

    // Returns a voice id, or 0 if the clip is missing. Range <= 0 means not spatial.
    std::uint32_t play(const std::string& clip, float volume, float pitch, bool loop, const Vec3& position, float range);
    void setVoicePosition(std::uint32_t voice, const Vec3& position);
    void stop(std::uint32_t voice);
    void stopAll();
    void setListener(const Vec3& position, const Vec3& right);
    void setPaused(bool paused);
    int activeVoices();

    float masterVolume = 0.8f;
    bool onlyLoops = false;  // While time is skipped: what is short would be heard all at once.

    static bool synthesize(const std::string& recipeJson, AudioClip& clip);

    // Mixes interleaved stereo. Public so tests can render without a device.
    void mix(float* out, int frames);

private:
    struct Voice {
        std::uint32_t id = 0;
        std::shared_ptr<const AudioClip> clip;
        double cursor = 0.0;
        float volume = 1.0f;
        float pitch = 1.0f;
        float range = 0.0f;
        bool loop = false;
        Vec3 position{};
        float left = -1.0f;
        float right = -1.0f;
    };
    std::shared_ptr<const AudioClip> load(const std::string& name);
    void lock();
    void unlock();

    std::uint32_t device_ = 0;
    std::filesystem::path root_ = ".";
    std::unordered_map<std::string, std::shared_ptr<const AudioClip>> clips_;
    std::vector<Voice> voices_;
    std::uint32_t nextId_ = 1;
    Vec3 listener_{};
    Vec3 listenerRight_{1, 0, 0};
    bool paused_ = false;
};

}  // namespace orange
