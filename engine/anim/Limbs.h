#pragma once
// Fits an animated skeleton to the world: feet stand on slopes and stairs, the head looks at something, a hand
// reaches for something. It only changes the picture. Where a character is stays the business of the simulation.

#include <map>
#include <string>
#include <vector>

#include "engine/anim/Animation.h"

namespace orange {

class PhysicsWorld;

class LimbSystem {
public:
    // Turns a, then b, so that c reaches the target as far as it can. The joint keeps bending the way it does.
    // Indices are nodes of the rig, c below b below a. Matrices are relative to the model.
    static void reach(const Rig& rig, std::vector<Mat4>& nodes, int a, int b, int c, const Vec3& target, const Vec3& front);

    void update(Scene& scene, AssetLibrary& assets, const PhysicsWorld& physics, AnimationSystem& animation, float dt);
    void apply(Scene& scene, const Rig& rig, Entity animator, float lag, bool shown, std::vector<Mat4>& nodes) const;
    void clear() { states_.clear(); }

    void lookAt(Entity animator, const Vec3& point);
    void lookAt(Entity animator, Entity target);
    void lookAhead(Entity animator);
    void hold(Entity animator, int bone, const Vec3& point, float seconds);
    void letGo(Entity animator, int bone, float seconds);

private:
    struct Value {
        float now = 0;
        float before = 0;
        void towards(float to, float k) { now += (to - now) * k; }
        float at(float lag) const { return now + (before - now) * lag; }
    };
    struct Direction {
        Vec3 now{};
        Vec3 before{};
        Vec3 at(float lag) const { return now + (before - now) * lag; }
    };
    struct Bones {
        const Rig* rig = nullptr;
        std::string left, right, headName;  // What they were looked up from.
        int foot[2] = {-1, -1};
        int head = -1;
        Vec3 front{0, 0, -1};
    };
    struct Goal {
        Vec3 point{};
        Value weight;
        float to = 1;
        float speed = 4;
    };
    struct State {
        Bones bones;
        Value offset[2];
        Direction normal[2];
        Value planted[2];
        Value hips;
        Value grounded;
        Direction look;       // Relative to the model.
        Value looking;
        int source = 0;       // 0 what the component says, 1 a point, 2 an entity, 3 nothing.
        Vec3 point{};
        Entity target = kNoEntity;
        std::map<int, Goal> goals;
    };
    static void findBones(const Rig& rig, const Limbs& l, Bones& out);
    std::map<Entity, State> states_;
};

}  // namespace orange
