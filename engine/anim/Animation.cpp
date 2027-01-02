#include "engine/anim/Animation.h"
#include "engine/anim/Limbs.h"
#include "engine/anim/Ragdoll.h"

#include <cgltf.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "engine/assets/AssetLibrary.h"
#include "engine/core/CpuProfiler.h"
#include "engine/core/Jobs.h"
#include "engine/core/Log.h"
#include "engine/core/Calc.h"

namespace orange {
namespace {

Quat blendRotation(const Quat& a, Quat b, float t) {
    if (a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0) b = Quat{-b.x, -b.y, -b.z, -b.w};
    return normalized(Quat{mathLerp(a.x, b.x, t), mathLerp(a.y, b.y, t), mathLerp(a.z, b.z, t), mathLerp(a.w, b.w, t)});
}

}  // namespace

BonePose blendPose(const BonePose& a, const BonePose& b, float t) {
    return BonePose{mathLerp(a.position, b.position, t), blendRotation(a.rotation, b.rotation, t), mathLerp(a.scale, b.scale, t)};
}

namespace {

BonePose sampleTrack(const AnimationClip::Track& track, float time) {
    const float at = std::max(time, 0.0f) * AnimationClip::kRate;
    const std::size_t last = track.keys.size() - 1;
    const std::size_t i = std::min(static_cast<std::size_t>(at), last);
    return blendPose(track.keys[i], track.keys[std::min(i + 1, last)], std::clamp(at - static_cast<float>(i), 0.0f, 1.0f));
}

// Evaluates one glTF channel, including step and cubic spline interpolation.
void sampleChannel(const cgltf_animation_sampler& s, float time, float* out, cgltf_size width) {
    const cgltf_accessor& in = *s.input;
    const cgltf_size n = in.count;
    const bool cubic = s.interpolation == cgltf_interpolation_type_cubic_spline;
    const auto value = [&](cgltf_size key, cgltf_size part, float* v) { cgltf_accessor_read_float(s.output, cubic ? key * 3 + part : key, v, width); };
    const auto timeOf = [&](cgltf_size key) {
        float t = 0;
        cgltf_accessor_read_float(&in, key, &t, 1);
        return t;
    };
    cgltf_size lo = 0;
    cgltf_size hi = n;
    while (hi - lo > 1) {
        const cgltf_size mid = (lo + hi) / 2;
        if (timeOf(mid) <= time) lo = mid;
        else hi = mid;
    }
    const float t0 = timeOf(lo);
    if (lo + 1 >= n || time <= t0 || s.interpolation == cgltf_interpolation_type_step) {
        value(lo, 1, out);
        return;
    }
    const float span = std::max(timeOf(lo + 1) - t0, 1e-6f);
    const float t = std::clamp((time - t0) / span, 0.0f, 1.0f);
    float a[4] = {};
    float b[4] = {};
    value(lo, 1, a);
    value(lo + 1, 1, b);
    if (cubic) {
        float ta[4] = {};
        float tb[4] = {};
        value(lo, 2, ta);
        value(lo + 1, 0, tb);
        const float t2 = t * t;
        const float t3 = t2 * t;
        for (cgltf_size i = 0; i < width; ++i) out[i] = (2 * t3 - 3 * t2 + 1) * a[i] + (t3 - 2 * t2 + t) * span * ta[i] + (3 * t2 - 2 * t3) * b[i] + (t3 - t2) * span * tb[i];
        return;
    }
    if (width == 4) {
        const Quat q = blendRotation(Quat{a[0], a[1], a[2], a[3]}, Quat{b[0], b[1], b[2], b[3]}, t);
        out[0] = q.x;
        out[1] = q.y;
        out[2] = q.z;
        out[3] = q.w;
        return;
    }
    for (cgltf_size i = 0; i < width; ++i) out[i] = mathLerp(a[i], b[i], t);
}

}  // namespace

int Rig::findNode(const std::string& node) const {
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].name == node) return static_cast<int>(i);
    }
    return -1;
}

int Rig::findClip(const std::string& clip) const {
    for (std::size_t i = 0; i < clips.size(); ++i) {
        if (clips[i].name == clip) return static_cast<int>(i);
    }
    return -1;
}

void Rig::sample(int clip, float time, std::vector<BonePose>& pose) const {
    pose.resize(nodes.size());
    for (std::size_t i = 0; i < nodes.size(); ++i) pose[i] = nodes[i].rest;
    if (clip < 0 || clip >= static_cast<int>(clips.size())) return;
    for (const AnimationClip::Track& track : clips[static_cast<std::size_t>(clip)].tracks) pose[static_cast<std::size_t>(track.node)] = sampleTrack(track, time);
}

void Rig::place(const std::vector<BonePose>& pose, std::vector<Mat4>& out) const {
    out.resize(nodes.size());
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const Mat4 m = composeTransform(pose[i].position, pose[i].rotation, pose[i].scale);
        out[i] = nodes[i].parent >= 0 ? out[static_cast<std::size_t>(nodes[i].parent)] * m : m;
    }
}

void Rig::pose(int clip, float time, int fromClip, float fromTime, float blend, std::vector<Mat4>& out) const {
    thread_local std::vector<BonePose> local;
    thread_local std::vector<BonePose> other;
    sample(clip, time, local);
    if (blend < 1) {
        sample(fromClip, fromTime, other);
        for (std::size_t i = 0; i < nodes.size(); ++i) local[i] = blendPose(other[i], local[i], blend);
    }
    place(local, out);
}

