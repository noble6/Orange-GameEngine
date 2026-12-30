#include "engine/audio/AudioEngine.h"

#include <SDL2/SDL.h>

#include <algorithm>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sstream>

#include "engine/core/Log.h"

namespace orange {
namespace {
constexpr int kRate = 48000;
constexpr std::size_t kMaxVoices = 64;
}  // namespace

void AudioEngine::lock() {
    if (device_ != 0) SDL_LockAudioDevice(device_);
}

void AudioEngine::unlock() {
    if (device_ != 0) SDL_UnlockAudioDevice(device_);
}

bool AudioEngine::initialize() {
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

std::shared_ptr<const AudioClip> AudioEngine::load(const std::string& name) {
    if (const auto it = clips_.find(name); it != clips_.end()) return it->second;
    std::shared_ptr<AudioClip> clip = std::make_shared<AudioClip>();
    const std::filesystem::path path = root_ / name;
    bool ok = false;
    if (path.extension() == ".sfx") {
        std::ifstream in(path);
        std::stringstream text;
        text << in.rdbuf();
        ok = in.good() && synthesize(text.str(), *clip);
    } else {
        SDL_AudioSpec spec{};
        Uint8* data = nullptr;
        Uint32 bytes = 0;
        if (SDL_LoadWAV(path.string().c_str(), &spec, &data, &bytes) != nullptr) {
            SDL_AudioCVT cvt;
            if (SDL_BuildAudioCVT(&cvt, spec.format, spec.channels, spec.freq, AUDIO_F32SYS, 1, kRate) >= 0) {
                std::vector<Uint8> buffer(static_cast<std::size_t>(bytes) * static_cast<std::size_t>(std::max(cvt.len_mult, 1)));
                std::copy(data, data + bytes, buffer.begin());
                cvt.buf = buffer.data();
                cvt.len = static_cast<int>(bytes);
                cvt.len_cvt = cvt.len;
                if (cvt.needed == 0 || SDL_ConvertAudio(&cvt) == 0) {
                    const float* f = reinterpret_cast<const float*>(buffer.data());
                    clip->samples.assign(f, f + static_cast<std::size_t>(cvt.len_cvt) / sizeof(float));
                    ok = true;
                }
            }
            SDL_FreeWAV(data);
        }
    }
    if (!ok) {
        ORANGE_ERROR("Cannot load sound %s", name.c_str());
        clip = nullptr;
    }
    clips_[name] = clip;
    return clip;
}

std::uint32_t AudioEngine::play(const std::string& name, float volume, float pitch, bool loop, const Vec3& position, float range) {
    const std::shared_ptr<const AudioClip> clip = load(name);
    if (clip == nullptr || clip->samples.empty()) return 0;
    if (onlyLoops && !loop) return nextId_++;
    lock();
    if (voices_.size() >= kMaxVoices) voices_.erase(voices_.begin());
    Voice v;
    v.id = nextId_++;
    v.clip = clip;
    v.volume = volume;
    v.pitch = std::clamp(pitch, 0.05f, 8.0f);
    v.loop = loop;
    v.position = position;
    v.range = range;
    voices_.push_back(v);
    unlock();
    return v.id;
}

void AudioEngine::setVoicePosition(std::uint32_t id, const Vec3& p) {
    lock();
    for (Voice& v : voices_) {
        if (v.id == id) v.position = p;
    }
    unlock();
}

void AudioEngine::stop(std::uint32_t id) {
    lock();
    voices_.erase(std::remove_if(voices_.begin(), voices_.end(), [id](const Voice& v) { return v.id == id; }), voices_.end());
    unlock();
}

void AudioEngine::stopAll() {
    lock();
    voices_.clear();
    unlock();
}

void AudioEngine::setListener(const Vec3& p, const Vec3& right) {
    lock();
    listener_ = p;
    listenerRight_ = right;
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

void AudioEngine::mix(float* out, int frames) {
    std::fill(out, out + static_cast<std::ptrdiff_t>(frames) * 2, 0.0f);
    if (paused_) return;
    for (Voice& v : voices_) {
        float left = v.volume;
        float right = v.volume;
        if (v.range > 0) {
            const Vec3 d = v.position - listener_;
            const float distance = length(d);
            const float fade = std::clamp(1.0f - distance / v.range, 0.0f, 1.0f);
            const float pan = distance > 0.3f ? dot(d, listenerRight_) / distance * 0.7f : 0.0f;
            left *= fade * fade * std::sqrt(0.5f * (1 - pan)) * 1.414f;
            right *= fade * fade * std::sqrt(0.5f * (1 + pan)) * 1.414f;
        }
        if (v.left < 0) {
            v.left = left;
            v.right = right;
        }
        const std::vector<float>& s = v.clip->samples;
        const double size = static_cast<double>(s.size());
        for (int i = 0; i < frames; ++i) {
            if (v.cursor >= size) {
                if (!v.loop) break;
                v.cursor -= size;
            }
            const std::size_t at = static_cast<std::size_t>(v.cursor);
            const float next = at + 1 < s.size() ? s[at + 1] : (v.loop ? s[0] : 0.0f);
            const float value = mathLerp(s[at], next, static_cast<float>(v.cursor - static_cast<double>(at)));
            const float k = static_cast<float>(i) / static_cast<float>(frames);  // Ramp gains to avoid clicks.
            out[i * 2] += value * mathLerp(v.left, left, k);
            out[i * 2 + 1] += value * mathLerp(v.right, right, k);
            v.cursor += v.pitch;
        }
        v.left = left;
        v.right = right;
    }
    voices_.erase(std::remove_if(voices_.begin(), voices_.end(),
                                 [](const Voice& v) { return !v.loop && v.cursor >= static_cast<double>(v.clip->samples.size()); }),
                  voices_.end());
    for (int i = 0; i < frames * 2; ++i) out[i] = std::tanh(out[i] * masterVolume);
}

}  // namespace orange
