#include "engine/anim/Ragdoll.h"

#include <algorithm>
#include <cmath>

#include "engine/assets/AssetLibrary.h"
#include "engine/physics/PhysicsWorld.h"
#include "engine/core/Calc.h"

namespace orange {
namespace {

Quat rotationOf(const Mat4& m) {
    Vec3 p;
    Quat q;
    Vec3 s;
    decomposeTransform(m, p, q, s);
    return q;
}

Vec3 originOf(const Mat4& m) { return Vec3{m.m[3][0], m.m[3][1], m.m[3][2]}; }

float angleBetween(const Vec3& a, const Vec3& b) { return calc::acos(std::clamp(dot(a, b), -1.0f, 1.0f)); }

float twistAround(const Quat& q, const Vec3& axis) {
    float v = 2 * calc::atan2(dot(Vec3{q.x, q.y, q.z}, axis), q.w);
    if (v > kPi) v -= 2 * kPi;
    if (v < -kPi) v += 2 * kPi;
    return v;
}

struct Box {
    Vec3 lo{1e30f, 1e30f, 1e30f};
    Vec3 hi{-1e30f, -1e30f, -1e30f};
    int count = 0;
    void add(const Vec3& p) {
        lo = minVec(lo, p);
        hi = maxVec(hi, p);
        ++count;
    }
    float longest() const { return count == 0 ? 0.0f : std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z}); }
};

std::vector<BonePose> locals(const Rig& rig, const std::vector<Mat4>& nodes) {
    std::vector<BonePose> out(nodes.size());
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const int parent = rig.nodes[i].parent;
        decomposeTransform(parent >= 0 ? inverse(nodes[static_cast<std::size_t>(parent)]) * nodes[i] : nodes[i], out[i].position, out[i].rotation, out[i].scale);
    }
    return out;
}

}  // namespace