const AnimationSystem::Binding& AnimationSystem::bind(const AnimGraph& graph, const Rig& rig) {
    Binding& b = bindings_[{&graph, &rig}];
    if (b.version == graph.version && b.rig == rig.version) return b;
    const bool fresh = b.version == 0;  // Do not repeat warnings while the graph is being edited.
    b.version = graph.version;
    b.rig = rig.version;
    b.clips.clear();
    b.bones.clear();
    for (const AnimGraph::Layer& l : graph.layers) {
        std::vector<std::vector<int>>& states = b.clips.emplace_back();
        for (const AnimGraph::State& s : l.states) {
            std::vector<int>& clips = states.emplace_back();
            for (const AnimGraph::Motion& m : s.motions) {
                clips.push_back(rig.findClip(m.clip));
                if (clips.back() < 0 && fresh) ORANGE_WARN("Animation state %s: %s has no clip '%s'", s.name.c_str(), rig.name.c_str(), m.clip.c_str());
            }
        }
        std::vector<bool>& bones = b.bones.emplace_back();
        if (l.bone.empty()) continue;
        const int top = rig.findNode(l.bone);
        if (top < 0 && fresh) ORANGE_WARN("Animation layer %s: %s has no bone '%s'", l.name.c_str(), rig.name.c_str(), l.bone.c_str());
        bones.assign(rig.nodes.size(), false);
        for (std::size_t i = 0; i < rig.nodes.size(); ++i) bones[i] = static_cast<int>(i) == top || (rig.nodes[i].parent >= 0 && bones[static_cast<std::size_t>(rig.nodes[i].parent)]);
    }
    return b;
}

void AnimationSystem::prepare(const AnimGraph& graph, AnimPlayback& p) {
    if (p.version == graph.version) return;
    p.version = graph.version;
    if (p.values.size() != graph.parameters.size()) {
        p.values.clear();
        for (const AnimGraph::Parameter& v : graph.parameters) p.values.push_back(v.trigger ? 0.0f : v.value);
        p.eased = p.values;
    }
    p.layers.resize(graph.layers.size());
    for (std::size_t i = 0; i < p.layers.size(); ++i) {
        AnimPlayback::Layer& l = p.layers[i];
        const int count = static_cast<int>(graph.layers[i].states.size());
        if (l.state < 0 || l.state >= count || l.previous >= count) {
            l = AnimPlayback::Layer{};
            l.state = count > 0 ? graph.layers[i].startIndex : -1;
        }
    }
}

bool AnimationSystem::setParameter(AssetLibrary& assets, Animator& a, const std::string& name, float value) {
    const AnimGraph* graph = assets.animGraph(a.graph);
    const int i = graph != nullptr ? graph->findParameter(name) : -1;
    if (i < 0) return false;
    prepare(*graph, a.playback);
    a.playback.values[static_cast<std::size_t>(i)] = value;
    return true;
}

namespace {

// The two motions around the blend parameter, and how far it is from the first to the second.
struct Mix {
    std::size_t a = 0;
    std::size_t b = 0;
    float t = 0;
};

Mix mixOf(const AnimGraph::State& s, const AnimPlayback& p) {
    Mix m;
    if (s.motions.size() < 2 || s.blendIndex < 0) return m;
    const float value = p.eased[static_cast<std::size_t>(s.blendIndex)];
    while (m.b + 1 < s.motions.size() && s.motions[m.b].at < value) ++m.b;
    m.a = m.b > 0 ? m.b - 1 : 0;
    const float span = s.motions[m.b].at - s.motions[m.a].at;
    m.t = span > 1e-6f ? std::clamp((value - s.motions[m.a].at) / span, 0.0f, 1.0f) : 1.0f;
    return m;
}

float speedOf(const AnimGraph::State& s, const AnimPlayback& p) { return s.speed * (s.speedIndex >= 0 ? p.values[static_cast<std::size_t>(s.speedIndex)] : 1.0f); }

float smooth(float t) { return t * t * (3 - 2 * t); }

float clipLength(const Rig& rig, int clip) { return clip >= 0 ? std::max(rig.clips[static_cast<std::size_t>(clip)].duration, 1e-3f) : 1.0f; }

}  // namespace

float AnimationSystem::lengthOf(const AnimGraph::State& state, const std::vector<int>& clips, const AnimPlayback& p, const Rig& rig) {
    if (clips.empty()) return 1;
    const Mix m = mixOf(state, p);
    return mathLerp(clipLength(rig, clips[m.a]), clipLength(rig, clips[m.b]), m.t);
}

bool AnimationSystem::poseState(const AnimGraph::State& state, const std::vector<int>& clips, const AnimPlayback& p, float phase, const Rig& rig, std::vector<BonePose>& out) {
    if (clips.empty()) return false;
    phase = state.loop ? phase - std::floor(phase) : std::clamp(phase, 0.0f, 1.0f);
    const Mix m = mixOf(state, p);
    const std::size_t only = m.t >= 1 ? m.b : m.a;
    rig.sample(clips[only], phase * clipLength(rig, clips[only]), out);
    if (m.t <= 0 || m.t >= 1) return true;
    thread_local std::vector<BonePose> other;
    rig.sample(clips[m.b], phase * clipLength(rig, clips[m.b]), other);
    for (std::size_t i = 0; i < out.size(); ++i) out[i] = blendPose(out[i], other[i], m.t);
    return true;
}

