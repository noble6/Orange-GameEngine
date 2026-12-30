#include "engine/anim/Sequence.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "engine/assets/AssetLibrary.h"
#include "engine/audio/AudioEngine.h"
#include "engine/core/Log.h"

namespace orange {
namespace {

template <class Fn>
bool visit(Scene& scene, Entity e, const std::string& component, Fn&& fn) {
    if (!scene.valid(e)) return false;
    if (component == Transform::kName) {
        fn(scene.transform(e));
        scene.markDirty(e);
        return true;
    }
    bool found = false;
    forEachType(OptionalComponents{}, [&]<class T>() {
        if (found || component != T::kName) return;
        if (T* c = scene.get<T>(e)) {
            fn(*c);
            found = true;
        }
    });
    return found;
}

// Sets one field without going through a document.
struct Setter {
    const std::string& name;
    SequenceTracks::Shape shape;
    const Vec4& v;
    const Json& raw;
    bool changed = false;
    template <class T>
    void put(T& to, const T& value) {
        changed = changed || std::memcmp(&to, &value, sizeof(T)) != 0;
        to = value;
    }
    void field(const char* n, float& to, const FieldInfo& = {}) {
        if (name == n && shape == SequenceTracks::Number) put(to, v.x);
    }
    void field(const char* n, Vec3& to, const FieldInfo& = {}) {
        if (name == n && shape == SequenceTracks::Vector) put(to, Vec3{v.x, v.y, v.z});
    }
    void field(const char* n, Vec4& to, const FieldInfo& = {}) {
        if (name == n && shape == SequenceTracks::Vector) put(to, v);
    }
    void field(const char* n, Quat& to, const FieldInfo& = {}) {
        if (name == n && shape == SequenceTracks::Turn) put(to, Quat{v.x, v.y, v.z, v.w});
    }
    void field(const char* n, bool& to, const FieldInfo& = {}) {
        if (name == n && raw.is_boolean()) put(to, raw.get<bool>());
    }
    void field(const char* n, int& to, const FieldInfo& f = {}) {
        if (name != n) return;
        const int was = to;
        const Json one{{name, raw}};
        JsonReader{one}.field(n, to, f);
        changed = changed || to != was;
    }
    void field(const char* n, std::string& to, const FieldInfo& = {}) {
        if (name != n || !raw.is_string() || raw.get_ref<const std::string&>() == to) return;
        to = raw.get<std::string>();
        changed = true;
    }
};

bool set(Scene& scene, Entity e, const std::string& component, const std::string& field, SequenceTracks::Shape shape, const Vec4& v, const Json& raw) {
    if (!scene.valid(e)) return false;
    if (component == "Entity") {
        if (raw.is_boolean() && scene.info(e).active != raw.get<bool>()) scene.setActive(e, raw.get<bool>());
        return true;
    }
    Setter setter{field, shape, v, raw};
    return visit(scene, e, component, [&](auto& c) {
        c.reflect(setter);
        using T = std::decay_t<decltype(c)>;
        // These keep something that was made from their fields.
        if constexpr (std::is_same_v<T, MeshRenderer> || std::is_same_v<T, RigidBody> || std::is_same_v<T, Collider> || std::is_same_v<T, CharacterController> || std::is_same_v<T, Joint>) {
            if (setter.changed) scene.pool<T>().touch(e);
        }
    });
}

float at(const Vec4& v, int i) { return (&v.x)[i]; }

// The last key at or before a time, -1 before the first.
int keyAt(const std::vector<SequenceTracks::Key>& keys, float time) {
    const auto it = std::upper_bound(keys.begin(), keys.end(), time, [](float t, const SequenceTracks::Key& k) { return t < k.time; });
    return static_cast<int>(it - keys.begin()) - 1;
}

bool below(Scene& scene, Entity e, Entity owner) {
    for (; scene.valid(e); e = scene.transform(e).parent) {
        if (e == owner) return true;
    }
    return false;
}

}  // namespace

Entity sequenceTarget(Scene& scene, Entity owner, const Json& reference) {
    if (!reference.is_object()) return kNoEntity;
    const std::string name = reference.value("name", std::string());
    const std::string id = reference.value("id", std::string());
    const Entity exact = id.empty() ? kNoEntity : scene.findUuid(uuidFromString(id));
    if (exact != kNoEntity && below(scene, exact, owner)) return exact;
    if (!name.empty()) {
        std::vector<Entity> stack{owner};
        while (!stack.empty()) {
            const Entity e = stack.back();
            stack.pop_back();
            if (scene.info(e).name == name) return e;
            const std::vector<Entity>& c = scene.transform(e).children;
            stack.insert(stack.end(), c.rbegin(), c.rend());
        }
    }
    if (exact != kNoEntity) return exact;
    return name.empty() ? kNoEntity : scene.find(name);
}

bool readField(Scene& scene, Entity e, const std::string& component, const std::string& field, Json& out) {
    if (component == "Entity") {
        if (!scene.valid(e) || field != "active") return false;
        out = scene.info(e).active;
        return true;
    }
    if (!scene.valid(e)) return false;
    Json all = Json::object();
    JsonWriter w{all};
    if (component == Transform::kName) {
        scene.transform(e).reflect(w);
    } else if (!visit(scene, e, component, [&](auto& c) { c.reflect(w); })) {
        return false;
    }
    const auto it = all.find(field);
    if (it == all.end()) return false;
    out = *it;
    return true;
}

SequenceTracks::Shape shapeOf(const std::string& component, const std::string& field, const Json& value) {
    if (component == Transform::kName && field == "rotation") return SequenceTracks::Turn;
    if (value.is_number_float()) return SequenceTracks::Number;
    if (value.is_array() && (value.size() == 3 || value.size() == 4)) return SequenceTracks::Vector;
    return SequenceTracks::Step;
}

bool writeField(Scene& scene, Entity e, const std::string& component, const std::string& field, const Json& value) {
    SequenceTracks::Shape shape = shapeOf(component, field, value);
    if (value.is_number()) shape = SequenceTracks::Number;
    Vec4 v{};
    if (value.is_number()) v.x = value.get<float>();
    if (value.is_array()) {
        for (std::size_t i = 0; i < std::min<std::size_t>(value.size(), 4); ++i) {
            if (value[i].is_number()) (&v.x)[i] = value[i].get<float>();
        }
    }
    return set(scene, e, component, field, shape, v, value);
}

SequenceTracks SequenceTracks::read(Scene& scene, Entity owner) {
    SequenceTracks out;
    const Sequence* s = scene.get<Sequence>(owner);
    if (s == nullptr || !s->tracks.is_array()) return out;
    static constexpr const char* kKinds[] = {"value", "camera", "event", "sound", "text", "clip"};
    for (std::size_t n = 0; n < s->tracks.size(); ++n) {
        const Json& j = s->tracks[n];
        if (!j.is_object() || !j.contains("keys") || !j["keys"].is_array()) continue;
        Track t;
        t.source = n;
        const std::string kind = j.value("kind", std::string("value"));
        for (int i = 0; i < 6; ++i) {
            if (kind == kKinds[i]) t.kind = static_cast<Kind>(i);
        }
        if (t.kind == Value || t.kind == Clip) t.target = sequenceTarget(scene, owner, j);
        t.component = j.value("component", std::string());
        t.field = j.value("field", std::string());
        for (const Json& k : j["keys"]) {
            if (!k.is_object()) continue;
            Key key;
            key.time = std::max(k.value("t", 0.0f), 0.0f);
            const std::string ease = k.value("ease", std::string("smooth"));
            key.ease = ease == "linear" ? Linear : (ease == "hold" ? Hold : Smooth);
            if (const auto v = k.find("v"); v != k.end()) key.raw = *v;
            if (t.kind == Value) {
                Shape shape = shapeOf(t.component, t.field, key.raw);
                if (shape == Step && key.raw.is_number()) shape = Number;
                if (shape == Number) key.value.x = key.raw.get<float>();
                if (shape == Vector || shape == Turn) {
                    for (std::size_t i = 0; i < std::min<std::size_t>(key.raw.size(), 4); ++i) (&key.value.x)[i] = key.raw[i].is_number() ? key.raw[i].get<float>() : 0.0f;
                }
                t.shape = shape;
            } else if (t.kind == Camera) {
                key.camera = sequenceTarget(scene, owner, k);
                key.extra = std::max(k.value("blend", 0.0f), 0.0f);
            } else if (t.kind == Sound) {
                key.extra = k.value("volume", 1.0f);
            } else if (t.kind == Text) {
                key.extra = std::max(k.value("length", 3.0f), 0.0f);
            }
            t.keys.push_back(std::move(key));
        }
        std::stable_sort(t.keys.begin(), t.keys.end(), [](const Key& a, const Key& b) { return a.time < b.time; });
        if (t.shape == Turn) {
            // The short way around between every two keys.
            for (std::size_t i = 1; i < t.keys.size(); ++i) {
                const Vec4& p = t.keys[i - 1].value;
                Vec4& q = t.keys[i].value;
                if (p.x * q.x + p.y * q.y + p.z * q.z + p.w * q.w < 0) q = Vec4{-q.x, -q.y, -q.z, -q.w};
            }
        }
        // Choices are saved as numbers when they have no name, but never blend.
        if (t.kind == Value && t.shape == Number) {
            Json now;
            if (readField(scene, t.target, t.component, t.field, now) && !now.is_number_float()) t.shape = Step;
        }
        if (!t.keys.empty()) out.tracks.push_back(std::move(t));
    }
    return out;
}

Vec4 sampleKeys(const SequenceTracks::Track& track, float time) {
    const std::vector<SequenceTracks::Key>& keys = track.keys;
    const int i = keyAt(keys, time);
    if (i < 0) return keys.front().value;
    const std::size_t k = static_cast<std::size_t>(i);
    const SequenceTracks::Key& a = keys[k];
    if (k + 1 >= keys.size() || a.ease == SequenceTracks::Hold) return a.value;
    const SequenceTracks::Key& b = keys[k + 1];
    const float span = b.time - a.time;
    const float t = span > 0 ? (time - a.time) / span : 1.0f;
    Vec4 out;
    // Through the keys without stopping. Where a value turns back it does not swing past its key.
    const auto slope = [&](std::size_t n, int c) {
        if (n == 0 || n + 1 >= keys.size()) return 0.0f;
        const float in = at(keys[n].value, c) - at(keys[n - 1].value, c);
        const float next = at(keys[n + 1].value, c) - at(keys[n].value, c);
        if (track.shape != SequenceTracks::Turn && in * next <= 0) return 0.0f;
        return (in + next) / std::max(keys[n + 1].time - keys[n - 1].time, 1e-5f);
    };
    for (int c = 0; c < 4; ++c) {
        const float p = at(a.value, c);
        const float q = at(b.value, c);
        float v = p + (q - p) * t;
        if (a.ease == SequenceTracks::Smooth) {
            const float t2 = t * t;
            const float t3 = t2 * t;
            v = (2 * t3 - 3 * t2 + 1) * p + (t3 - 2 * t2 + t) * span * slope(k, c) + (3 * t2 - 2 * t3) * q + (t3 - t2) * span * slope(k + 1, c);
        }
        (&out.x)[c] = v;
    }
    if (track.shape == SequenceTracks::Turn) {
        const Quat q = normalized(Quat{out.x, out.y, out.z, out.w});
        out = Vec4{q.x, q.y, q.z, q.w};
    }
    return out;
}

Json sampleJson(const SequenceTracks::Track& track, float time) {
    if (track.shape == SequenceTracks::Step) return track.keys[static_cast<std::size_t>(std::max(keyAt(track.keys, time), 0))].raw;
    const Vec4 v = sampleKeys(track, time);
    if (track.shape == SequenceTracks::Number) return v.x;
    Json out = Json::array();
    for (std::size_t i = 0; i < track.keys.front().raw.size(); ++i) out.push_back(at(v, static_cast<int>(i)));
    return out;
}

Shot sampleShot(const SequenceTracks::Track& track, float time) {
    Shot s;
    const int i = keyAt(track.keys, time);
    if (i < 0) return s;
    const SequenceTracks::Key& k = track.keys[static_cast<std::size_t>(i)];
    s.active = true;
    s.camera = k.camera;
    s.from = i > 0 ? track.keys[static_cast<std::size_t>(i - 1)].camera : kNoEntity;
    if (k.extra > 0) {
        const float t = std::clamp((time - k.time) / k.extra, 0.0f, 1.0f);
        s.mix = t * t * (3 - 2 * t);
    }
    return s;
}

void SequenceSystem::clear() {
    running_.clear();
    shot = Shot{};
    subtitles.clear();
    events.clear();
    ended.clear();
}

void SequenceSystem::start(Scene& scene) {
    clear();
    Pool<Sequence>& pool = scene.pool<Sequence>();
    for (std::size_t i = 0; i < pool.size(); ++i) {
        pool.data()[i].playing = false;
        if (pool.data()[i].playOnStart && scene.activeInHierarchy(pool.entities()[i])) play(scene, pool.entities()[i]);
    }
}

void SequenceSystem::play(Scene& scene, Entity e, float from) {
    Sequence* s = scene.get<Sequence>(e);
    if (s == nullptr) return;
    if (const auto old = running_.find(e); old != running_.end()) end(scene, e, old->second);
    s->playing = true;
    s->time = std::clamp(from, 0.0f, s->length);
    s->fresh = true;
    running_[e] = Running{SequenceTracks::read(scene, e), {}};
}

void SequenceSystem::end(Scene& scene, Entity e, Running& r) {
    for (const auto& [target, graph] : r.graphs) {
        if (Animator* a = scene.valid(target) ? scene.get<Animator>(target) : nullptr) a->graph = graph;
    }
    if (Sequence* s = scene.valid(e) ? scene.get<Sequence>(e) : nullptr) s->playing = false;
}

void SequenceSystem::stop(Scene& scene, AssetLibrary& assets, AudioEngine* audio, Entity e, bool finish) {
    const auto it = running_.find(e);
    if (it == running_.end()) return;
    Sequence* s = scene.valid(e) ? scene.get<Sequence>(e) : nullptr;
    if (s != nullptr && finish) {
        step(scene, assets, nullptr, e, *s, it->second, s->fresh ? -1.0f : s->time, s->length);  // Without a burst of sounds.
        s->time = s->length;
        ended.push_back(e);
    }
    (void)audio;
    shot = Shot{};
    subtitles.clear();
    end(scene, e, it->second);
    running_.erase(it);
}

// Everything that happens after from and up to to.
void SequenceSystem::step(Scene& scene, AssetLibrary& assets, AudioEngine* audio, Entity e, Sequence& s, Running& r, float from, float to) {
    for (const SequenceTracks::Track& t : r.tracks.tracks) {
        const auto passed = [&](auto&& fn) {
            for (const SequenceTracks::Key& k : t.keys) {
                if (k.time > from && k.time <= to) fn(k);
            }
        };
        switch (t.kind) {
            case SequenceTracks::Value: {
                const std::size_t k = static_cast<std::size_t>(std::max(keyAt(t.keys, to), 0));
                set(scene, t.target, t.component, t.field, t.shape, t.shape == SequenceTracks::Step ? Vec4{} : sampleKeys(t, to), t.keys[k].raw);
                break;
            }
            case SequenceTracks::Camera:
                if (const Shot now = sampleShot(t, to); now.active) shot = now;
                break;
            case SequenceTracks::Event:
                passed([&](const SequenceTracks::Key& k) {
                    if (k.raw.is_string()) events.emplace_back(e, k.raw.get<std::string>());
                });
                break;
            case SequenceTracks::Sound:
                passed([&](const SequenceTracks::Key& k) {
                    if (audio != nullptr && k.raw.is_string() && !k.raw.get_ref<const std::string&>().empty()) audio->play(k.raw.get<std::string>(), PlaySound{.volume = k.extra});
                });
                break;
            case SequenceTracks::Text: {
                const int k = keyAt(t.keys, to);
                if (k >= 0 && t.keys[static_cast<std::size_t>(k)].raw.is_string() && to < t.keys[static_cast<std::size_t>(k)].time + t.keys[static_cast<std::size_t>(k)].extra) subtitles.push_back(t.keys[static_cast<std::size_t>(k)].raw.get<std::string>());
                break;
            }
            case SequenceTracks::Clip:
                passed([&](const SequenceTracks::Key& k) {
                    Animator* a = scene.valid(t.target) ? scene.get<Animator>(t.target) : nullptr;
                    const Rig* rig = a != nullptr ? assets.rig(a->rig) : nullptr;
                    if (rig == nullptr || !k.raw.is_string()) return;
                    if (!a->graph.empty()) {
                        r.graphs.emplace_back(t.target, a->graph);
                        a->graph.clear();
                    }
                    const std::string clip = k.raw.get<std::string>();
                    if (rig->findClip(clip) < 0) {
                        ORANGE_WARN("%s: '%s' has no clip '%s'", scene.info(e).name.c_str(), a->rig.c_str(), clip.c_str());
                        return;
                    }
                    if (a->clip == clip) a->time = 0;
                    a->clip = clip;
                    a->playing = true;
                    a->finished = false;
                });
                break;
        }
    }
    (void)s;
}

void SequenceSystem::advance(Scene& scene, AssetLibrary& assets, AudioEngine* audio, float dt) {
    subtitles.clear();
    shot = Shot{};
    if (running_.empty()) return;
    std::erase_if(running_, [&](const auto& item) { return !scene.valid(item.first) || scene.get<Sequence>(item.first) == nullptr; });
    const std::vector<Entity> order = scene.pool<Sequence>().entities();  // Not the order of the map, which may differ between runs.
    for (const Entity e : order) {
        const auto it = running_.find(e);
        if (it == running_.end() || !scene.activeInHierarchy(e)) continue;
        Sequence& s = *scene.get<Sequence>(e);
        const float length = std::max(s.length, 0.01f);
        // The first tick shows the first frame.
        float from = s.time;
        float to = s.time + dt * std::max(s.speed, 0.0f);
        if (s.fresh) {
            to = s.time;
            from = s.time - 1e-4f;
            s.fresh = false;
        }
        if (to < length) {
            step(scene, assets, audio, e, s, it->second, from, to);
            s.time = to;
            continue;
        }
        step(scene, assets, audio, e, s, it->second, from, length);
        if (s.loop) {
            s.time = std::fmod(to, length);
            step(scene, assets, audio, e, s, it->second, -1e-4f, s.time);
            continue;
        }
        s.time = length;
        ended.push_back(e);
        shot = Shot{};
        subtitles.clear();
        Running done = std::move(it->second);
        running_.erase(it);
        end(scene, e, done);
    }
}

}  // namespace orange
