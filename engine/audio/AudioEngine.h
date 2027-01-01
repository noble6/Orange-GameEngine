#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <nlohmann/json_fwd.hpp>
#include <vector>

#include "engine/audio/Reverb.h"
#include "engine/core/Math.h"

struct stb_vorbis;

namespace orange {

class Reruns;

struct AudioClip {
    enum State { Loading, Ready, Failed };
    std::vector<float> samples;       // Channels one after the other within a frame.
    std::vector<std::uint8_t> vorbis;  // Long ones instead stay compressed and are decoded while they play.
    int channels = 1;
    int rate = 48000;
    std::uint64_t frames = 0;
    std::atomic<int> state{Loading};
    float seconds() const { return static_cast<float>(frames) / static_cast<float>(rate); }
};

struct SoundGroup {
    enum Type { Effects, Music, Voice, Ambience, Interface, Count };
    static constexpr const char* kNames[] = {"Effects", "Music", "Voice", "Ambience", "Interface"};
    static int find(const std::string& name);  // -1 if there is none.
};

struct PlaySound {
    float volume = 1;
    float pitch = 1;
    bool loop = false;
    Vec3 position{};
    float range = 0;  // 0: heard everywhere, and in stereo.
    int group = SoundGroup::Effects;
    float fade = 0;  // Seconds until it has its volume.
};

struct AudioStats {
    int voices = 0;
    int mixed = 0;
    std::array<float, SoundGroup::Count> levels{};  // Peaks of the last block.
    float peak = 0;
    float limiter = 1;  // Below 1: everything together was too loud and is held down.
};

// Software mixer over one SDL output device. Clips are .wav and .ogg files, or .sfx synth recipes.
class AudioEngine {
public:
    static constexpr int kRate = 48000;

    ~AudioEngine() { shutdown(); }
    bool initialize();
    void shutdown();
    bool active() const { return device_ != 0; }
    void setRoot(const std::filesystem::path& root);

    // Returns a voice id, or 0 if there is no such file. A file that is used for the first time is read in the
    // background, and starts when it is there.
    std::uint32_t play(const std::string& clip, const PlaySound& how);
    void change(std::uint32_t voice, float volume, float pitch, float seconds);
    void setVoicePosition(std::uint32_t voice, const Vec3& position);
    // How much of the way from the listener is walls, 0 to 1.
    void setBlocked(std::uint32_t voice, float blocked);
    void stop(std::uint32_t voice, float fade = 0.01f);
    // One piece at a time. A new one fades in while the old one fades out, the same one just goes on.
    void music(const std::string& clip, float volume, float fade);
    const std::string& playingMusic(float* volume) const {
        *volume = musicVolume_;
        return musicName_;
    }
    void stopAll(bool butMusic = false);
    std::uint32_t ids() const { return nextId_; }  // The number that the next sound gets.
    void setIds(std::uint32_t next) { nextId_ = next; }
    // While ticks may run twice. What was heard goes on, under the number that it gets the second time.
    void track(Reruns* reruns);
    void again(std::uint32_t from, const std::string& music, float volume);  // Goes back to before this tick.
    void settle();                                                          // Has caught up again.
    void setListener(const Vec3& position, const Vec3& right);
    void setRoom(const RoomSound& room);
    void setPaused(bool paused);
    int activeVoices();
    AudioStats stats();
    struct Spatial {
        std::uint32_t id;
        Vec3 position;
    };
    void spatialVoices(std::vector<Spatial>& out);

    float masterVolume = 0.8f;
    std::array<float, SoundGroup::Count> groupVolume{1, 1, 1, 1, 1};
    float echo = 1;          // Of the rooms that Acoustics finds. 0: off.
    float duck = 0.4f;       // What is left of music and ambience while somebody speaks.
    bool onlyLoops = false;  // While time is skipped: what is short would be heard all at once.

    // The mix a game starts with, as kept in project.json. Null gives the defaults.
    void load(const nlohmann::json& settings);
    nlohmann::json settings() const;

    static bool synthesize(const std::string& recipeJson, AudioClip& clip);
    // Whatever the file is. Long .ogg files stay compressed.
    static bool read(const std::filesystem::path& path, AudioClip& clip);

    // Mixes interleaved stereo. Public so tests can render without a device.
    void mix(float* out, int frames);
    void finishLoading();

private:
    struct CloseVorbis {
        void operator()(stb_vorbis* v) const;
    };
    struct Voice {
        std::uint32_t id = 0;
        std::shared_ptr<const AudioClip> clip;
        std::unique_ptr<stb_vorbis, CloseVorbis> stream;
        std::vector<float> window;  // Of the stream, from around the cursor on.
        double cursor = 0.0;        // In frames, of the clip or of the window.
        PlaySound how;
        float fade = 1;  // Goes to fadeTo by fadeStep per second.
        float fadeTo = 1;
        float fadeStep = 0;
        float volume = 1;  // Follows how.volume.
        float blocked = 0;
        float heardBlocked = -1;
        float heardDistance = -1;
        float low[2] = {0, 0};  // Of the filter.
        float left = -1.0f;
        float right = -1.0f;
        float echo = 0;
        bool done = false;
        std::uint32_t endedAt = 0;  // In ticks. It is only silent, as that may not have happened.
        bool ended = false;
        float resume = 1;
    };
    std::shared_ptr<const AudioClip> load(const std::string& name);
    // The next frames at the given step, in stereo or the same on both sides. Returns how many there were.
    int read(Voice& v, double step, int frames, bool stereo);
    void free(std::uint32_t id);  // Gives another number to whatever has this one.
    void lock();
    void unlock();

    std::uint32_t device_ = 0;
    std::filesystem::path root_ = ".";
    std::unordered_map<std::string, std::shared_ptr<AudioClip>> clips_;
    std::vector<Voice> voices_;
    std::uint32_t nextId_ = 1;
    std::uint32_t music_ = 0;
    std::string musicName_;
    Reruns* reruns_ = nullptr;
    std::uint32_t spare_ = 0xFFFFFFFFu;
    float musicVolume_ = 1;
    Vec3 listener_{};
    Vec3 listenerRight_{1, 0, 0};
    bool paused_ = false;
    float ducked_ = 1;
    float limiter_ = 1;
    std::array<float, SoundGroup::Count> gains_{-1, -1, -1, -1, -1};
    Reverb reverb_;
    std::vector<float> part_[2];
    std::vector<float> send_;
    AudioStats stats_;
};

}  // namespace orange