float AnimationSystem::poseLayer(const AnimGraph& graph, const Binding& b, const Rig& rig, const AnimPlayback& p, std::size_t layer, float lag, std::vector<BonePose>& out) const {
    const AnimGraph::Layer& l = graph.layers[layer];
    const AnimPlayback::Layer& now = p.layers[layer];
    if (now.state < 0) return 0;
    const auto state = [&](int index, float phase, std::vector<BonePose>& pose) {
        const AnimGraph::State& s = l.states[static_cast<std::size_t>(index)];
        const std::vector<int>& clips = b.clips[layer][static_cast<std::size_t>(index)];
        return poseState(s, clips, p, phase - lag * speedOf(s, p) / lengthOf(s, clips, p, rig), rig, pose);
    };
    const float weight = state(now.state, now.phase, out) ? 1.0f : 0.0f;
    if (now.blend >= 1) return weight;
    thread_local std::vector<BonePose> from;
    float fromWeight = now.frozenWeight;
    const std::vector<BonePose>* source = &now.frozen;
    if (now.frozen.empty()) {
        fromWeight = now.previous >= 0 && state(now.previous, now.previousPhase, from) ? 1.0f : 0.0f;
        source = &from;
    }
    const float t = smooth(now.blend);
    if (fromWeight > 0) {
        if (weight > 0) {
            for (std::size_t i = 0; i < out.size(); ++i) out[i] = blendPose((*source)[i], out[i], t);
        } else {
            out = *source;
        }
    }
    return mathLerp(fromWeight, weight, t);
}

void AnimationSystem::advanceGraph(Entity e, Animator& a, const AnimGraph& graph, const Rig& rig, float dt) {
    AnimPlayback& p = a.playback;
    prepare(graph, p);
    const Binding& b = bind(graph, rig);
    if (!a.playing) return;
    const float follow = 1 - calc::exp(-dt / 0.07f);
    for (std::size_t i = 0; i < p.values.size(); ++i) p.eased[i] += (p.values[i] - p.eased[i]) * follow;
    dt *= a.speed;
    thread_local std::vector<std::size_t> used;
    used.clear();
    for (std::size_t li = 0; li < graph.layers.size(); ++li) {
        const AnimGraph::Layer& l = graph.layers[li];
        AnimPlayback::Layer& now = p.layers[li];
        if (now.state < 0) continue;
        const AnimGraph::State& s = l.states[static_cast<std::size_t>(now.state)];
        const float before = now.phase;
        const float next = before + dt * speedOf(s, p) / lengthOf(s, b.clips[li][static_cast<std::size_t>(now.state)], p, rig);
        // A looping state passes a phase once per round, including the one it wraps into.
        const auto passed = [&](float phase) { return (before <= phase && phase < next) || (s.loop && before <= phase + 1 && phase + 1 < next); };
        for (const AnimGraph::Event& event : s.events) {
            if (passed(event.phase) || (!s.loop && event.phase >= 1 && before < 1 && next >= 1)) events_.emplace_back(e, event.name);
        }
        now.finished = !s.loop && next >= 1;
        now.phase = s.loop ? next - std::floor(next) : std::clamp(next, 0.0f, 1.0f);
        if (now.blend < 1) {
            if (now.previous >= 0 && now.frozen.empty()) {
                const AnimGraph::State& old = l.states[static_cast<std::size_t>(now.previous)];
                now.previousPhase += dt * speedOf(old, p) / lengthOf(old, b.clips[li][static_cast<std::size_t>(now.previous)], p, rig);
                now.previousPhase = old.loop ? now.previousPhase - std::floor(now.previousPhase) : std::clamp(now.previousPhase, 0.0f, 1.0f);
            }
            now.blend = std::min(1.0f, now.blend + std::abs(dt) / std::max(now.fade, 1e-3f));
            if (now.blend >= 1) now.frozen.clear();
        }
        for (const AnimGraph::Transition& t : l.transitions) {
            if (t.toIndex < 0 || t.toIndex == now.state || (t.fromIndex != now.state && !t.from.empty())) continue;
            if (t.after >= 0 && !(s.loop ? passed(std::min(t.after, 0.9999f)) : now.phase >= std::min(t.after, 1.0f))) continue;
            const auto holds = [&](const AnimGraph::Condition& c) {
                if (c.index < 0) return false;
                const float v = p.values[static_cast<std::size_t>(c.index)];
                return c.op == AnimGraph::Condition::On ? v != 0 : (c.op == AnimGraph::Condition::Off ? v == 0 : (c.op == AnimGraph::Condition::Above ? v > c.value : v < c.value));
            };
            if (!std::all_of(t.conditions.begin(), t.conditions.end(), holds)) continue;
            for (const AnimGraph::Condition& c : t.conditions) {
                if (c.op == AnimGraph::Condition::On && graph.parameters[static_cast<std::size_t>(c.index)].trigger) used.push_back(static_cast<std::size_t>(c.index));
            }
            if (now.blend < 1 && t.fade > 0) {
                // Changing its mind halfway: fade from the pose it is in, so that nothing jumps.
                std::vector<BonePose> pose;
                const float weight = poseLayer(graph, b, rig, p, li, 0, pose);
                now.frozen = std::move(pose);
                now.frozenWeight = weight;
            } else {
                now.frozen.clear();
            }
            now.previous = now.state;
            now.previousPhase = now.phase;
            now.state = t.toIndex;
            now.phase = t.sync ? now.phase : 0.0f;
            now.fade = t.fade;
            now.blend = t.fade > 0 ? 0.0f : 1.0f;
            now.finished = false;
            break;
        }
    }
    for (const std::size_t i : used) p.values[i] = 0;
    a.finished = !p.layers.empty() && p.layers[0].finished;
}