RagdollShape RagdollShape::build(const Rig& rig, const std::vector<const MeshAsset*>& meshes) {
    RagdollShape out;
    std::vector<Mat4> rest;
    rig.pose(-1, 0, -1, 0, 1, rest);
    // The skin that each bone carries, in the space of the bone.
    std::vector<Box> boxes(rig.nodes.size());
    Box body;
    for (const MeshAsset* mesh : meshes) {
        for (std::size_t i = 0; i < mesh->skin.size(); ++i) {
            const SkinVertex& s = mesh->skin[i];
            const int most = static_cast<int>(std::max_element(s.weights, s.weights + 4) - s.weights);
            if (s.joints[most] >= rig.joints.size()) continue;
            const Rig::Joint& j = rig.joints[s.joints[most]];
            const Vec3 p = transformPoint(j.inverseBind, mesh->vertices[i].position);
            boxes[static_cast<std::size_t>(j.node)].add(p);
            body.add(transformPoint(rest[static_cast<std::size_t>(j.node)], p));
        }
    }
    if (body.count == 0) return out;
    const auto sizeOf = [&](std::size_t i) {
        Vec3 p;
        Quat q;
        Vec3 s;
        decomposeTransform(rest[i], p, q, s);
        return boxes[i].longest() * s.x;
    };
    // Fingers, toes and the like stay with the next bigger bone.
    constexpr std::size_t kMost = 16;
    std::vector<std::size_t> chosen;
    for (std::size_t i = 0; i < boxes.size(); ++i) {
        if (boxes[i].count >= 4 && sizeOf(i) > body.longest() * 0.08f) chosen.push_back(i);
    }
    std::stable_sort(chosen.begin(), chosen.end(), [&](std::size_t a, std::size_t b) { return sizeOf(a) > sizeOf(b); });
    if (chosen.size() > kMost) chosen.resize(kMost);
    std::sort(chosen.begin(), chosen.end());
    std::vector<int> partOf(boxes.size(), -1);
    for (std::size_t p = 0; p < chosen.size(); ++p) partOf[chosen[p]] = static_cast<int>(p);
    const auto above = [&](std::size_t node) {
        for (int n = rig.nodes[node].parent; n >= 0; n = rig.nodes[static_cast<std::size_t>(n)].parent) {
            if (partOf[static_cast<std::size_t>(n)] >= 0) return n;
        }
        return -1;
    };
    for (std::size_t i = 0; i < boxes.size(); ++i) {
        if (boxes[i].count == 0 || partOf[i] >= 0) continue;
        const int to = above(i);
        if (to < 0) continue;
        const Mat4 m = inverse(rest[static_cast<std::size_t>(to)]) * rest[i];
        for (int c = 0; c < 8; ++c) boxes[static_cast<std::size_t>(to)].add(transformPoint(m, Vec3{c & 1 ? boxes[i].hi.x : boxes[i].lo.x, c & 2 ? boxes[i].hi.y : boxes[i].lo.y, c & 4 ? boxes[i].hi.z : boxes[i].lo.z}));
    }

    float volume = 0;
    for (const std::size_t i : chosen) {
        Part p;
        p.node = static_cast<int>(i);
        if (const int up = above(i); up >= 0) {
            p.parent = partOf[static_cast<std::size_t>(up)];
            p.attached = true;
        } else if (!out.parts.empty()) {
            p.parent = 0;
        }
        const Box& b = boxes[i];
        p.center = (b.lo + b.hi) * 0.5f;
        const Vec3 h = maxVec((b.hi - b.lo) * 0.5f, Vec3{1e-4f, 1e-4f, 1e-4f});
        // Y of the body along the longest side.
        if (h.x >= h.y && h.x >= h.z) {
            p.turn = fromTo(Vec3{0, 1, 0}, Vec3{1, 0, 0});
            p.half = Vec3{h.y, h.x, h.z};
        } else if (h.z >= h.y) {
            p.turn = fromTo(Vec3{0, 1, 0}, Vec3{0, 0, 1});
            p.half = Vec3{h.x, h.z, h.y};
        } else {
            p.half = h;
        }
        p.capsule = p.half.y > 0.75f * (p.half.x + p.half.z);
        p.axis = normalizedOrZero(p.center);
        if (lengthSquared(p.axis) < 0.5f) p.axis = rotate(p.turn, Vec3{0, 1, 0});
        p.share = p.half.x * p.half.y * p.half.z;
        volume += p.share;
        out.parts.push_back(p);
    }
    float total = 0;
    for (Part& p : out.parts) total += p.share = std::max(p.share / volume, 0.025f);  // Very light parts between heavy ones shake.
    for (Part& p : out.parts) p.share /= total;

    // How the joints move in the clips.
    std::vector<std::vector<Quat>> seen(out.parts.size());
    const auto look = [&](const std::vector<Mat4>& nodes) {
        for (std::size_t i = 0; i < out.parts.size(); ++i) {
            const Part& p = out.parts[i];
            if (p.parent < 0) continue;
            const Quat up = rotationOf(nodes[static_cast<std::size_t>(out.parts[static_cast<std::size_t>(p.parent)].node)]);
            seen[i].push_back(normalized(conjugate(up) * rotationOf(nodes[static_cast<std::size_t>(p.node)])));
        }
    };
    look(rest);
    std::vector<Mat4> nodes;
    for (std::size_t c = 0; c < rig.clips.size(); ++c) {
        const int samples = std::clamp(static_cast<int>(rig.clips[c].duration * 10), 1, 60);
        for (int k = 0; k <= samples; ++k) {
            rig.pose(static_cast<int>(c), rig.clips[c].duration * static_cast<float>(k) / static_cast<float>(samples), -1, 0, 1, nodes);
            look(nodes);
        }
    }
    for (std::size_t i = 0; i < out.parts.size(); ++i) {
        Part& p = out.parts[i];
        if (p.parent < 0) continue;
        // The middle between the two directions that are farthest apart, or the average when that says nothing.
        const auto& all = seen[i];
        Vec3 mean{};
        for (const Quat& q : all) mean += rotate(q, p.axis);
        mean = normalizedOrZero(mean);
        if (lengthSquared(mean) < 0.5f) mean = rotate(all[0], p.axis);
        const auto farthest = [&](const Vec3& from) {
            Vec3 best = from;
            for (const Quat& q : all) {
                if (const Vec3 d = rotate(q, p.axis); dot(d, from) < dot(best, from)) best = d;
            }
            return best;
        };
        const Vec3 one = farthest(mean);
        if (const Vec3 middle = normalizedOrZero(one + farthest(one)); lengthSquared(middle) > 0.5f) mean = middle;
        p.middle = normalized(fromTo(rotate(all[0], p.axis), mean) * all[0]);
        float swing = 0;
        for (const Quat& q : all) {
            swing = std::max(swing, angleBetween(rotate(q, p.axis), mean));
            const float twist = twistAround(conjugate(p.middle) * q, p.axis);
            p.twistLow = std::min(p.twistLow, twist);
            p.twistHigh = std::max(p.twistHigh, twist);
        }
        // Falling bends a little further than walking.
        const float room = rig.clips.empty() ? 40.0f : 10.0f;
        p.swing = std::clamp(degrees(swing) * 1.1f + room, 15.0f, 110.0f);
        p.twistLow = std::max(degrees(p.twistLow) - room, -90.0f);
        p.twistHigh = std::min(degrees(p.twistHigh) + room, 90.0f);
    }
    return out;
}

