#include "engine/anim/Limbs.h"

#include <algorithm>
#include <cctype>
#include <cmath>

#include "engine/anim/Ragdoll.h"
#include "engine/assets/AssetLibrary.h"
#include "engine/core/CpuProfiler.h"
#include "engine/core/Jobs.h"
#include "engine/physics/PhysicsWorld.h"
#include "engine/core/Calc.h"

namespace orange {
namespace {

Quat rotationOf(const Mat4& m) {
    Vec3 p, s;
    Quat q;
    decomposeTransform(m, p, q, s);
    return q;
}

// Moves a node and all that hangs on it.
void moveBranch(const Rig& rig, std::vector<Mat4>& nodes, int root, const Mat4& by) {
    std::vector<bool> below(nodes.size(), false);
    for (std::size_t i = static_cast<std::size_t>(root); i < nodes.size(); ++i) {
        const int parent = rig.nodes[i].parent;
        below[i] = static_cast<int>(i) == root || (parent >= 0 && below[static_cast<std::size_t>(parent)]);
        if (below[i]) nodes[i] = by * nodes[i];
    }
}

void turnBranch(const Rig& rig, std::vector<Mat4>& nodes, int root, const Vec3& pivot, const Quat& q) {
    moveBranch(rig, nodes, root, composeTransform(pivot - rotate(q, pivot), q, Vec3{1, 1, 1}));
}

float angleBetween(const Vec3& a, const Vec3& b) { return calc::atan2(length(cross(a, b)), dot(a, b)); }

float follow(float speed, float dt) { return 1 - calc::exp(-speed * dt); }

// A share of a rotation, the short way round.
Quat part(const Quat& q, float t) {
    const Vec3 v{q.x, q.y, q.z};
    const float s = length(v);
    if (s < 1e-6f) return Quat{};
    float angle = 2 * calc::atan2(s, q.w);
    if (angle > 3.14159265f) angle -= 6.2831853f;
    return axisAngle(v * (1 / s), angle * t);
}

// Turns a direction towards another one, at most to this angle from the start.
Vec3 within(const Vec3& from, const Vec3& to, float most) {
    const float angle = angleBetween(from, to);
    return angle <= most ? to : rotate(part(fromTo(from, to), most / angle), from);
}

}  // namespace

void LimbSystem::reach(const Rig& rig, std::vector<Mat4>& nodes, int a, int b, int c, const Vec3& target, const Vec3& front) {
    const auto at = [&](int n) { return translationOf(nodes[static_cast<std::size_t>(n)]); };
    const Vec3 pa = at(a);
    const Vec3 pb = at(b);
    const Vec3 pc = at(c);
    const float upper = length(pb - pa);
    const float lower = length(pc - pb);
    if (upper < 1e-5f || lower < 1e-5f || lengthSquared(target - pa) < 1e-8f) return;
    // A hair short of straight, so the knee never snaps.
    const float distance = std::clamp(length(target - pa), std::fabs(upper - lower) * 1.01f + 1e-4f, (upper + lower) * 0.999f);
    const float bend = calc::acos(std::clamp((upper * upper + lower * lower - distance * distance) / (2 * upper * lower), -1.0f, 1.0f));
    Vec3 axis = cross(pa - pb, pc - pb);
    if (length(axis) < 1e-3f * upper * lower) axis = cross(pa - pb, front * -1.0f);
    axis = normalizedOrZero(axis);
    if (lengthSquared(axis) < 0.5f) return;
    turnBranch(rig, nodes, b, pb, axisAngle(axis, bend - angleBetween(pa - pb, pc - pb)));
    turnBranch(rig, nodes, a, pa, fromTo(normalizedOrZero(at(c) - pa), normalizedOrZero(target - pa)));
}

void LimbSystem::findBones(const Rig& rig, const Limbs& l, Bones& out) {
    if (out.rig == &rig && out.left == l.leftFoot && out.right == l.rightFoot && out.headName == l.head) return;
    out = Bones{};
    out.rig = &rig;
    out.left = l.leftFoot;
    out.right = l.rightFoot;
    out.headName = l.head;
    out.foot[0] = rig.findNode(l.leftFoot);
    out.foot[1] = rig.findNode(l.rightFoot);
    out.head = rig.findNode(l.head);
    // Without names: what most exporters call them, such as Foot.L, LeftFoot, mixamorig:LeftFoot or foot_l.
    for (std::size_t i = 0; i < rig.nodes.size(); ++i) {
        std::string n = rig.nodes[i].name;
        std::transform(n.begin(), n.end(), n.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        const bool ends = n.size() > 2 && (n[n.size() - 2] == '.' || n[n.size() - 2] == '_' || n[n.size() - 2] == '-');
        const bool left = n.find("left") != std::string::npos || (ends && n.back() == 'l');
        const bool right = n.find("right") != std::string::npos || (ends && n.back() == 'r');
        if (n.find("foot") != std::string::npos && n.find("ik") == std::string::npos) {
            if (left && out.foot[0] < 0) out.foot[0] = static_cast<int>(i);
            if (right && out.foot[1] < 0) out.foot[1] = static_cast<int>(i);
        }
        if (out.head < 0 && n.find("head") != std::string::npos) out.head = static_cast<int>(i);
    }
    for (int& f : out.foot) {
        // A leg needs three nodes, and one that carries it.
        int n = f;
        for (int k = 0; k < 3 && n >= 0; ++k) n = rig.nodes[static_cast<std::size_t>(n)].parent;
        if (n < 0) f = -1;
    }
    // Toes show where the model faces. Without toes it faces as entities do.
    std::vector<Mat4> rest;
    rig.pose(-1, 0, -1, 0, 1, rest);
    for (std::size_t i = 0; i < rig.nodes.size(); ++i) {
        const int parent = rig.nodes[i].parent;
        if (parent < 0 || (parent != out.foot[0] && parent != out.foot[1])) continue;
        const Vec3 toe = translationOf(rest[i]) - translationOf(rest[static_cast<std::size_t>(parent)]);
        if (std::fabs(toe.z) > std::fabs(toe.x)) out.front = Vec3{0, 0, toe.z > 0 ? 1.0f : -1.0f};
    }
}

void LimbSystem::update(Scene& scene, AssetLibrary& assets, const PhysicsWorld& physics, AnimationSystem& animation, float dt) {
    Pool<Limbs>& pool = scene.pool<Limbs>();
    std::erase_if(states_, [&](const auto& item) { return !scene.valid(item.first) || scene.get<Limbs>(item.first) == nullptr; });
    if (pool.size() == 0) return;
    ORANGE_PROFILE("limbs");
    // Everything that is shared is looked up before. After that each character only writes its own state.
    animation.prepareGraphs(scene, assets);
    std::vector<std::pair<State*, bool>> states;
    for (const Entity e : pool.entities()) {
        const auto [it, fresh] = states_.try_emplace(e);
        states.emplace_back(&it->second, fresh || it->second.bones.rig == nullptr);
    }
    Jobs::inPieces(pool.size(), 4, [&](std::size_t i) {
        thread_local std::vector<Mat4> nodes;
        const Entity e = pool.entities()[i];
        const Limbs& l = pool.data()[i];
        const Animator* animator = scene.get<Animator>(e);
        const Rig* rig = animator != nullptr ? assets.rig(animator->rig) : nullptr;
        if (rig == nullptr || !scene.activeInHierarchy(e)) return;
        State& s = *states[i].first;
        const bool fresh = states[i].second;
        findBones(*rig, l, s.bones);
        for (Value* v : {&s.offset[0], &s.offset[1], &s.planted[0], &s.planted[1], &s.hips, &s.grounded, &s.looking}) v->before = v->now;
        for (Direction* d : {&s.normal[0], &s.normal[1], &s.look}) d->before = d->now;
        animation.plainPose(scene, assets, e, nodes);
        const Mat4& model = scene.transform(e).world;
        const Vec3 base = translationOf(model);

        Entity body = e;
        const CharacterController* controller = nullptr;
        for (Entity p = e; scene.valid(p) && controller == nullptr; p = scene.transform(p).parent) {
            controller = scene.get<CharacterController>(p);
            if (controller != nullptr) body = p;
        }
        const bool limp = animation.ragdolls != nullptr && animation.ragdolls->active(e);
        const bool stands = l.feet && !limp && s.bones.foot[0] >= 0 && s.bones.foot[1] >= 0 && (controller == nullptr || (controller->grounded && controller->submerged < 0.3f));
        s.grounded.towards(stands ? 1.0f : 0.0f, follow(stands ? 10.0f : 16.0f, dt));
        if (stands) {
            std::vector<Mat4> rest;
            rig->pose(-1, 0, -1, 0, 1, rest);
            float lowest = l.reach;
            for (int f = 0; f < 2; ++f) {
                const std::size_t foot = static_cast<std::size_t>(s.bones.foot[f]);
                const Vec3 p = transformPoint(model, translationOf(nodes[foot]));
                const float ankle = transformPoint(model, translationOf(rest[foot])).y - base.y;
                RayHit hit;
                float height = 0;
                Vec3 normal{0, 1, 0};
                if (physics.raycast(Vec3{p.x, base.y + l.reach, p.z}, Vec3{0, -1, 0}, l.reach * 2, hit, body) && hit.normal.y > 0.5f) {
                    height = hit.point.y - base.y;
                    normal = hit.normal;
                }
                const float lift = p.y - base.y - ankle;
                s.planted[f].towards(std::clamp(1 - lift / 0.12f, 0.0f, 1.0f), follow(25, dt));
                s.offset[f].towards(height, fresh ? 1.0f : follow(18, dt));
                s.normal[f].now = normalizedOrZero(fresh ? normal : s.normal[f].now + (normal - s.normal[f].now) * follow(14, dt));
                lowest = std::min(lowest, height);
            }
            // The body comes down until the lower foot stands.
            s.hips.towards(std::clamp(lowest, -l.reach, l.reach * 0.5f), fresh ? 1.0f : follow(10, dt));
        }

        // Looking.
        Vec3 point{};
        bool wants = false;
        const Entity target = s.source == 2 ? s.target : (s.source == 0 && !l.lookAt.empty() ? scene.find(l.lookAt) : kNoEntity);
        if (s.source == 1) {
            point = s.point;
            wants = true;
        } else if (scene.valid(target)) {
            point = translationOf(scene.transform(target).world);
            // At the face of a character, not at its feet.
            if (const CharacterController* other = scene.get<CharacterController>(target)) point.y += other->height * 0.92f;
            wants = true;
        }
        if (wants && s.bones.head >= 0 && !limp) {
            const Vec3 d = normalizedOrZero(transformPoint(inverse(model), point) - translationOf(nodes[static_cast<std::size_t>(s.bones.head)]));
            const float most = radians(l.lookAngle);
            // Nobody turns the head to what is behind. A little hysteresis, so it does not flicker at the edge.
            wants = angleBetween(s.bones.front, d) < most + radians(s.looking.now > 0.1f ? 35.0f : 20.0f);
            if (wants) {
                const Vec3 to = within(s.bones.front, d, most);
                const Vec3 from = lengthSquared(s.look.now) > 0.5f ? s.look.now : s.bones.front;
                s.look.now = normalizedOrZero(rotate(part(fromTo(from, to), follow(7, dt)), from));
                if (lengthSquared(s.look.before) < 0.5f) s.look.before = s.look.now;
            }
        } else {
            wants = false;
        }
        s.looking.towards(wants ? l.lookWeight : 0.0f, follow(5, dt));

        for (auto g = s.goals.begin(); g != s.goals.end();) {
            Value& w = g->second.weight;
            w.before = w.now;
            w.now = g->second.to > w.now ? std::min(g->second.to, w.now + g->second.speed * dt) : std::max(g->second.to, w.now - g->second.speed * dt);
            if (g->second.to <= 0 && w.now <= 0 && w.before <= 0) g = s.goals.erase(g);
            else ++g;
        }
    });
}

void LimbSystem::apply(Scene& scene, const Rig& rig, Entity e, float lag, bool shown, std::vector<Mat4>& nodes) const {
    const auto it = states_.find(e);
    if (it == states_.end() || it->second.bones.rig != &rig) return;
    const State& s = it->second;
    const Bones& b = s.bones;
    lag = std::clamp(lag * 60, 0.0f, 1.0f);
    const Mat4& model = shown ? scene.transform(e).display : scene.transform(e).world;
    const Mat4 toModel = inverse(model);
    const auto parentOf = [&](int n) { return rig.nodes[static_cast<std::size_t>(n)].parent; };
    const auto at = [&](int n) { return translationOf(nodes[static_cast<std::size_t>(n)]); };

    if (const float on = s.grounded.at(lag); on > 0.01f && b.foot[0] >= 0 && b.foot[1] >= 0) {
        const Vec3 up = transformDirection(toModel, Vec3{0, 1, 0});  // One meter, in the units of the model.
        const Vec3 feet[2] = {at(b.foot[0]), at(b.foot[1])};
        const Quat turns[2] = {rotationOf(nodes[static_cast<std::size_t>(b.foot[0])]), rotationOf(nodes[static_cast<std::size_t>(b.foot[1])])};
        const int hips = parentOf(parentOf(parentOf(b.foot[0])));
        moveBranch(rig, nodes, hips, composeTransform(up * (s.hips.at(lag) * on), Quat{}, Vec3{1, 1, 1}));
        for (int f = 0; f < 2; ++f) {
            const int foot = b.foot[f];
            const int shin = parentOf(foot);
            reach(rig, nodes, parentOf(shin), shin, foot, feet[f] + up * (s.offset[f].at(lag) * on), b.front);
            // The sole lies on the ground while the foot is down.
            const Vec3 normal = normalizedOrZero(transformDirection(toModel, s.normal[f].at(lag)));
            const Quat tilt = lengthSquared(normal) > 0.5f ? part(fromTo(normalizedOrZero(up), normal), s.planted[f].at(lag) * on) : Quat{};
            turnBranch(rig, nodes, foot, at(foot), normalized(tilt * turns[f] * conjugate(rotationOf(nodes[static_cast<std::size_t>(foot)]))));
        }
    }

    if (const float looking = s.looking.at(lag); looking > 0.005f && b.head >= 0) {
        std::vector<Mat4> rest;
        rig.pose(-1, 0, -1, 0, 1, rest);
        const auto facing = [&](int n) { return rotate(normalized(rotationOf(nodes[static_cast<std::size_t>(n)]) * conjugate(rotationOf(rest[static_cast<std::size_t>(n)]))), b.front); };
        const Vec3 to = normalizedOrZero(s.look.at(lag));
        const int neck = parentOf(b.head);
        if (neck >= 0) turnBranch(rig, nodes, neck, at(neck), part(fromTo(facing(b.head), to), looking * 0.4f));
        turnBranch(rig, nodes, b.head, at(b.head), part(fromTo(facing(b.head), to), looking));
    }

    for (const auto& [bone, goal] : s.goals) {
        const float w = goal.weight.at(lag);
        const int middle = bone >= 0 && bone < static_cast<int>(rig.nodes.size()) ? parentOf(bone) : -1;
        const int upper = middle >= 0 ? parentOf(middle) : -1;
        if (upper < 0 || w <= 0) continue;
        const float k = w * w * (3 - 2 * w);
        const Vec3 now = at(bone);
        reach(rig, nodes, upper, middle, bone, now + (transformPoint(toModel, goal.point) - now) * k, b.front);
    }
}

void LimbSystem::lookAt(Entity e, const Vec3& point) {
    states_[e].source = 1;
    states_[e].point = point;
}

void LimbSystem::lookAt(Entity e, Entity target) {
    states_[e].source = 2;
    states_[e].target = target;
}

void LimbSystem::lookAhead(Entity e) { states_[e].source = 3; }

void LimbSystem::hold(Entity e, int bone, const Vec3& point, float seconds) {
    Goal& g = states_[e].goals[bone];
    g.point = point;
    g.to = 1;
    g.speed = 1 / std::max(seconds, 1e-3f);
}

void LimbSystem::letGo(Entity e, int bone, float seconds) {
    const auto it = states_[e].goals.find(bone);
    if (it == states_[e].goals.end()) return;
    it->second.to = 0;
    it->second.speed = 1 / std::max(seconds, 1e-3f);
}

}  // namespace orange