void AnimationSystem::pose(Scene& scene, AssetLibrary& assets, Entity e, const Rig& rig, float lag, bool shown, std::vector<Mat4>& out) {
    if (!held.empty()) {
        if (const auto it = held.find(e); it != held.end() && it->second.size() == rig.nodes.size()) {
            rig.place(it->second, out);
            return;
        }
    }
    posePlain(assets, *scene.get<Animator>(e), rig, lag, out);
    if (limbs != nullptr) limbs->apply(scene, rig, e, lag, shown, out);
    if (ragdolls != nullptr) ragdolls->apply(scene, rig, e, shown, out);
}

void AnimationSystem::plainPose(Scene& scene, AssetLibrary& assets, Entity animator, std::vector<Mat4>& out) {
    const Animator* a = scene.get<Animator>(animator);
    const Rig* rig = a != nullptr ? assets.rig(a->rig) : nullptr;
    if (rig != nullptr) posePlain(assets, *a, *rig, 0, out);
}

void AnimationSystem::poseOf(Scene& scene, AssetLibrary& assets, Entity animator, float lag, std::vector<Mat4>& out) {
    const Rig* rig = assets.rig(scene.get<Animator>(animator)->rig);
    if (rig != nullptr) pose(scene, assets, animator, *rig, lag, false, out);
}

void AnimationSystem::posePlain(AssetLibrary& assets, const Animator& a, const Rig& rig, float lag, std::vector<Mat4>& out) {
    if (!a.playing) lag = 0;
    lag *= a.speed;
    const AnimGraph* graph = assets.animGraph(a.graph);
    if (graph == nullptr || a.playback.version != graph->version) {
        rig.pose(a.current, std::max(a.time - lag, 0.0f), a.previous, std::max(a.previousTime - lag, 0.0f), a.blend, out);
        return;
    }
    const Binding& b = bind(*graph, rig);
    thread_local std::vector<BonePose> body;
    thread_local std::vector<BonePose> part;
    rig.sample(-1, 0, body);
    for (std::size_t li = 0; li < graph->layers.size(); ++li) {
        const float weight = std::clamp(poseLayer(*graph, b, rig, a.playback, li, lag, part) * graph->layers[li].weight, 0.0f, 1.0f);
        if (weight <= 0) continue;
        const std::vector<bool>& bones = b.bones[li];
        for (std::size_t i = 0; i < body.size(); ++i) {
            if (!bones.empty() && !bones[i]) continue;
            body[i] = weight >= 1 ? part[i] : blendPose(body[i], part[i], weight);
        }
    }
    rig.place(body, out);
}

Entity AnimationSystem::animatorOf(Scene& scene, Entity e) {
    for (Entity p = e; scene.valid(p); p = scene.transform(p).parent) {
        if (scene.get<Animator>(p) != nullptr) return p;
    }
    return kNoEntity;
}

void AnimationSystem::advance(Scene& scene, AssetLibrary& assets, float dt) {
    events_.clear();
    Pool<Animator>& pool = scene.pool<Animator>();
    if (pool.size() == 0) return;
    ORANGE_PROFILE("animation");
    for (std::size_t i = 0; i < pool.size(); ++i) {
        Animator& a = pool.data()[i];
        const Rig* rig = assets.rig(a.rig);
        if (rig == nullptr || rig->clips.empty()) continue;
        if (const AnimGraph* graph = assets.animGraph(a.graph); graph != nullptr) {
            advanceGraph(pool.entities()[i], a, *graph, *rig, dt);
            continue;
        }
        if (a.current < 0 || a.current >= static_cast<int>(rig->clips.size()) || rig->clips[static_cast<std::size_t>(a.current)].name != a.clip) {
            const int next = rig->findClip(a.clip);
            const int wanted = next >= 0 ? next : 0;
            if (a.current != wanted) {
                if (a.current >= 0) {  // Fade from wherever the old clip is right now.
                    a.previous = a.current;
                    a.previousTime = a.time;
                    a.blend = a.fade > 0 ? 0.0f : 1.0f;
                }
                a.current = wanted;
                a.time = 0;
                a.finished = false;
            }
        }
        const auto step = [&](int clip, float& time, bool loop) {
            const float length = std::max(rig->clips[static_cast<std::size_t>(clip)].duration, 1e-3f);
            time += dt * a.speed;
            if (loop) {
                time = std::fmod(time, length);
                if (time < 0) time += length;
                return false;
            }
            const bool end = time >= length || time < 0;
            time = std::clamp(time, 0.0f, length);
            return end;
        };
        if (!a.playing) continue;
        a.finished = step(a.current, a.time, a.loop);
        if (a.blend < 1) {
            if (a.previous >= 0 && a.previous < static_cast<int>(rig->clips.size())) step(a.previous, a.previousTime, true);
            a.blend = std::min(1.0f, a.blend + dt / std::max(a.fade, 1e-3f));
        }
    }

    // Things held in a hand follow the bone.
    Pool<BoneAttachment>& attachments = scene.pool<BoneAttachment>();
    if (attachments.size() == 0) return;
    std::unordered_map<Entity, std::vector<Mat4>> poses;
    for (std::size_t i = 0; i < attachments.size(); ++i) {
        const Entity e = attachments.entities()[i];
        const Entity parent = scene.transform(e).parent;
        if (!scene.valid(parent)) continue;
        const Animator* a = scene.get<Animator>(parent);
        const Rig* rig = a != nullptr ? assets.rig(a->rig) : nullptr;
        if (rig == nullptr) continue;
        BoneAttachment& b = attachments.data()[i];
        if (b.node < 0 || b.node >= static_cast<int>(rig->nodes.size()) || rig->nodes[static_cast<std::size_t>(b.node)].name != b.bone) b.node = rig->findNode(b.bone);
        if (b.node < 0) continue;
        auto [it, fresh] = poses.try_emplace(parent);
        if (fresh) pose(scene, assets, parent, *rig, 0, false, it->second);
        Transform& t = scene.transform(e);
        decomposeTransform(it->second[static_cast<std::size_t>(b.node)], t.position, t.rotation, t.scale);
        scene.markDirty(e);
    }
}

