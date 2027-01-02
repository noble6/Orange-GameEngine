#include "engine/audio/AudioEngine.h"

#include <SDL2/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <thread>

#include "engine/core/Jobs.h"
#include "engine/core/Log.h"
#include "engine/core/Reruns.h"

#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_NO_PUSHDATA_API
#include <stb_vorbis.c>

namespace orange {
namespace {

constexpr std::size_t kMaxVoices = 256;
constexpr std::size_t kMixed = 64;      // The loudest. The others only count time.
constexpr float kStreamSeconds = 12;    // Longer .ogg files are decoded while they play.
constexpr float kSpeedOfSound = 343;

float catmullRom(float a, float b, float c, float d, float t) {
    return b + 0.5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
}

}  // namespace

int SoundGroup::find(const std::string& name) {
    for (int i = 0; i < Count; ++i) {
        if (name == kNames[i]) return i;
    }
    return -1;
}

void AudioEngine::CloseVorbis::operator()(stb_vorbis* v) const { stb_vorbis_close(v); }

void AudioEngine::lock() {
    if (device_ != 0) SDL_LockAudioDevice(device_);
}

void AudioEngine::unlock() {
    if (device_ != 0) SDL_UnlockAudioDevice(device_);
}

bool AudioEngine::initialize() {
    SDL_SetMainReady();
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        ORANGE_WARN("Audio disabled: %s", SDL_GetError());
        return false;
    }
    SDL_AudioSpec want{};
    want.freq = kRate;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = 512;
    want.userdata = this;
    want.callback = [](void* self, Uint8* stream, int bytes) {
        static_cast<AudioEngine*>(self)->mix(reinterpret_cast<float*>(stream), bytes / static_cast<int>(2 * sizeof(float)));
    };
    SDL_AudioSpec have{};
    device_ = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
    if (device_ == 0) {
        ORANGE_WARN("Audio disabled: %s", SDL_GetError());
        return false;
    }
    SDL_PauseAudioDevice(device_, 0);
    return true;
}

void AudioEngine::shutdown() {
    if (device_ != 0) {
        SDL_CloseAudioDevice(device_);
        device_ = 0;
    }
    voices_.clear();
    clips_.clear();
    musicName_.clear();
}

void AudioEngine::setRoot(const std::filesystem::path& root) {
    if (root == root_) return;
    stopAll();
    root_ = root;
    clips_.clear();
}