bool RagdollSystem::start(Scene& scene, AssetLibrary& assets, PhysicsWorld& physics, AnimationSystem& animation, Entity e, const RagdollOptions& options) {
    Animator* a = scene.valid(e) ? scene.get<Animator>(e) : nullptr;
    const Rig* rig = a != nullptr ? assets.rig(a->rig) : nullptr;
    if (rig == nullptr || active(e)) return false;
    std::shared_ptr<const RagdollShape>& shape = shapes_[rig];
    if (shape == nullptr) {
        std::vector<const MeshAsset*> meshes;
        std::vector<Entity> stack{e};
        while (!stack.empty()) {
            const Entity c = stack.back();
            stack.pop_back();
            const MeshRenderer* r = scene.get<MeshRenderer>(c);
            const int index = r != nullptr ? assets.mesh(r->mesh) : -1;
            const MeshAsset* mesh = index >= 0 ? &assets.meshes()[static_cast<std::size_t>(index)] : nullptr;
            if (mesh != nullptr && !mesh->skin.empty()) meshes.push_back(mesh);
            const std::vector<Entity>& children = scene.transform(c).children;
            stack.insert(stack.end(), children.begin(), children.end());
        }
        shape = std::make_shared<const RagdollShape>(RagdollShape::build(*rig, meshes));
    }
    if (shape->parts.empty()) return false;

    scene.updateTransforms();
    constexpr float kBefore = 1.0f / 60;
    std::vector<Mat4> now;
    std::vector<Mat4> before;
    animation.poseOf(scene, assets, e, 0, now);
    animation.poseOf(scene, assets, e, kBefore, before);
    limp_.erase(e);  // It may still be getting up.

    Limp l;
    l.shape = shape;
    l.root = e;
    for (Entity p = e; scene.valid(p); p = scene.transform(p).parent) {
        if (scene.get<CharacterController>(p) != nullptr) l.root = p;
    }
    Vec3 velocity = options.velocity;
    if (CharacterController* cc = scene.get<CharacterController>(l.root)) {
        velocity += cc->velocity;
        cc->limp = true;
        scene.pool<CharacterController>().touch(l.root);
    }
    const Mat4 world = scene.transform(e).world;
    l.holder = scene.create("Ragdoll");
    struct Placed {
        Vec3 joint;
        Quat rotation;
        Vec3 scale;
        Vec3 bent;  // Joint and rotation in the pose that the limits are measured from.
        Quat turned;
    };
    std::vector<Placed> placed;
    for (std::size_t i = 0; i < shape->parts.size(); ++i) {
        const RagdollShape::Part& p = shape->parts[i];
        Placed at;
        decomposeTransform(world * now[static_cast<std::size_t>(p.node)], at.joint, at.rotation, at.scale);
        at.bent = at.joint;
        at.turned = at.rotation;
        if (p.parent >= 0) {
            const Placed& up = placed[static_cast<std::size_t>(p.parent)];
            at.turned = normalized(up.turned * p.middle);
            at.bent = up.bent + rotate(up.turned * conjugate(up.rotation), at.joint - up.joint);
        }
        placed.push_back(at);
        const Entity part = scene.create(rig->nodes[static_cast<std::size_t>(p.node)].name, l.holder);
        const float size = std::fabs(at.scale.x);
        RigidBody& body = scene.add<RigidBody>(part);
        body.mass = std::max(options.mass * p.share, 0.05f);
        body.angularDamping = 1.5f;
        body.linearDamping = 0.05f;
        body.buoyancy = 1.15f;
        body.friction = 0.8f;
        Collider& c = scene.add<Collider>(part);
        c.group = static_cast<int>(l.holder);
        if (p.capsule) {
            c.shape = Collider::Capsule;
            c.radius = (p.half.x + p.half.z) * 0.5f * size;
            c.height = p.half.y * 2 * size;
        } else {
            c.shape = Collider::Box;
            c.size = p.half * (2 * size);
        }
        if (p.parent >= 0) {
            Joint& j = scene.add<Joint>(part);
            j.type = Joint::Ball;
            j.connected = scene.info(l.parts[static_cast<std::size_t>(p.parent)]).name;
            j.anchor = rotate(conjugate(p.turn), p.center * -size);
            j.axis = rotate(conjugate(p.turn), p.axis);
            j.limited = true;
            j.friction = 0.6f * body.mass * p.half.y * size;
            j.swing = p.swing;
            j.lowerAngle = p.twistLow;
            j.upperAngle = p.twistHigh;
        }
        scene.setWorldTransform(part, at.bent + rotate(at.turned, p.center * size), at.turned * p.turn);
        l.parts.push_back(part);
    }
    physics.refresh(scene);  // Joints remember the pose they were made in.
    for (std::size_t i = 0; i < l.parts.size(); ++i) {
        const RagdollShape::Part& p = shape->parts[i];
        const Placed& at = placed[i];
        const float size = std::fabs(at.scale.x);
        const Vec3 center = at.joint + rotate(at.rotation, p.center * size);
        scene.setWorldTransform(l.parts[i], center, at.rotation * p.turn);
        physics.teleport(scene, l.parts[i]);
        Transform& t = scene.transform(l.parts[i]);
        t.previous = t.world;
        scene.setDisplay(l.parts[i], t.world);
        // Keep moving as the animation did.
        const Mat4 old = world * before[static_cast<std::size_t>(p.node)];
        const Quat was = rotationOf(old);
        Quat step = at.rotation * conjugate(was);
        if (step.w < 0) step = Quat{-step.x, -step.y, -step.z, -step.w};
        physics.setVelocity(l.parts[i], velocity + (center - transformPoint(old, p.center)) * (1 / kBefore));
        physics.setAngularVelocity(l.parts[i], Vec3{step.x, step.y, step.z} * (2 / kBefore));
    }
    limp_[e] = std::move(l);
    return true;
}