void AnimationSystem::prepareGraphs(Scene& scene, AssetLibrary& assets) {
    for (const Animator& a : scene.pool<Animator>().data()) {
        const Rig* rig = assets.rig(a.rig);
        const AnimGraph* graph = assets.animGraph(a.graph);
        if (rig != nullptr && graph != nullptr) bind(*graph, *rig);
    }
}

void AnimationSystem::buildPalettes(Scene& scene, AssetLibrary& assets, const Vec3& eye, float lag) {
    Pool<Animator>& pool = scene.pool<Animator>();
    posesBuilt_ = 0;
    ++frame_;
    if (pool.size() == 0) {
        if (!slots_.empty()) {
            slots_.clear();
            palettes_.clear();
            shaped_.clear();
            joints_ = 0;
            ++layout_;
        }
        buildShapes(scene, assets);
        return;
    }
    ORANGE_PROFILE("skinning palettes");
    // Offsets stay put until an animator appears, disappears or changes its rig.
    bool moved = slots_.size() != pool.size();
    for (std::size_t i = 0; i < pool.size() && !moved; ++i) {
        const Rig* rig = assets.rig(pool.data()[i].rig);
        const auto it = slots_.find(pool.entities()[i]);
        moved = it == slots_.end() || it->second.count != (rig != nullptr ? rig->joints.size() : 0);
    }
    if (moved) {
        slots_.clear();
        std::uint32_t offset = 0;
        for (std::size_t i = 0; i < pool.size(); ++i) {
            const Rig* rig = assets.rig(pool.data()[i].rig);
            Slot s;
            s.offset = offset;
            s.count = rig != nullptr ? static_cast<std::uint32_t>(rig->joints.size()) : 0;
            offset += s.count;
            slots_[pool.entities()[i]] = s;
        }
        joints_ = offset;
        shaped_.clear();
        palettes_.assign(offset, PaletteMatrix{{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}});
        ++layout_;
    }
    prepareGraphs(scene, assets);
    struct Due {
        Entity e;
        const Rig* rig;
        std::uint32_t offset, count;
        std::vector<Vec3>* shapes;
    };
    std::vector<Due> due;
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Animator& a = pool.data()[i];
        const Entity e = pool.entities()[i];
        Slot& slot = slots_[e];
        const Rig* rig = assets.rig(a.rig);
        if (rig == nullptr || (slot.count == 0 && rig->shapes.empty())) continue;
        const Mat4& m = scene.transform(e).display;
        // Small on screen means a slower update is invisible: every second frame past 25 m, every fourth past 50 m.
        const float d2 = distanceSquared(eye, Vec3{m.m[3][0], m.m[3][1], m.m[3][2]});
        const std::uint64_t interval = d2 < 25.0f * 25.0f ? 1 : (d2 < 50.0f * 50.0f ? 2 : 4);
        if (slot.stamp != 0 && (frame_ + i) % interval != 0) continue;
        if (!scene.activeInHierarchy(e)) continue;
        slot.stamp = frame_;
        ++posesBuilt_;
        due.push_back({e, rig, slot.offset, slot.count, &slot.shapes});
    }
    Jobs::inPieces(due.size(), 4, [&](std::size_t n) {
        thread_local std::vector<Mat4> nodes;
        const Due& d = due[n];
        pose(scene, assets, d.e, *d.rig, lag, true, nodes);
        for (std::uint32_t j = 0; j < d.count; ++j) {
            const Rig::Joint& joint = d.rig->joints[j];
            const Mat4 p = nodes[static_cast<std::size_t>(joint.node)] * joint.inverseBind;
            float* rows = palettes_[d.offset + j].rows;
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 4; ++c) rows[r * 4 + c] = p.m[c][r];
            }
        }
        if (d.rig->shapes.empty()) return;
        const std::size_t first = static_cast<std::size_t>(d.rig->shapes[0].first);
        d.shapes->resize(nodes.size() - first);
        for (std::size_t i = first; i < nodes.size(); ++i) (*d.shapes)[i - first] = Vec3{nodes[i].m[3][0], nodes[i].m[3][1], nodes[i].m[3][2]};
    });
    buildShapes(scene, assets);
}

