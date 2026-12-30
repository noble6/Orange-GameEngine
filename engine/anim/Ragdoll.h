#pragma once
// Characters that go limp. The parts are ordinary bodies and joints: sizes come from the skin, and how far a joint
// bends comes from what the clips of the character do, so a new model needs no setup.

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "engine/anim/Animation.h"

namespace orange {

class PhysicsWorld;
struct MeshAsset;

struct RagdollShape {
    struct Part {
        int node = 0;
        int parent = -1;        // Another part, -1 for the first.
        bool attached = false;  // The parent is really above it in the skeleton.
        bool capsule = false;
        Vec3 center{};  // In the space of the node.
        Vec3 half{};    // Along the axes of the body.
        Quat turn{};    // From the body to the node. The long side of a body is its Y.
        Vec3 axis{};    // From the joint along the part, in the space of the node.
        Quat middle{};  // To the parent, in the middle of what the clips do.
        float swing = 0;
        float twistLow = 0;
        float twistHigh = 0;
        float share = 0;  // Of the mass.
    };
    std::vector<Part> parts;
    static RagdollShape build(const Rig& rig, const std::vector<const MeshAsset*>& meshes);
};

struct RagdollOptions {
    float mass = 70;
    Vec3 velocity{};
};

class RagdollSystem {
public:
    bool start(Scene& scene, AssetLibrary& assets, PhysicsWorld& physics, AnimationSystem& animation, Entity animator, const RagdollOptions& options);
    // Blends back into the animation.
    void stop(Scene& scene, AssetLibrary& assets, AnimationSystem& animation, Entity animator, float seconds);
    void clear() {
        limp_.clear();
        shapes_.clear();  // A model may be imported again before the next play.
    }
    // After physics: the character goes where its body went.
    void follow(Scene& scene, float dt);
    bool active(Entity animator) const;
    Entity part(Scene& scene, AssetLibrary& assets, Entity animator, const std::string& bone) const;
    Entity ownerOf(Entity part) const;

    // Replaces matrices relative to the model. shown: as on screen, between two ticks.
    void apply(Scene& scene, const Rig& rig, Entity animator, bool shown, std::vector<Mat4>& nodes) const;

private:
    struct Limp {
        std::shared_ptr<const RagdollShape> shape;
        Entity holder = kNoEntity;
        Entity root = kNoEntity;  // What moves along: the character, or the model itself.
        std::vector<Entity> parts;
        std::vector<BonePose> from;  // Getting up.
        float time = 0;
        float duration = 0;
    };
    std::map<Entity, Limp> limp_;  // Ordered, so that every run does the same.
    std::map<const Rig*, std::shared_ptr<const RagdollShape>> shapes_;
};

}  // namespace orange