void RagdollSystem::stop(Scene& scene, AssetLibrary& assets, AnimationSystem& animation, Entity e, float seconds) {
    const auto it = limp_.find(e);
    if (it == limp_.end() || it->second.holder == kNoEntity) return;
    const Animator* a = scene.valid(e) ? scene.get<Animator>(e) : nullptr;
    const Rig* rig = a != nullptr ? assets.rig(a->rig) : nullptr;
    std::vector<Mat4> now;
    if (rig != nullptr) {
        scene.updateTransforms();
        animation.poseOf(scene, assets, e, 0, now);
    }
    Limp& l = it->second;
    if (CharacterController* cc = scene.valid(l.root) ? scene.get<CharacterController>(l.root) : nullptr) {
        cc->limp = false;
        cc->velocity = Vec3{};
        scene.pool<CharacterController>().touch(l.root);
    }
    if (scene.valid(l.holder)) scene.destroy(l.holder);
    l.holder = kNoEntity;
    l.parts.clear();
    if (rig == nullptr || seconds <= 0) {
        limp_.erase(it);
        return;
    }
    l.from = locals(*rig, now);
    l.time = 0;
    l.duration = seconds;
}

void RagdollSystem::follow(Scene& scene, float dt) {
    for (auto it = limp_.begin(); it != limp_.end();) {
        Limp& l = it->second;
        const bool alive = scene.valid(it->first) && scene.get<Animator>(it->first) != nullptr && scene.valid(l.root);
        const bool whole = l.holder == kNoEntity || (scene.valid(l.holder) && std::all_of(l.parts.begin(), l.parts.end(), [&](Entity p) { return scene.valid(p); }));
        if (l.holder == kNoEntity) l.time += dt;
        if (!alive || !whole || (l.holder == kNoEntity && l.time >= l.duration)) {
            if (scene.valid(l.holder)) scene.destroy(l.holder);
            if (CharacterController* cc = alive && l.holder != kNoEntity ? scene.get<CharacterController>(l.root) : nullptr) {
                cc->limp = false;
                scene.pool<CharacterController>().touch(l.root);
            }
            it = limp_.erase(it);
            continue;
        }
        if (l.holder != kNoEntity) {
            const Vec3 middle = originOf(scene.transform(l.parts[0]).world);
            float ground = middle.y;
            for (const Entity p : l.parts) {
                const Collider& c = *scene.get<Collider>(p);
                const Mat4& m = scene.transform(p).world;
                const float reach = c.shape == Collider::Capsule ? c.radius + std::fabs(m.m[1][1]) * std::max(c.height * 0.5f - c.radius, 0.0f)
                                                                 : 0.5f * (std::fabs(m.m[0][1]) * c.size.x + std::fabs(m.m[1][1]) * c.size.y + std::fabs(m.m[2][1]) * c.size.z);
                ground = std::min(ground, m.m[3][1] - reach);
            }
            const Vec3 at{middle.x, ground, middle.z};
            if (CharacterController* cc = scene.get<CharacterController>(l.root)) cc->velocity = Vec3{};
            if (distanceSquared(at, originOf(scene.transform(l.root).world)) > 1e-8f) scene.setWorldTransform(l.root, at, rotationOf(scene.transform(l.root).world));
        }
        ++it;
    }
}

