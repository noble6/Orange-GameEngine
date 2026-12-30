#include "engine/anim/Animation.h"

#include <cgltf.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "engine/assets/AssetLibrary.h"
#include "engine/core/CpuProfiler.h"

namespace orange {
namespace {

Quat blendRotation(const Quat& a, Quat b, float t) {
    if (a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0) b = Quat{-b.x, -b.y, -b.z, -b.w};
    return normalized(Quat{mathLerp(a.x, b.x, t), mathLerp(a.y, b.y, t), mathLerp(a.z, b.z, t), mathLerp(a.w, b.w, t)});
}

BonePose blendPose(const BonePose& a, const BonePose& b, float t) {
    return BonePose{mathLerp(a.position, b.position, t), blendRotation(a.rotation, b.rotation, t), mathLerp(a.scale, b.scale, t)};
}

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

void Rig::pose(int clip, float time, int fromClip, float fromTime, float blend, std::vector<Mat4>& out) const {
    thread_local std::vector<BonePose> local;
    thread_local std::vector<BonePose> other;
    const auto evaluate = [&](int c, float t, std::vector<BonePose>& pose) {
        pose.resize(nodes.size());
        for (std::size_t i = 0; i < nodes.size(); ++i) pose[i] = nodes[i].rest;
        if (c < 0 || c >= static_cast<int>(clips.size())) return;
        for (const AnimationClip::Track& track : clips[static_cast<std::size_t>(c)].tracks) pose[static_cast<std::size_t>(track.node)] = sampleTrack(track, t);
    };
    evaluate(clip, time, local);
    if (blend < 1) {
        evaluate(fromClip, fromTime, other);
        for (std::size_t i = 0; i < nodes.size(); ++i) local[i] = blendPose(other[i], local[i], blend);
    }
    out.resize(nodes.size());
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const Mat4 m = composeTransform(local[i].position, local[i].rotation, local[i].scale);
        out[i] = nodes[i].parent >= 0 ? out[static_cast<std::size_t>(nodes[i].parent)] * m : m;
    }
}

Entity AnimationSystem::animatorOf(Scene& scene, Entity e) {
    for (Entity p = e; scene.valid(p); p = scene.transform(p).parent) {
        if (scene.get<Animator>(p) != nullptr) return p;
    }
    return kNoEntity;
}

void AnimationSystem::advance(Scene& scene, AssetLibrary& assets, float dt) {
    Pool<Animator>& pool = scene.pool<Animator>();
    if (pool.size() == 0) return;
    ORANGE_PROFILE("animation");
    for (std::size_t i = 0; i < pool.size(); ++i) {
        Animator& a = pool.data()[i];
        const Rig* rig = assets.rig(a.rig);
        if (rig == nullptr || rig->clips.empty()) continue;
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
        if (fresh) rig->pose(a->current, a->time, a->previous, a->previousTime, a->blend, it->second);
        Transform& t = scene.transform(e);
        decomposeTransform(it->second[static_cast<std::size_t>(b.node)], t.position, t.rotation, t.scale);
        scene.markDirty(e);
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
            ++layout_;
        }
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
        palettes_.assign(offset, PaletteMatrix{{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}});
        ++layout_;
    }
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Animator& a = pool.data()[i];
        const Entity e = pool.entities()[i];
        Slot& slot = slots_[e];
        const Rig* rig = assets.rig(a.rig);
        if (rig == nullptr || slot.count == 0) continue;
        const Mat4& m = scene.transform(e).display;
        // Small on screen means a slower update is invisible: every second frame past 25 m, every fourth past 50 m.
        const float d2 = distanceSquared(eye, Vec3{m.m[3][0], m.m[3][1], m.m[3][2]});
        const std::uint64_t interval = d2 < 25.0f * 25.0f ? 1 : (d2 < 50.0f * 50.0f ? 2 : 4);
        if (slot.stamp != 0 && (frame_ + i) % interval != 0) continue;
        if (!scene.activeInHierarchy(e)) continue;
        slot.stamp = frame_;
        ++posesBuilt_;
        const float back = a.playing ? lag * a.speed : 0.0f;
        rig->pose(a.current, std::max(a.time - back, 0.0f), a.previous, std::max(a.previousTime - back, 0.0f), a.blend, scratch_);
        for (std::uint32_t j = 0; j < slot.count; ++j) {
            const Rig::Joint& joint = rig->joints[j];
            const Mat4 p = scratch_[static_cast<std::size_t>(joint.node)] * joint.inverseBind;
            float* rows = palettes_[slot.offset + j].rows;
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 4; ++c) rows[r * 4 + c] = p.m[c][r];
            }
        }
    }
}

std::uint32_t AnimationSystem::paletteFor(Scene& scene, Entity mesh) const {
    const auto it = slots_.find(animatorOf(scene, mesh));
    return it != slots_.end() && it->second.count > 0 ? it->second.offset + 1 : 0;
}

bool AnimationSystem::boneTransform(Scene& scene, AssetLibrary& assets, Entity e, const std::string& bone, Mat4& world) {
    const Animator* a = scene.get<Animator>(e);
    const Rig* rig = a != nullptr ? assets.rig(a->rig) : nullptr;
    const int node = rig != nullptr ? rig->findNode(bone) : -1;
    if (node < 0) return false;
    std::vector<Mat4> nodes;
    rig->pose(a->current, a->time, a->previous, a->previousTime, a->blend, nodes);
    scene.updateTransforms();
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
            if (data.animations[i].channels[c].target_node != nullptr) direct[indexOf(data.animations[i].channels[c].target_node)] = true;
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
        if (!clip.tracks.empty()) rig.clips.push_back(std::move(clip));
    }
    return rig;
}

}  // namespace orange