void AnimationSystem::buildShapes(Scene& scene, AssetLibrary& assets) {
    const Pool<ShapeKeys>& pool = scene.pool<ShapeKeys>();
    if (pool.size() == 0 && shaped_.empty()) return;
    std::vector<Shaped> now;
    const auto add = [&](Entity mesh, Entity keys) {
        const MeshRenderer* r = scene.get<MeshRenderer>(mesh);
        if (r == nullptr || assets.meshes()[static_cast<std::size_t>(assets.mesh(r->mesh))].shapes.names.empty()) return;
        now.push_back({mesh, animatorOf(scene, mesh), keys});
    };
    for (const Entity e : pool.entities()) {
        add(e, e);
        for (const Entity part : scene.transform(e).children) {
            if (scene.get<ShapeKeys>(part) == nullptr) add(part, e);
        }
    }
    const auto same = [](const Shaped& a, const Shaped& b) { return a.mesh == b.mesh && a.animator == b.animator && a.keys == b.keys; };
    if (!std::equal(now.begin(), now.end(), shaped_.begin(), shaped_.end(), same)) {
        shaped_ = now;
        shapedOffsets_.clear();
        for (std::size_t i = 0; i < now.size(); ++i) shapedOffsets_[now[i].mesh] = joints_ + static_cast<std::uint32_t>(i) * kShapeBlock;
        palettes_.resize(joints_ + now.size() * kShapeBlock);
        ++layout_;
    }
    for (std::size_t i = 0; i < shaped_.size(); ++i) {
        const Shaped& s = shaped_[i];
        const MeshAsset& mesh = assets.meshes()[static_cast<std::size_t>(assets.mesh(scene.get<MeshRenderer>(s.mesh)->mesh))];
        const MeshShapes& keys = mesh.shapes;
        const ShapeKeys& own = *scene.get<ShapeKeys>(s.keys);
        const auto slot = slots_.find(s.animator);
        const Rig* rig = slot != slots_.end() ? assets.rig(scene.get<Animator>(s.animator)->rig) : nullptr;
        const Rig::Shapes* moving = nullptr;
        if (rig != nullptr && scene.get<MeshRenderer>(s.mesh)->mesh.starts_with(rig->name + "#")) {
            for (const Rig::Shapes& m : rig->shapes) moving = m.mesh == keys.source ? &m : moving;
        }
        thread_local std::vector<std::pair<float, std::size_t>> used;
        used.clear();
        for (std::size_t k = 0; k < keys.names.size(); ++k) {
            const auto it = std::find_if(own.values.begin(), own.values.end(), [&](const auto& v) { return v.first == keys.names[k]; });
            float share = it != own.values.end() ? it->second : keys.rest[k];
            if (moving != nullptr && static_cast<int>(k) < moving->count) {
                const std::size_t node = static_cast<std::size_t>(moving->first - rig->shapes[0].first) + k / 3;
                if (node < slot->second.shapes.size()) share += (&slot->second.shapes[node].x)[k % 3] - keys.rest[k];
            }
            share = std::clamp(share, 0.0f, 1.0f);
            if (share > 0.001f) used.emplace_back(share, k);
        }
        // With more than fit, the smallest are left out.
        if (used.size() > kShapePairs) std::partial_sort(used.begin(), used.begin() + kShapePairs, used.end(), std::greater<>());
        used.resize(std::min(used.size(), kShapePairs));
        float* rows = palettes_[joints_ + i * kShapeBlock].rows;
        rows[0] = static_cast<float>(used.size());
        rows[1] = !mesh.skin.empty() && slot != slots_.end() && slot->second.count > 0 ? static_cast<float>(slot->second.offset + 1) : 0.0f;
        for (std::size_t n = 0; n < used.size(); ++n) {
            rows[2 + n * 2] = static_cast<float>(used[n].second);
            rows[3 + n * 2] = used[n].first;
        }
    }
}

std::uint32_t AnimationSystem::paletteFor(Scene& scene, Entity mesh, bool& shaped) const {
    const auto own = shapedOffsets_.find(mesh);
    shaped = !shaped_.empty() && own != shapedOffsets_.end();
    if (shaped) return own->second + 1;
    const auto it = slots_.find(animatorOf(scene, mesh));
    return it != slots_.end() && it->second.count > 0 ? it->second.offset + 1 : 0;
}

bool AnimationSystem::boneTransform(Scene& scene, AssetLibrary& assets, Entity e, const std::string& bone, Mat4& world) {
    const Animator* a = scene.get<Animator>(e);
    const Rig* rig = a != nullptr ? assets.rig(a->rig) : nullptr;
    const int node = rig != nullptr ? rig->findNode(bone) : -1;
    if (node < 0) return false;
    std::vector<Mat4> nodes;
    scene.updateTransforms();
    pose(scene, assets, e, *rig, 0, false, nodes);
    world = scene.transform(e).world * nodes[static_cast<std::size_t>(node)];
    return true;
}