bool RagdollSystem::active(Entity animator) const {
    const auto it = limp_.find(animator);
    return it != limp_.end() && it->second.holder != kNoEntity;
}

Entity RagdollSystem::part(Scene& scene, AssetLibrary& assets, Entity animator, const std::string& bone) const {
    if (!active(animator)) return kNoEntity;
    const Limp& l = limp_.at(animator);
    const Animator* a = scene.get<Animator>(animator);
    const Rig* rig = a != nullptr ? assets.rig(a->rig) : nullptr;
    if (rig == nullptr) return kNoEntity;
    // A finger means the hand, or whatever carries it.
    for (int n = bone.empty() ? l.shape->parts[0].node : rig->findNode(bone); n >= 0; n = rig->nodes[static_cast<std::size_t>(n)].parent) {
        for (std::size_t i = 0; i < l.parts.size(); ++i) {
            if (l.shape->parts[i].node == n) return l.parts[i];
        }
    }
    return kNoEntity;
}

Entity RagdollSystem::ownerOf(Entity part) const {
    for (const auto& [e, l] : limp_) {
        if (std::find(l.parts.begin(), l.parts.end(), part) != l.parts.end()) return e;
    }
    return kNoEntity;
}

void RagdollSystem::apply(Scene& scene, const Rig& rig, Entity e, bool shown, std::vector<Mat4>& nodes) const {
    const auto it = limp_.find(e);
    if (it == limp_.end()) return;
    const Limp& l = it->second;
    if (l.holder == kNoEntity) {
        if (l.from.size() != nodes.size()) return;
        const float t = std::clamp(l.time / l.duration, 0.0f, 1.0f);
        const float k = t * t * (3 - 2 * t);
        std::vector<BonePose> pose = locals(rig, nodes);
        for (std::size_t i = 0; i < pose.size(); ++i) pose[i] = blendPose(l.from[i], pose[i], k);
        rig.place(pose, nodes);
        return;
    }
    const std::vector<Mat4> still = nodes;
    std::vector<int> partOf(nodes.size(), -1);
    for (std::size_t i = 0; i < l.parts.size(); ++i) {
        if (!scene.valid(l.parts[i])) return;
        partOf[static_cast<std::size_t>(l.shape->parts[i].node)] = static_cast<int>(i);
    }
    const Mat4& model = shown ? scene.transform(e).display : scene.transform(e).world;
    const Quat modelTurn = rotationOf(model);
    const Mat4 toModel = inverse(model);
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const int parent = rig.nodes[i].parent;
        if (parent >= 0) nodes[i] = nodes[static_cast<std::size_t>(parent)] * (inverse(still[static_cast<std::size_t>(parent)]) * still[i]);
        if (partOf[i] < 0) continue;
        const RagdollShape::Part& p = l.shape->parts[static_cast<std::size_t>(partOf[i])];
        const Transform& body = scene.transform(l.parts[static_cast<std::size_t>(partOf[i])]);
        Vec3 position;
        Quat rotation;
        Vec3 scale;
        decomposeTransform(shown ? body.display : body.world, position, rotation, scale);
        const Quat turn = normalized(rotation * conjugate(p.turn));
        Vec3 at;
        Quat unused;
        Vec3 size;
        decomposeTransform(still[i], at, unused, size);
        // Only rotations are taken along the limbs, so nothing stretches when a joint gives a little.
        at = originOf(nodes[i]);
        if (!p.attached) {
            Vec3 a;
            Quat b;
            Vec3 whole;
            decomposeTransform(model * still[i], a, b, whole);
            at = transformPoint(toModel, position - rotate(turn, p.center * std::fabs(whole.x)));
        }
        nodes[i] = composeTransform(at, normalized(conjugate(modelTurn) * turn), size);
    }
}

}  // namespace orange