bool AudioEngine::synthesize(const std::string& recipeJson, AudioClip& clip) {
    nlohmann::json r;
    try {
        r = nlohmann::json::parse(recipeJson);
        const std::string wave = r.value("wave", "sine");
        const float seconds = std::clamp(r.value("seconds", 0.3f), 0.01f, 20.0f);
        const float frequency = r.value("frequency", 440.0f);
        const float slide = r.value("slide", 0.0f);  // Octaves over the whole sound.
        const float vibrato = r.value("vibrato", 0.0f);
        const float vibratoRate = r.value("vibratoRate", 6.0f);
        const float noise = r.value("noise", 0.0f);
        const float attack = std::max(0.0005f, r.value("attack", 0.002f));
        const float decay = r.value("decay", 5.0f);
        const float lowpass = std::clamp(r.value("lowpass", 1.0f), 0.001f, 1.0f);
        const float drive = std::max(0.01f, r.value("drive", 1.0f));
        const float gain = r.value("gain", 0.6f);
        const std::size_t n = static_cast<std::size_t>(seconds * kRate);
        clip.samples.resize(n);
        clip.channels = 1;
        clip.rate = kRate;
        clip.frames = n;
        double phase = 0;
        float filtered = 0;
        std::uint32_t rng = 0x12345678u;
        for (std::size_t i = 0; i < n; ++i) {
            const float t = static_cast<float>(i) / kRate;
            const float u = t / seconds;
            const float f = frequency * std::exp2(slide * u + vibrato * std::sin(2 * kPi * vibratoRate * t));
            phase += f / kRate;
            const float p = static_cast<float>(phase - std::floor(phase));
            float s;
            if (wave == "square") {
                s = p < 0.5f ? 1.0f : -1.0f;
            } else if (wave == "saw") {
                s = 2 * p - 1;
            } else if (wave == "triangle") {
                s = 4 * std::fabs(p - 0.5f) - 1;
            } else {
                s = std::sin(2 * kPi * p);
            }
            rng ^= rng << 13;
            rng ^= rng >> 17;
            rng ^= rng << 5;
            s = mathLerp(s, static_cast<float>(rng) / 2147483648.0f - 1.0f, noise);
            filtered += (s - filtered) * lowpass;
            const float envelope = std::min(1.0f, t / attack) * std::exp(-decay * u) * std::min(1.0f, (1 - u) * 20.0f);
            clip.samples[i] = std::tanh(filtered * drive) * envelope * gain;
        }
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

namespace {

// How many bytes from the start are whole pages of an Ogg file. Each of them has a checksum.
std::size_t soundPages(const std::vector<unsigned char>& data) {
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t r = i << 24;
            for (int k = 0; k < 8; ++k) r = (r << 1) ^ ((r & 0x80000000u) != 0 ? 0x04c11db7u : 0u);
            t[i] = r;
        }
        return t;
    }();
    std::size_t at = 0;
    while (data.size() - at >= 27 && std::memcmp(data.data() + at, "OggS", 4) == 0) {
        const std::size_t segments = data[at + 26];
        std::size_t size = 27 + segments;
        if (data.size() - at < size) break;
        for (std::size_t i = 0; i < segments; ++i) size += data[at + 27 + i];
        if (data.size() - at < size) break;
        std::uint32_t sum = 0;
        for (std::size_t i = 0; i < size; ++i) sum = (sum << 8) ^ table[(sum >> 24) ^ (i >= 22 && i < 26 ? 0u : data[at + i])];
        std::uint32_t told = 0;
        for (std::size_t i = 0; i < 4; ++i) told |= static_cast<std::uint32_t>(data[at + 22 + i]) << (8 * i);
        if (sum != told) break;
        at += size;
    }
    return at;
}

}  // namespace