Rig readRig(const cgltf_data& data, std::vector<int>& nodeIndex, std::vector<int>& jointBase) {
    Rig rig;
    nodeIndex.assign(data.nodes_count, -1);
    const auto indexOf = [&](const cgltf_node* n) { return static_cast<std::size_t>(n - data.nodes); };
    std::vector<bool> direct(data.nodes_count, false);
    for (cgltf_size i = 0; i < data.skins_count; ++i) {
        for (cgltf_size j = 0; j < data.skins[i].joints_count; ++j) direct[indexOf(data.skins[i].joints[j])] = true;
    }
    for (cgltf_size i = 0; i < data.animations_count; ++i) {
        for (cgltf_size c = 0; c < data.animations[i].channels_count; ++c) {
            if (data.animations[i].channels[c].target_node != nullptr && data.animations[i].channels[c].target_path != cgltf_animation_path_type_weights) direct[indexOf(data.animations[i].channels[c].target_node)] = true;
        }
    }
    const auto visit = [&](auto&& self, const cgltf_node& n, int parent) -> void {
        const std::size_t source = indexOf(&n);
        if (nodeIndex[source] >= 0) return;
        Rig::Node node;
        node.name = n.name != nullptr ? n.name : "Node" + std::to_string(source);
        if (rig.findNode(node.name) >= 0) node.name += "." + std::to_string(source);
        node.parent = parent;
        node.moves = direct[source] || (parent >= 0 && rig.nodes[static_cast<std::size_t>(parent)].moves);
        if (n.has_matrix) {
            Mat4 m;
            std::memcpy(&m, n.matrix, sizeof(m));
            decomposeTransform(m, node.rest.position, node.rest.rotation, node.rest.scale);
        } else {
            if (n.has_translation) node.rest.position = Vec3{n.translation[0], n.translation[1], n.translation[2]};
            if (n.has_rotation) node.rest.rotation = Quat{n.rotation[0], n.rotation[1], n.rotation[2], n.rotation[3]};
            if (n.has_scale) node.rest.scale = Vec3{n.scale[0], n.scale[1], n.scale[2]};
        }
        const int id = static_cast<int>(rig.nodes.size());
        nodeIndex[source] = id;
        rig.nodes.push_back(std::move(node));
        for (cgltf_size c = 0; c < n.children_count; ++c) self(self, *n.children[c], id);
    };
    for (cgltf_size i = 0; i < data.nodes_count; ++i) {
        if (data.nodes[i].parent == nullptr) visit(visit, data.nodes[i], -1);
    }

    // Shape keys that move.
    for (cgltf_size i = 0; i < data.animations_count; ++i) {
        for (cgltf_size c = 0; c < data.animations[i].channels_count; ++c) {
            const cgltf_animation_channel& ch = data.animations[i].channels[c];
            if (ch.target_path != cgltf_animation_path_type_weights || ch.target_node == nullptr || ch.target_node->mesh == nullptr || ch.target_node->mesh->primitives_count == 0) continue;
            const cgltf_mesh& mesh = *ch.target_node->mesh;
            const int id = static_cast<int>(&mesh - data.meshes);
            const int count = static_cast<int>(std::min<cgltf_size>(mesh.primitives[0].targets_count, 1000));
            if (count == 0 || std::any_of(rig.shapes.begin(), rig.shapes.end(), [&](const Rig::Shapes& s) { return s.mesh == id; })) continue;
            rig.shapes.push_back({id, static_cast<int>(rig.nodes.size()), count});
            for (int k = 0; k < count; k += 3) {
                Rig::Node node;
                node.name = "shape keys " + std::to_string(id) + "." + std::to_string(k / 3);
                node.shape = true;
                for (int n = k; n < std::min(k + 3, count); ++n) (&node.rest.position.x)[n - k] = static_cast<cgltf_size>(n) < mesh.weights_count ? std::clamp(mesh.weights[n], 0.0f, 1.0f) : 0.0f;
                rig.nodes.push_back(std::move(node));
            }
        }
    }

    for (cgltf_size i = 0; i < data.skins_count; ++i) {
        const cgltf_skin& skin = data.skins[i];
        jointBase.push_back(static_cast<int>(rig.joints.size()));
        for (cgltf_size j = 0; j < skin.joints_count; ++j) {
            Rig::Joint joint;
            joint.node = nodeIndex[indexOf(skin.joints[j])];
            joint.inverseBind = composeTransform(Vec3{}, Quat{}, Vec3{1, 1, 1});
            if (skin.inverse_bind_matrices != nullptr && j < skin.inverse_bind_matrices->count) cgltf_accessor_read_float(skin.inverse_bind_matrices, j, &joint.inverseBind.m[0][0], 16);
            rig.joints.push_back(joint);
        }
    }

    for (cgltf_size i = 0; i < data.animations_count; ++i) {
        const cgltf_animation& source = data.animations[i];
        AnimationClip clip;
        clip.name = source.name != nullptr ? source.name : "Clip " + std::to_string(i);
        if (rig.findClip(clip.name) >= 0) clip.name += " " + std::to_string(i);
        struct Channels {
            const cgltf_animation_sampler* path[3] = {};
        };
        std::vector<Channels> targets(rig.nodes.size());
        for (cgltf_size c = 0; c < source.channels_count; ++c) {
            const cgltf_animation_channel& ch = source.channels[c];
            if (ch.target_node == nullptr || ch.sampler == nullptr || ch.sampler->input->count == 0) continue;
            if (ch.target_path == cgltf_animation_path_type_weights) {
                float end = 0;
                cgltf_accessor_read_float(ch.sampler->input, ch.sampler->input->count - 1, &end, 1);
                if (std::isfinite(end)) clip.duration = std::max(clip.duration, std::min(end, 3600.0f));
            }
            const int which = ch.target_path == cgltf_animation_path_type_translation ? 0 : (ch.target_path == cgltf_animation_path_type_rotation ? 1 : (ch.target_path == cgltf_animation_path_type_scale ? 2 : -1));
            const cgltf_size needed = ch.sampler->input->count * (ch.sampler->interpolation == cgltf_interpolation_type_cubic_spline ? 3 : 1);
            if (which < 0 || ch.sampler->output->count < needed) continue;
            targets[static_cast<std::size_t>(nodeIndex[indexOf(ch.target_node)])].path[which] = ch.sampler;
            float end = 0;
            cgltf_accessor_read_float(ch.sampler->input, ch.sampler->input->count - 1, &end, 1);
            if (std::isfinite(end)) clip.duration = std::max(clip.duration, std::min(end, 3600.0f));
        }
        const std::size_t keys = static_cast<std::size_t>(std::ceil(clip.duration * AnimationClip::kRate)) + 1;
        for (std::size_t n = 0; n < targets.size(); ++n) {
            const Channels& ch = targets[n];
            if (ch.path[0] == nullptr && ch.path[1] == nullptr && ch.path[2] == nullptr) continue;
            AnimationClip::Track track;
            track.node = static_cast<int>(n);
            track.keys.assign(keys, rig.nodes[n].rest);
            for (std::size_t k = 0; k < keys; ++k) {
                const float time = std::min(static_cast<float>(k) / AnimationClip::kRate, clip.duration);
                BonePose& p = track.keys[k];
                if (ch.path[0] != nullptr) sampleChannel(*ch.path[0], time, &p.position.x, 3);
                if (ch.path[1] != nullptr) {
                    sampleChannel(*ch.path[1], time, &p.rotation.x, 4);
                    p.rotation = normalized(p.rotation);
                }
                if (ch.path[2] != nullptr) sampleChannel(*ch.path[2], time, &p.scale.x, 3);
            }
            // A track that never changes needs only one key.
            const auto same = [&](const BonePose& a) { return std::memcmp(&a, &track.keys[0], sizeof(BonePose)) == 0; };
            if (std::all_of(track.keys.begin(), track.keys.end(), same)) track.keys.resize(1);
            clip.tracks.push_back(std::move(track));
        }
        for (cgltf_size c = 0; c < source.channels_count; ++c) {
            const cgltf_animation_channel& ch = source.channels[c];
            if (ch.target_path != cgltf_animation_path_type_weights || ch.target_node == nullptr || ch.target_node->mesh == nullptr || ch.sampler == nullptr) continue;
            const int id = static_cast<int>(ch.target_node->mesh - data.meshes);
            const auto shapes = std::find_if(rig.shapes.begin(), rig.shapes.end(), [&](const Rig::Shapes& s) { return s.mesh == id; });
            if (shapes == rig.shapes.end()) continue;
            if (std::any_of(clip.tracks.begin(), clip.tracks.end(), [&](const AnimationClip::Track& t) { return t.node == shapes->first; })) continue;
            const bool cubic = ch.sampler->interpolation == cgltf_interpolation_type_cubic_spline;
            const std::size_t count = static_cast<std::size_t>(shapes->count);
            std::vector<float> times(ch.sampler->input->count);
            std::vector<float> shares(ch.sampler->output->count * cgltf_num_components(ch.sampler->output->type));
            cgltf_accessor_unpack_floats(ch.sampler->input, times.data(), times.size());
            cgltf_accessor_unpack_floats(ch.sampler->output, shares.data(), shares.size());
            if (times.empty() || shares.size() < times.size() * count * (cubic ? 3 : 1)) continue;
            const auto share = [&](std::size_t key, std::size_t part, std::size_t k) { return shares[(cubic ? key * 3 + part : key) * count + k]; };
            std::vector<AnimationClip::Track> tracks((count + 2) / 3);
            for (std::size_t t = 0; t < tracks.size(); ++t) {
                tracks[t].node = shapes->first + static_cast<int>(t);
                tracks[t].keys.assign(keys, BonePose{});
            }
            std::size_t lo = 0;
            for (std::size_t n = 0; n < keys; ++n) {
                const float time = std::min(static_cast<float>(n) / AnimationClip::kRate, clip.duration);
                while (lo + 1 < times.size() && times[lo + 1] <= time) ++lo;
                const bool still = lo + 1 >= times.size() || time <= times[lo] || ch.sampler->interpolation == cgltf_interpolation_type_step;
                const float span = still ? 1.0f : std::max(times[lo + 1] - times[lo], 1e-6f);
                const float t = still ? 0.0f : std::clamp((time - times[lo]) / span, 0.0f, 1.0f);
                for (std::size_t k = 0; k < count; ++k) {
                    float v = share(lo, 1, k);
                    if (!still && cubic) {
                        const float t2 = t * t;
                        const float t3 = t2 * t;
                        v = (2 * t3 - 3 * t2 + 1) * v + (t3 - 2 * t2 + t) * span * share(lo, 2, k) + (3 * t2 - 2 * t3) * share(lo + 1, 1, k) + (t3 - t2) * span * share(lo + 1, 0, k);
                    } else if (!still) {
                        v = mathLerp(v, share(lo + 1, 1, k), t);
                    }
                    (&tracks[k / 3].keys[n].position.x)[k % 3] = std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
                }
            }
            for (AnimationClip::Track& t : tracks) clip.tracks.push_back(std::move(t));
        }
        if (!clip.tracks.empty()) rig.clips.push_back(std::move(clip));
    }
    return rig;
}

}  // namespace orange