bool AudioEngine::read(const std::filesystem::path& path, AudioClip& clip) {
    std::string kind = path.extension().string();
    std::transform(kind.begin(), kind.end(), kind.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (kind == ".sfx") {
        std::ifstream in(path);
        std::stringstream text;
        text << in.rdbuf();
        return in.good() && synthesize(text.str(), clip);
    }
    if (kind == ".ogg") {
        std::ifstream in(path, std::ios::binary);
        std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        int error = 0;
        data.resize(soundPages(data));  // The decoder trusts what it reads.
        const std::unique_ptr<stb_vorbis, CloseVorbis> v(data.empty() ? nullptr : stb_vorbis_open_memory(data.data(), static_cast<int>(data.size()), &error, nullptr));
        if (v == nullptr) return false;
        const stb_vorbis_info info = stb_vorbis_get_info(v.get());
        clip.channels = std::min(info.channels, 2);
        clip.rate = static_cast<int>(info.sample_rate);
        clip.frames = stb_vorbis_stream_length_in_samples(v.get());
        if (clip.rate <= 0 || clip.frames == 0) return false;
        if (clip.seconds() > kStreamSeconds) {
            clip.vorbis = std::move(data);
            return true;
        }
        const std::size_t channels = static_cast<std::size_t>(clip.channels);
        clip.samples.resize(static_cast<std::size_t>(clip.frames) * channels);
        std::size_t have = 0;
        while (have < clip.samples.size()) {
            const int n = stb_vorbis_get_samples_float_interleaved(v.get(), clip.channels, clip.samples.data() + have, static_cast<int>(clip.samples.size() - have));
            if (n <= 0) break;
            have += static_cast<std::size_t>(n) * channels;
        }
        clip.samples.resize(have);
        clip.frames = have / channels;
        return have > 0;
    }
    SDL_AudioSpec spec{};
    Uint8* data = nullptr;
    Uint32 bytes = 0;
    if (SDL_LoadWAV(path.string().c_str(), &spec, &data, &bytes) == nullptr) return false;
    bool ok = false;
    SDL_AudioCVT cvt;
    const Uint8 channels = spec.channels > 1 ? 2 : 1;
    if (SDL_BuildAudioCVT(&cvt, spec.format, spec.channels, spec.freq, AUDIO_F32SYS, channels, kRate) >= 0) {
        std::vector<Uint8> buffer(static_cast<std::size_t>(bytes) * static_cast<std::size_t>(std::max(cvt.len_mult, 1)));
        std::copy(data, data + bytes, buffer.begin());
        cvt.buf = buffer.data();
        cvt.len = static_cast<int>(bytes);
        cvt.len_cvt = cvt.len;
        if (cvt.needed == 0 || SDL_ConvertAudio(&cvt) == 0) {
            const float* f = reinterpret_cast<const float*>(buffer.data());
            clip.samples.assign(f, f + static_cast<std::size_t>(cvt.len_cvt) / sizeof(float));
            clip.channels = channels;
            clip.rate = kRate;
            clip.frames = clip.samples.size() / channels;
            ok = clip.frames > 0;
        }
    }
    SDL_FreeWAV(data);
    return ok;
}

std::shared_ptr<const AudioClip> AudioEngine::load(const std::string& name) {
    if (const auto it = clips_.find(name); it != clips_.end()) return it->second;
    const std::filesystem::path path = root_ / name;
    std::error_code ec;
    if (name.empty() || !std::filesystem::is_regular_file(path, ec)) {
        ORANGE_ERROR("Sound not found: %s", name.c_str());
        return clips_[name] = nullptr;
    }
    const std::shared_ptr<AudioClip> clip = std::make_shared<AudioClip>();
    clips_[name] = clip;
    Jobs::run([clip, path, name] {
        const bool ok = read(path, *clip);
        if (!ok) ORANGE_ERROR("Cannot read the sound %s", name.c_str());
        clip->state.store(ok ? AudioClip::Ready : AudioClip::Failed, std::memory_order_release);
    });
    return clip;
}

void AudioEngine::finishLoading() {
    for (const auto& [name, clip] : clips_) {
        while (clip != nullptr && clip->state.load(std::memory_order_acquire) == AudioClip::Loading) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

std::uint32_t AudioEngine::play(const std::string& name, const PlaySound& how) {
    const std::shared_ptr<const AudioClip> clip = load(name);
    if (clip == nullptr) return 0;
    if (onlyLoops && !how.loop) return nextId_++;
    if (reruns_ != nullptr) {
        free(nextId_);
        const std::optional<Reruns::Item> known = reruns_->find(name);
        reruns_->add(name, nextId_, how.loop);
        if (known) {
            lock();
            for (Voice& v : voices_) {
                if (v.id != known->id) continue;
                v.id = nextId_;
                v.how.position = how.position;
            }
            unlock();
            return nextId_++;
        }
    }
    Voice v;
    v.id = nextId_++;
    v.clip = clip;
    v.how = how;
    v.how.pitch = std::clamp(how.pitch, 0.05f, 8.0f);
    v.how.group = std::clamp(how.group, 0, SoundGroup::Count - 1);
    v.volume = how.volume;
    if (how.fade > 0) {
        v.fade = 0;
        v.fadeStep = 1 / how.fade;
    }
    const std::uint32_t id = v.id;
    lock();
    if (voices_.size() >= kMaxVoices) {
        // The quietest one that would end anyway.
        auto least = voices_.end();
        for (auto it = voices_.begin(); it != voices_.end(); ++it) {
            if (!it->how.loop && (least == voices_.end() || std::max(it->left, it->right) < std::max(least->left, least->right))) least = it;
        }
        voices_.erase(least != voices_.end() ? least : voices_.begin());
    }
    voices_.push_back(std::move(v));
    unlock();
    return id;
}

void AudioEngine::change(std::uint32_t id, float volume, float pitch, float seconds) {
    lock();
    for (Voice& v : voices_) {
        if (v.id != id) continue;
        if (seconds > 0 && v.volume > 0 && volume != v.how.volume) {
            // As a fade from where it is.
            const float now = v.volume * v.fade;
            v.volume = std::max(volume, now);
            v.fade = v.volume > 0 ? now / v.volume : 0;
            v.fadeTo = v.volume > 0 ? volume / v.volume : 0;
            v.fadeStep = std::fabs(v.fadeTo - v.fade) / seconds;
        } else if (volume != v.how.volume) {
            v.volume = volume;
        }
        v.how.volume = volume;
        v.how.pitch = std::clamp(pitch, 0.05f, 8.0f);
    }
    unlock();
}

void AudioEngine::setVoicePosition(std::uint32_t id, const Vec3& p) {
    lock();
    for (Voice& v : voices_) {
        if (v.id == id) v.how.position = p;
    }
    unlock();
}

void AudioEngine::setBlocked(std::uint32_t id, float blocked) {
    lock();
    for (Voice& v : voices_) {
        if (v.id == id) v.blocked = std::clamp(blocked, 0.0f, 1.0f);
    }
    unlock();
}

void AudioEngine::stop(std::uint32_t id, float fade) {
    if (id == 0) return;
    lock();
    for (Voice& v : voices_) {
        if (v.id != id || v.ended) continue;
        v.resume = v.fadeTo;
        v.ended = reruns_ != nullptr;
        v.endedAt = v.ended ? reruns_->tick() : 0;
        v.done = !v.ended;
        v.fadeTo = 0;
        v.fadeStep = 1 / std::max(fade, 0.005f);
    }
    unlock();
}

void AudioEngine::music(const std::string& name, float volume, float fade) {
    musicVolume_ = volume;
    if (name == musicName_ && music_ != 0) {
        change(music_, volume, 1, fade);
        return;
    }
    stop(music_, fade);
    PlaySound how;
    how.volume = volume;
    how.loop = true;
    how.group = SoundGroup::Music;
    how.fade = fade;
    musicName_ = name;
    music_ = name.empty() ? 0 : play(name, how);
}

void AudioEngine::stopAll(bool butMusic) {
    lock();
    std::erase_if(voices_, [&](const Voice& v) { return !butMusic || v.id != music_; });
    if (!butMusic) reverb_.clear();
    unlock();
    if (butMusic) return;
    nextId_ = 1;
    music_ = 0;
    musicName_.clear();
}

void AudioEngine::track(Reruns* reruns) {
    reruns_ = reruns;
    if (reruns != nullptr) return;
    lock();
    for (Voice& v : voices_) v.done |= v.ended;
    unlock();
}

void AudioEngine::free(std::uint32_t id) {
    lock();
    for (Voice& v : voices_) {
        if (v.id != id) continue;
        reruns_->rename(id, spare_);
        if (music_ == id) music_ = spare_;
        v.id = spare_--;
    }
    unlock();
}

void AudioEngine::again(std::uint32_t from, const std::string& name, float volume) {
    reruns_->again(from);
    lock();
    for (Voice& v : voices_) {
        if (!v.ended || v.endedAt < from) continue;
        v.ended = false;
        v.fadeTo = v.resume;
    }
    unlock();
    if (name != musicName_) music(name, volume, 0.3f);
}

void AudioEngine::settle() {
    for (const Reruns::Item& i : reruns_->settle()) {
        if (i.lasting && i.id != music_) stop(i.id, 0.05f);  // It should never have started.
    }
    lock();
    for (Voice& v : voices_) v.done |= v.ended && v.endedAt + 60 < reruns_->tick();
    unlock();
}

void AudioEngine::setListener(const Vec3& p, const Vec3& right) {
    lock();
    listener_ = p;
    listenerRight_ = right;
    unlock();
}

void AudioEngine::load(const nlohmann::json& j) {
    const auto number = [&](const char* name, float otherwise) { return j.is_object() && j.contains(name) && j[name].is_number() ? std::clamp(j[name].get<float>(), 0.0f, 2.0f) : otherwise; };
    masterVolume = number("Master", 0.8f);
    for (std::size_t g = 0; g < groupVolume.size(); ++g) groupVolume[g] = number(SoundGroup::kNames[g], 1);
    duck = number("duck", 0.4f);
    echo = number("echo", 1);
}

nlohmann::json AudioEngine::settings() const {
    nlohmann::json j{{"Master", masterVolume}, {"duck", duck}, {"echo", echo}};
    for (std::size_t g = 0; g < groupVolume.size(); ++g) j[SoundGroup::kNames[g]] = groupVolume[g];
    return j;
}

void AudioEngine::setRoom(const RoomSound& found) {
    RoomSound room = found;
    room.level *= echo;
    for (RoomSound::Reflection& r : room.reflections) {
        r.left *= echo;
        r.right *= echo;
    }
    lock();
    reverb_.set(room);
    unlock();
}

void AudioEngine::setPaused(bool paused) {
    lock();
    paused_ = paused;
    unlock();
}

int AudioEngine::activeVoices() {
    lock();
    const int n = static_cast<int>(voices_.size());
    unlock();
    return n;
}

AudioStats AudioEngine::stats() {
    lock();
    const AudioStats s = stats_;
    unlock();
    return s;
}

void AudioEngine::spatialVoices(std::vector<Spatial>& out) {
    out.clear();
    lock();
    for (const Voice& v : voices_) {
        if (v.how.range > 0 && !v.done && lengthSquared(v.how.position - listener_) < v.how.range * v.how.range) out.push_back({v.id, v.how.position});
    }
    unlock();
}

int AudioEngine::read(Voice& v, double step, int frames, bool stereo) {
    const AudioClip& clip = *v.clip;
    const std::size_t channels = static_cast<std::size_t>(clip.channels);
    const float* data = clip.samples.data();
    std::uint64_t count = clip.frames;
    const bool streams = !clip.vorbis.empty();
    if (streams) {
        if (v.stream == nullptr) {
            int error = 0;
            v.stream.reset(stb_vorbis_open_memory(clip.vorbis.data(), static_cast<int>(clip.vorbis.size()), &error, nullptr));
            if (v.stream == nullptr) return 0;
        }
        // Forget what is behind the cursor, except for the one frame the interpolation looks back to.
        const std::size_t behind = v.cursor >= 1 ? static_cast<std::size_t>(v.cursor) - 1 : 0;
        if (behind > 0) {
            const std::size_t gone = std::min(behind * channels, v.window.size());
            v.window.erase(v.window.begin(), v.window.begin() + static_cast<std::ptrdiff_t>(gone));
            v.cursor -= static_cast<double>(gone / channels);
        }
        const std::size_t need = (static_cast<std::size_t>(v.cursor + step * frames) + 4) * channels;
        bool again = false;
        while (v.window.size() < need) {
            const std::size_t have = v.window.size();
            v.window.resize(have + 4096 * channels);
            const int n = stb_vorbis_get_samples_float_interleaved(v.stream.get(), clip.channels, v.window.data() + have, static_cast<int>(4096 * channels));
            v.window.resize(have + static_cast<std::size_t>(std::max(n, 0)) * channels);
            if (n > 0) {
                again = false;
                continue;
            }
            // The end. The next pass follows without a gap.
            if (!v.how.loop || again) break;
            stb_vorbis_seek_start(v.stream.get());
            again = true;
        }
        data = v.window.data();
        count = v.window.size() / channels;
    }
    const bool wraps = v.how.loop && !streams;
    const auto at = [&](std::int64_t i, std::size_t c) {
        if (i < 0) i = wraps ? i + static_cast<std::int64_t>(count) : 0;
        if (i >= static_cast<std::int64_t>(count)) {
            if (!wraps) return 0.0f;
            i %= static_cast<std::int64_t>(count);
        }
        return data[static_cast<std::size_t>(i) * channels + c];
    };
    int n = 0;
    for (; n < frames; ++n) {
        if (v.cursor >= static_cast<double>(count)) {
            if (!wraps) break;
            v.cursor = std::fmod(v.cursor, static_cast<double>(count));
        }
        const std::int64_t i = static_cast<std::int64_t>(v.cursor);
        const float t = static_cast<float>(v.cursor - static_cast<double>(i));
        const auto value = [&](std::size_t c) { return t == 0 ? at(i, c) : catmullRom(at(i - 1, c), at(i, c), at(i + 1, c), at(i + 2, c), t); };
        const float left = value(0);
        const float right = channels > 1 ? value(1) : left;
        part_[0][static_cast<std::size_t>(n)] = stereo ? left : (left + right) * 0.5f;
        part_[1][static_cast<std::size_t>(n)] = stereo ? right : (left + right) * 0.5f;
        v.cursor += step;
    }
    return n;
}

void AudioEngine::mix(float* out, int frames) {
    std::fill(out, out + static_cast<std::ptrdiff_t>(frames) * 2, 0.0f);
    if (paused_ || frames <= 0) return;
    const std::size_t size = static_cast<std::size_t>(frames);
    for (std::vector<float>* b : {&part_[0], &part_[1], &send_}) b->assign(size, 0.0f);
    const float dt = static_cast<float>(frames) / kRate;

    bool speech = false;
    for (const Voice& v : voices_) speech |= v.how.group == SoundGroup::Voice && !v.done && v.clip->state.load(std::memory_order_acquire) == AudioClip::Ready;
    ducked_ += ((speech ? duck : 1.0f) - ducked_) * (1 - std::exp(-dt * (speech ? 12.0f : 2.0f)));
    std::array<float, SoundGroup::Count> gains{};
    for (std::size_t g = 0; g < gains.size(); ++g) {
        gains[g] = groupVolume[g] * (g == SoundGroup::Music || g == SoundGroup::Ambience ? ducked_ : 1.0f);
        if (gains_[g] < 0) gains_[g] = gains[g];
    }

    // Where everything is, as loud as it is there.
    struct Heard {
        std::size_t voice;
        float left, right, echo, loudness;
        double step;
    };
    std::vector<Heard> heard;
    heard.reserve(voices_.size());
    for (std::size_t i = 0; i < voices_.size(); ++i) {
        Voice& v = voices_[i];
        const int state = v.clip->state.load(std::memory_order_acquire);
        if (state == AudioClip::Loading) continue;
        if (state == AudioClip::Failed) {
            v.done = true;
            v.fade = 0;
            continue;
        }
        if (v.fade != v.fadeTo) v.fade = v.fade < v.fadeTo ? std::min(v.fadeTo, v.fade + v.fadeStep * dt) : std::max(v.fadeTo, v.fade - v.fadeStep * dt);
        const float gain = v.volume * v.fade * gains[static_cast<std::size_t>(v.how.group)];
        Heard h{i, gain, gain, 0, 0, static_cast<double>(v.how.pitch) * v.clip->rate / kRate};
        if (v.how.range > 0) {
            const Vec3 d = v.how.position - listener_;
            const float distance = length(d);
            if (v.heardBlocked < 0) v.heardBlocked = v.blocked;
            v.heardBlocked += (v.blocked - v.heardBlocked) * (1 - std::exp(-dt * 8));
            // What comes nearer sounds higher. A jump is not a movement.
            if (v.heardDistance < 0 || std::fabs(distance - v.heardDistance) > 15) v.heardDistance = distance;
            const float moved = (distance - v.heardDistance) * (1 - std::exp(-dt * 10));
            v.heardDistance += moved;
            h.step *= static_cast<double>(std::clamp(1 - moved / dt / kSpeedOfSound, 0.6f, 1.6f));
            const float fade = std::clamp(1.0f - distance / v.how.range, 0.0f, 1.0f);
            const float pan = distance > 0.3f ? dot(d, listenerRight_) / distance * 0.7f : 0.0f;
            const float direct = fade * fade * (1 - 0.65f * v.heardBlocked);
            h.left = gain * direct * std::sqrt(0.5f * (1 - pan)) * 1.414f;
            h.right = gain * direct * std::sqrt(0.5f * (1 + pan)) * 1.414f;
            h.echo = gain * fade;  // Echoes reach further than the sound itself.
        }
        h.loudness = std::max({h.left, h.right, h.echo * 0.3f});
        heard.push_back(h);
    }
    std::size_t mixed = heard.size();
    if (heard.size() > kMixed) {
        mixed = kMixed;
        std::nth_element(heard.begin(), heard.begin() + static_cast<std::ptrdiff_t>(kMixed), heard.end(), [](const Heard& a, const Heard& b) { return a.loudness > b.loudness; });
    }
    stats_.levels.fill(0);
    for (std::size_t n = 0; n < heard.size(); ++n) {
        const Heard& h = heard[n];
        Voice& v = voices_[h.voice];
        const bool faded = v.fade <= 0 && v.fadeTo <= 0;
        if ((n >= mixed || h.loudness < 1e-5f) && v.clip->vorbis.empty() && std::max(v.left, v.right) < 1e-4f) {
            // Nobody hears it, but its time goes on.
            v.cursor += h.step * frames;
            if (v.how.loop) v.cursor = std::fmod(v.cursor, static_cast<double>(v.clip->frames));
            v.done |= v.cursor >= static_cast<double>(v.clip->frames) || faded;
            if (v.done && !faded) v.fade = v.fadeTo = 0;
            v.left = v.right = h.loudness < 1e-5f ? 0.0f : -1.0f;
            v.echo = 0;
            continue;
        }
        const float left = n < mixed ? h.left : 0;
        const float right = n < mixed ? h.right : 0;
        const float reverb = n < mixed ? h.echo : 0;
        if (v.left < 0) {
            v.left = left;
            v.right = right;
            v.echo = reverb;
        }
        const int got = read(v, h.step, frames, v.how.range <= 0);
        // Walls take the high tones: from open to 500 Hz.
        const float open = std::max(v.heardBlocked, 0.0f);
        const float k = open < 0.01f ? 1.0f : 1 - std::exp(-2 * kPi * 500.0f * std::pow(30.0f, 1 - open) / kRate);
        float peak = 0;
        const float inverse = 1 / static_cast<float>(frames);
        for (int i = 0; i < got; ++i) {
            const std::size_t s = static_cast<std::size_t>(i);
            const float t = static_cast<float>(i) * inverse;  // Ramp gains to avoid clicks.
            v.low[0] += (part_[0][s] - v.low[0]) * k;
            v.low[1] += (part_[1][s] - v.low[1]) * k;
            const float l = v.low[0] * mathLerp(v.left, left, t);
            const float r = v.low[1] * mathLerp(v.right, right, t);
            out[i * 2] += l;
            out[i * 2 + 1] += r;
            send_[s] += (v.low[0] + v.low[1]) * 0.5f * mathLerp(v.echo, reverb, t);
            peak = std::max({peak, std::fabs(l), std::fabs(r)});
        }
        float& level = stats_.levels[static_cast<std::size_t>(v.how.group)];
        level = std::min(level + peak, 4.0f);
        v.left = left;
        v.right = right;
        v.echo = reverb;
        if (got < frames || faded) {
            v.done = true;
            v.fade = v.fadeTo = 0;
        }
    }
    gains_ = gains;
    std::erase_if(voices_, [](const Voice& v) { return v.done && v.fade <= 0; });

    reverb_.process(send_.data(), out, frames);

    // Hold everything down together when it gets too loud, instead of cutting off the tops.
    float peak = 0;
    for (int i = 0; i < frames * 2; ++i) peak = std::max(peak, std::fabs(out[i] *= masterVolume));
    const float before = limiter_;
    const float target = peak > 0.95f ? 0.95f / peak : 1.0f;
    limiter_ = target < limiter_ ? target : limiter_ + (target - limiter_) * (1 - std::exp(-dt * 3));
    for (int i = 0; i < frames; ++i) {
        const float gain = mathLerp(before, limiter_, std::min(static_cast<float>(i) / 64.0f, 1.0f));
        for (int c = 0; c < 2; ++c) out[i * 2 + c] = std::clamp(out[i * 2 + c] * gain, -1.0f, 1.0f);
    }
    stats_.voices = static_cast<int>(voices_.size());
    stats_.mixed = static_cast<int>(mixed);
    stats_.peak = peak * limiter_;
    stats_.limiter = limiter_;
}

}  // namespace orange
