#pragma once

#include <cstdint>
#include <string>
#include <tuple>
#include <vector>

#include "engine/scene/Reflect.h"

namespace orange {

using Entity = std::uint32_t;
constexpr Entity kNoEntity = 0xFFFFFFFFu;

struct Info {
    std::string name = "Entity";
    std::uint64_t uuid = 0;
    bool active = true;
    // Link to a prefab, see Prefab.h.
    std::string prefab;                  // On the top entity of an instance.
    std::uint64_t source = 0;            // On the entities below it.
    bool transient = false;              // Made by the engine, never saved or listed.
    std::shared_ptr<const Json> packed;  // An instance whose prefab is missing, as it was in the file.
};

struct Transform {
    static constexpr const char* kName = "Transform";
    Vec3 position{};
    Quat rotation{};
    Vec3 scale{1.0f, 1.0f, 1.0f};

    // Runtime state, owned by Scene.
    Entity parent = kNoEntity;
    std::vector<Entity> children;
    Mat4 world{};
    Mat4 previous{};  // World matrix at the start of the current simulation tick.
    Mat4 display{};   // What gets drawn: interpolated between previous and world while playing.
    bool queued = false;
    bool fresh = true;

    template <class V>
    void reflect(V& v) {
        v.field("position", position);
        v.field("rotation", rotation);
        v.field("scale", scale);
    }
};

struct MeshRenderer {
    static constexpr const char* kName = "MeshRenderer";
    std::string mesh = "builtin:cube";
    std::string material = "builtin:default";
    bool visible = true;
    bool castShadows = true;
    bool decals = true;
    float clearView = 0.0f;

    template <class V>
    void reflect(V& v) {
        v.field("mesh", mesh, kind(FieldKind::Mesh));
        v.field("material", material, kind(FieldKind::Material));
        v.field("visible", visible);
        v.field("castShadows", castShadows);
        v.field("decals", decals, range(0, 0, 0, "Show decals that reach this object"));
        v.field("clearView", clearView, range(0.0f, 30.0f, 0.05f, "Leaves out what is closer than this to the camera. For leaves that would block the view"));
    }
};

struct Light {
    static constexpr const char* kName = "Light";
    enum Type { Directional, Point, Spot };
    static constexpr const char* kTypes[] = {"Directional", "Point", "Spot"};
    int type = Point;
    Vec3 color{1.0f, 1.0f, 1.0f};
    float intensity = 10.0f;
    float range = 10.0f;
    float innerAngle = 20.0f;
    float outerAngle = 35.0f;
    bool castShadows = true;
    bool bounces = true;

    template <class V>
    void reflect(V& v) {
        v.field("type", type, choice(kTypes));
        v.field("color", color, kind(FieldKind::Color));
        v.field("intensity", intensity, orange::range(0.0f, 1000.0f, 0.1f));
        v.field("range", range, orange::range(0.1f, 500.0f, 0.1f, "Point and spot lights only"));
        v.field("innerAngle", innerAngle, orange::range(0.0f, 89.0f, 0.2f, "Spot lights only"));
        v.field("outerAngle", outerAngle, orange::range(0.5f, 89.0f, 0.2f, "Spot lights only"));
        v.field("castShadows", castShadows, orange::range(0, 0, 0, "Point and spot shadows are cached and only redrawn when something in range moves"));
        v.field("bounces", bounces, orange::range(0, 0, 0, "Its light is passed on by what it falls on. Not for lamps that are there to imitate just that"));
    }
};

struct Camera {
    static constexpr const char* kName = "Camera";
    float fov = 60.0f;
    float nearPlane = 0.1f;
    bool primary = true;
    float focus = 0.0f;
    float focusBlur = 1.0f;
    float motionBlur = 0.0f;

    template <class V>
    void reflect(V& v) {
        v.field("fov", fov, range(10.0f, 130.0f, 0.2f));
        v.field("nearPlane", nearPlane, range(0.01f, 10.0f, 0.01f));
        v.field("primary", primary);
        v.field("focus", focus, range(0.0f, 1000.0f, 0.05f, "Distance that is sharp, in meters. 0 keeps everything sharp"));
        v.field("focusBlur", focusBlur, range(0.0f, 4.0f, 0.01f, "Blur far out of focus, in percent of the picture height"));
        v.field("motionBlur", motionBlur, range(0.0f, 1.0f, 0.005f, "Part of a frame that the shutter stays open. 0.5 looks like film"));
    }
};

struct RigidBody {
    static constexpr const char* kName = "RigidBody";
    enum Type { Static, Dynamic, Kinematic };
    static constexpr const char* kTypes[] = {"Static", "Dynamic", "Kinematic"};
    int type = Dynamic;
    float mass = 1.0f;
    float friction = 0.6f;
    float restitution = 0.1f;
    float linearDamping = 0.02f;
    float angularDamping = 0.05f;
    float gravityScale = 1.0f;
    bool lockRotation = false;
    float buoyancy = 2.0f;
    Vec3 initialVelocity{};

    template <class V>
    void reflect(V& v) {
        v.field("type", type, choice(kTypes));
        v.field("mass", mass, range(0.001f, 100000.0f, 0.05f));
        v.field("friction", friction, range(0.0f, 2.0f, 0.01f));
        v.field("restitution", restitution, range(0.0f, 1.0f, 0.01f));
        v.field("linearDamping", linearDamping, range(0.0f, 20.0f, 0.01f));
        v.field("angularDamping", angularDamping, range(0.0f, 20.0f, 0.01f));
        v.field("gravityScale", gravityScale, range(-10.0f, 10.0f, 0.02f));
        v.field("lockRotation", lockRotation);
        v.field("buoyancy", buoyancy, range(0.0f, 20.0f, 0.02f, "Lift in water, in times of its weight. 2 floats half out of it, under 1 sinks"));
        v.field("initialVelocity", initialVelocity);
    }
};

struct Collider {
    static constexpr const char* kName = "Collider";
    enum Shape { Box, Sphere, Capsule, Mesh };
    static constexpr const char* kShapes[] = {"Box", "Sphere", "Capsule", "Mesh"};
    int shape = Box;
    Vec3 size{1.0f, 1.0f, 1.0f};
    float radius = 0.5f;
    float height = 2.0f;
    Vec3 offset{};
    bool trigger = false;

    int group = 0;  // Colliders of one group ignore each other.

    template <class V>
    void reflect(V& v) {
        v.field("shape", shape, choice(kShapes, "Mesh uses the triangles of the MeshRenderer. Dynamic bodies use its bounding box instead"));
        v.field("size", size, range(0.01f, 10000.0f, 0.02f, "Box only"));
        v.field("radius", radius, range(0.01f, 1000.0f, 0.01f, "Sphere and capsule"));
        v.field("height", height, range(0.02f, 1000.0f, 0.02f, "Capsule, total height"));
        v.field("offset", offset);
        v.field("trigger", trigger, range(0, 0, 0, "Reports overlaps to scripts without blocking"));
    }
};

// Connects this rigid body to another one, or to the world.
struct Joint {
    static constexpr const char* kName = "Joint";
    enum Type { Ball, Hinge, Fixed, Distance };
    static constexpr const char* kTypes[] = {"Ball", "Hinge", "Fixed", "Distance"};
    int type = Hinge;
    std::string connected;
    Vec3 anchor{};
    Vec3 axis{0.0f, 1.0f, 0.0f};
    bool limited = false;
    float swing = 45.0f;
    float friction = 0.0f;
    float lowerAngle = -90.0f;
    float upperAngle = 90.0f;
    float motorSpeed = 0.0f;
    float motorTorque = 0.0f;
    float length = 0.0f;
    float frequency = 0.0f;
    float damping = 0.5f;
    float breakForce = 0.0f;
    bool collide = false;

    bool broken = false;

    template <class V>
    void reflect(V& v) {
        v.field("type", type, choice(kTypes));
        v.field("connected", connected, tooltip("Name of the other body, siblings first. Empty: the parent, or the world"));
        v.field("anchor", anchor, tooltip("Where the bodies meet, in the space of this entity"));
        v.field("axis", axis, tooltip("Of a hinge, or the direction that the limits of a ball are measured from, in the space of this entity"));
        v.field("limited", limited, tooltip("Hinge and ball. The friction of a ball needs it as well"));
        v.field("swing", swing, range(0.0f, 180.0f, 0.5f, "Ball only. How far it may lean away from its axis. The angles below limit its twist"));
        v.field("friction", friction, range(0.0f, 1e6f, 0.05f, "Ball only. Torque that resists turning"));
        v.field("lowerAngle", lowerAngle, range(-180.0f, 180.0f, 0.5f));
        v.field("upperAngle", upperAngle, range(-180.0f, 180.0f, 0.5f));
        v.field("motorSpeed", motorSpeed, range(-7200.0f, 7200.0f, 1.0f, "Hinge only, degrees per second"));
        v.field("motorTorque", motorTorque, range(0.0f, 1e6f, 0.5f, "Strongest the motor may push. 0 turns it off"));
        v.field("length", length, range(0.0f, 1000.0f, 0.02f, "Distance only. 0 keeps the starting distance"));
        v.field("frequency", frequency, range(0.0f, 30.0f, 0.05f, "Distance only. Spring speed in hertz, 0 is a stiff rod"));
        v.field("damping", damping, range(0.0f, 4.0f, 0.01f, "Spring only. 1 stops without swinging back"));
        v.field("breakForce", breakForce, range(0.0f, 1e7f, 1.0f, "Force in newtons that breaks the joint. 0 never breaks"));
        v.field("collide", collide, tooltip("Let the two connected bodies touch"));
    }
};

struct CharacterController {
    static constexpr const char* kName = "CharacterController";
    float radius = 0.4f;
    float height = 1.8f;
    float maxSlope = 50.0f;
    float gravityScale = 1.0f;
    float pushForce = 4.0f;

    Vec3 velocity{};
    bool grounded = false;
    float submerged = 0.0f;  // Share of the height that is under water.
    bool limp = false;       // A ragdoll moves it.

    template <class V>
    void reflect(V& v) {
        v.field("radius", radius, range(0.05f, 10.0f, 0.01f));
        v.field("height", height, range(0.1f, 20.0f, 0.02f));
        v.field("maxSlope", maxSlope, range(0.0f, 89.0f, 0.5f));
        v.field("gravityScale", gravityScale, range(0.0f, 10.0f, 0.02f));
        v.field("pushForce", pushForce, range(0.0f, 100.0f, 0.1f));
    }
};

// Whoever plays along gets a copy of this entity. Scripts on it and below it read the input of that person.
struct PlayerEntity {
    static constexpr const char* kName = "Player";
    float spacing = 1.5f;

    int number = 0;  // From 1. 0 while nobody plays together.

    template <class V>
    void reflect(V& v) {
        v.field("spacing", spacing, range(0.0f, 100.0f, 0.1f, "Between the places where players start, in meters"));
    }
};

// What is below this entity is only there while the camera is near. See Zones.h in engine/runtime.
struct Zone {
    static constexpr const char* kName = "Zone";
    float distance = 100.0f;

    template <class V>
    void reflect(V& v) {
        v.field("distance", distance, range(1.0f, 10000.0f, 1.0f, "Between the camera and the box around everything in it, in meters"));
    }
};

struct Script {
    static constexpr const char* kName = "Script";
    std::string file;
    Json properties = Json::object();

    Json kept;  // From before it was packed with its zone, for start().
    int instanceRef = -2;
    bool started = false;
    bool failed = false;

    template <class V>
    void reflect(V& v) {
        v.field("file", file, kind(FieldKind::ScriptFile));
    }
};

struct AudioSource {
    static constexpr const char* kName = "AudioSource";
    std::string clip;
    float volume = 0.7f;
    float pitch = 1.0f;
    bool loop = false;
    bool playOnStart = true;
    bool spatial = true;
    float range = 30.0f;
    int group = 0;
    static constexpr const char* kGroups[] = {"Effects", "Music", "Voice", "Ambience", "Interface"};

    template <class V>
    void reflect(V& v) {
        v.field("clip", clip, kind(FieldKind::Sound));
        v.field("volume", volume, orange::range(0.0f, 2.0f, 0.01f));
        v.field("pitch", pitch, orange::range(0.1f, 4.0f, 0.01f));
        v.field("loop", loop);
        v.field("playOnStart", playOnStart);
        v.field("spatial", spatial);
        v.field("range", range, orange::range(0.5f, 1000.0f, 0.2f));
        v.field("group", group, choice(kGroups, "Has its own volume. Music and Ambience get quieter while a Voice speaks"));
    }
};

struct ParticleEmitter {
    static constexpr const char* kName = "ParticleEmitter";
    bool emitting = true;
    float rate = 40.0f;
    float burst = 0.0f;
    float duration = 0.0f;
    float lifetime = 1.5f;
    float lifetimeJitter = 0.3f;
    float speed = 3.0f;
    float speedJitter = 0.3f;
    float spread = 20.0f;
    float radius = 0.1f;
    float gravity = 0.0f;
    float drag = 0.2f;
    float sizeStart = 0.2f;
    float sizeEnd = 0.0f;
    Vec4 colorStart{1.0f, 0.6f, 0.2f, 1.0f};
    Vec4 colorEnd{1.0f, 0.1f, 0.0f, 0.0f};
    float glow = 3.0f;
    bool additive = true;
    bool collide = false;
    float bounce = 0.4f;
    float grip = 0.2f;

    template <class V>
    void reflect(V& v) {
        v.field("emitting", emitting);
        v.field("rate", rate, range(0.0f, 200000.0f, 1.0f, "Particles per second"));
        v.field("burst", burst, range(0.0f, 200000.0f, 1.0f, "Particles released at start"));
        v.field("duration", duration, range(0.0f, 1000.0f, 0.05f, "Seconds to emit for, 0 = forever"));
        v.field("lifetime", lifetime, range(0.01f, 60.0f, 0.02f));
        v.field("lifetimeJitter", lifetimeJitter, range(0.0f, 1.0f, 0.01f));
        v.field("speed", speed, range(0.0f, 200.0f, 0.05f));
        v.field("speedJitter", speedJitter, range(0.0f, 1.0f, 0.01f));
        v.field("spread", spread, range(0.0f, 180.0f, 0.5f, "Cone half angle around local up"));
        v.field("radius", radius, range(0.0f, 100.0f, 0.02f));
        v.field("gravity", gravity, range(-50.0f, 50.0f, 0.05f));
        v.field("drag", drag, range(0.0f, 20.0f, 0.02f));
        v.field("sizeStart", sizeStart, range(0.0f, 50.0f, 0.01f));
        v.field("sizeEnd", sizeEnd, range(0.0f, 50.0f, 0.01f));
        v.field("colorStart", colorStart, kind(FieldKind::Color));
        v.field("colorEnd", colorEnd, kind(FieldKind::Color));
        v.field("glow", glow, range(0.0f, 100.0f, 0.05f));
        v.field("additive", additive);
        v.field("collide", collide, tooltip("Bounce off colliders that stand still. While playing"));
        v.field("bounce", bounce, range(0.0f, 1.0f, 0.01f, "Speed that is left after hitting something. 0 = stay there"));
        v.field("grip", grip, range(0.0f, 1.0f, 0.01f, "Speed along a surface that is lost with each hit"));
    }
};

// Plays clips of an imported model. Sits on the model's root, meshes below it follow.
struct BonePose {
    Vec3 position{};
    Quat rotation{};
    Vec3 scale{1, 1, 1};
};

// Where an Animator is in its graph, see AnimGraph.h.
struct AnimPlayback {
    struct Layer {
        int state = -1;
        int previous = -1;
        float phase = 0;  // 0 to 1 through the state.
        float previousPhase = 0;
        float blend = 1;
        float fade = 0;
        std::vector<BonePose> frozen;  // Taken when a fade was interrupted. Replaces the previous state.
        float frozenWeight = 0;
        bool finished = false;
    };
    std::uint64_t version = 0;
    std::vector<float> values;
    std::vector<float> eased;  // The same, but following within a tenth of a second. Clips are mixed by these.
    std::vector<Layer> layers;
};

struct Animator {
    static constexpr const char* kName = "Animator";
    std::string rig;
    std::string graph;
    std::string clip;
    float speed = 1.0f;
    float fade = 0.2f;
    bool loop = true;
    bool playing = true;

    int current = -1;
    int previous = -1;
    float time = 0.0f;
    float previousTime = 0.0f;
    float blend = 1.0f;
    bool finished = false;
    AnimPlayback playback;

    template <class V>
    void reflect(V& v) {
        v.field("rig", rig, kind(FieldKind::Rig, "The model file the skeleton comes from"));
        v.field("graph", graph, kind(FieldKind::AnimationGraph, "Chooses clips by itself. Without one, the clip below plays"));
        v.field("clip", clip, kind(FieldKind::Clip, "Changing it cross fades to the new clip"));
        v.field("speed", speed, range(-10.0f, 10.0f, 0.01f));
        v.field("fade", fade, range(0.0f, 5.0f, 0.01f, "Seconds to blend between clips"));
        v.field("loop", loop);
        v.field("playing", playing);
    }
};

// Fits the animation of the Animator beside it to the world. See Limbs.h in engine/anim.
struct Limbs {
    static constexpr const char* kName = "Limbs";
    bool feet = true;
    float reach = 0.45f;
    std::string lookAt;
    float lookWeight = 1.0f;
    float lookAngle = 75.0f;
    std::string leftFoot, rightFoot, head;

    template <class V>
    void reflect(V& v) {
        v.field("feet", feet, tooltip("Feet stand on slopes and steps"));
        v.field("reach", reach, range(0.05f, 3.0f, 0.01f, "How far up and down feet look for the ground, in meters"));
        v.field("lookAt", lookAt, tooltip("Name of the entity that the head follows. Scripts can choose something else"));
        v.field("lookWeight", lookWeight, range(0.0f, 1.0f, 0.01f));
        v.field("lookAngle", lookAngle, range(0.0f, 120.0f, 0.5f, "How far the head turns, in degrees"));
        v.field("leftFoot", leftFoot, kind(FieldKind::Bone, "Found by its name if this is empty"));
        v.field("rightFoot", rightFoot, kind(FieldKind::Bone, "Found by its name if this is empty"));
        v.field("head", head, kind(FieldKind::Bone, "Found by its name if this is empty"));
    }
};

// Follows a bone of the Animator on its parent. Put an offset on a child entity.
struct BoneAttachment {
    static constexpr const char* kName = "BoneAttachment";
    std::string bone;
    int node = -1;

    template <class V>
    void reflect(V& v) {
        v.field("bone", bone, kind(FieldKind::Bone));
    }
};

// Ground from a .terrain file. Move and scale it, but do not turn it.
struct Terrain {
    static constexpr const char* kName = "Terrain";
    std::string file;
    std::string ground;
    std::string soil;
    std::string rock;
    std::string top;
    bool castShadows = true;
    bool solid = true;
    float friction = 0.8f;

    template <class V>
    void reflect(V& v) {
        v.field("file", file, kind(FieldKind::TerrainFile, "Heights and painted layers. Edit them in the Terrain panel"));
        v.field("ground", ground, kind(FieldKind::Material, "Layer 1, covers flat land"));
        v.field("soil", soil, kind(FieldKind::Material, "Layer 2"));
        v.field("rock", rock, kind(FieldKind::Material, "Layer 3, covers steep slopes"));
        v.field("top", top, kind(FieldKind::Material, "Layer 4, covers high places"));
        v.field("castShadows", castShadows);
        v.field("solid", solid);
        v.field("friction", friction, range(0.0f, 2.0f, 0.01f));
    }
};

// Plants many copies of something on the ground around this entity. The copies are made when the scene opens and
// are not saved, only the recipe is.
struct Scatter {
    static constexpr const char* kName = "Scatter";
    enum Layer { Any, Ground, Soil, Rock, Top };
    static constexpr const char* kLayers[] = {"Any", "Ground", "Soil", "Rock", "Top"};
    std::string thing;
    std::string material;
    float radius = 40.0f;
    float clearing = 0.0f;
    float spacing = 4.0f;
    float coverage = 0.6f;
    float clumps = 0.5f;
    int layer = Any;
    float maxSlope = 35.0f;
    float minScale = 0.8f;
    float maxScale = 1.3f;
    float followGround = 0.0f;
    float sink = 0.05f;
    float seed = 1.0f;
    bool solid = true;
    bool castShadows = true;
    bool underwater = false;

    bool operator==(const Scatter&) const = default;

    template <class V>
    void reflect(V& v) {
        v.field("thing", thing, kind(FieldKind::Thing, "What to plant: a prefab, a model or a mesh"));
        v.field("material", material, kind(FieldKind::Material, "Leave empty to keep the materials of the thing"));
        v.field("radius", radius, range(1.0f, 2000.0f, 0.5f));
        v.field("clearing", clearing, range(0.0f, 2000.0f, 0.5f, "Nothing grows this close to the middle"));
        v.field("spacing", spacing, range(0.2f, 200.0f, 0.05f, "Meters between two places"));
        v.field("coverage", coverage, range(0.0f, 1.0f, 0.005f, "Share of the places that are used"));
        v.field("clumps", clumps, range(0.0f, 1.0f, 0.005f, "0 spreads things evenly, 1 leaves clearings"));
        v.field("layer", layer, choice(kLayers, "Only where a terrain is painted with this layer"));
        v.field("maxSlope", maxSlope, range(0.0f, 90.0f, 0.5f, "Degrees"));
        v.field("minScale", minScale, range(0.01f, 100.0f, 0.01f));
        v.field("maxScale", maxScale, range(0.01f, 100.0f, 0.01f));
        v.field("followGround", followGround, range(0.0f, 1.0f, 0.01f, "0 stands upright, 1 leans with the slope"));
        v.field("sink", sink, range(-10.0f, 10.0f, 0.01f, "How deep it stands in the ground"));
        v.field("seed", seed, range(0.0f, 100000.0f, 1.0f));
        v.field("solid", solid, range(0, 0, 0, "Use the colliders of the thing. A plain mesh collides with its triangles"));
        v.field("castShadows", castShadows);
        v.field("underwater", underwater, range(0, 0, 0, "Also on the ground of lakes"));
    }
};

// A smooth line through its children, for roads, fences, rails, cameras and patrols. See Path in the scripts.
struct Path {
    static constexpr const char* kName = "Path";
    bool closed = false;
    bool onGround = true;
    std::string thing;
    std::string material;
    float spacing = 3.0f;
    bool join = false;
    float side = 0.0f;
    float turn = 0.0f;
    float width = 0.0f;
    std::string surface;
    float lift = 0.04f;
    bool solid = true;

    bool operator==(const Path&) const = default;

    template <class V>
    void reflect(V& v) {
        v.field("closed", closed, range(0, 0, 0, "The end leads back to the start"));
        v.field("onGround", onGround, range(0, 0, 0, "What lies along it stands on the terrain, whatever the height of the points"));
        v.field("thing", thing, kind(FieldKind::Thing, "What to put along it: a prefab, a model or a mesh. Its -Z side looks along the path"));
        v.field("material", material, kind(FieldKind::Material, "Leave empty to keep the materials of the thing"));
        v.field("spacing", spacing, range(0.1f, 500.0f, 0.05f, "Meters from one to the next"));
        v.field("join", join, range(0, 0, 0, "Each one reaches to the next, as for fences and rails. The thing should be as long as the spacing, along Z"));
        v.field("side", side, range(-100.0f, 100.0f, 0.05f, "Meters to the right of the line"));
        v.field("turn", turn, range(-180.0f, 180.0f, 1.0f, "Degrees"));
        v.field("width", width, range(0.0f, 100.0f, 0.05f, "Of a road along the path. 0 for none"));
        v.field("surface", surface, kind(FieldKind::Material, "Of the road"));
        v.field("lift", lift, range(-1.0f, 5.0f, 0.005f, "How far the road lies above the ground"));
        v.field("solid", solid, range(0, 0, 0, "The road and the things have colliders"));
    }
};

// Lays a material over whatever is inside a box: dirt, signs, bullet holes. The box has the size of the scale, and the
// picture faces up along its Y axis.
struct Decal {
    static constexpr const char* kName = "Decal";
    std::string material;
    float opacity = 1.0f;
    float maxAngle = 60.0f;
    float order = 0.0f;
    float life = 0.0f;
    float fade = 1.0f;
    // Not saved. A size in the world, for decals stuck to things that are stretched.
    float age = 0.0f;
    Vec3 fixed{};

    template <class V>
    void reflect(V& v) {
        v.field("material", material, kind(FieldKind::Material, "The alpha of its color texture is the shape"));
        v.field("opacity", opacity, range(0.0f, 1.0f, 0.005f));
        v.field("maxAngle", maxAngle, range(0.0f, 180.0f, 0.5f, "Surfaces turned away further than this stay clean"));
        v.field("order", order, range(-1000.0f, 1000.0f, 1.0f, "Higher ones cover lower ones"));
        v.field("life", life, range(0.0f, 10000.0f, 0.1f, "Seconds until it disappears in a game. 0 stays"));
        v.field("fade", fade, range(0.0f, 100.0f, 0.05f, "Seconds it takes to fade at the end of its life"));
    }
};

// A lake or a sea. Things with a body float on the waves that are drawn.
struct Water {
    static constexpr const char* kName = "Water";
    float width = 200.0f;
    float length = 200.0f;
    Vec3 color{0.35f, 0.72f, 0.75f};
    float clarity = 4.0f;
    float waveHeight = 0.35f;
    float waveLength = 14.0f;
    float waveDirection = 30.0f;
    float waveSpeed = 1.0f;
    float spread = 1.0f;
    float choppiness = 0.8f;
    float ripples = 0.25f;
    float roughness = 0.06f;
    float foam = 1.0f;
    float caustics = 0.6f;

    template <class V>
    void reflect(V& v) {
        v.field("width", width, range(0.5f, 20000.0f, 0.5f, "Meters along X"));
        v.field("length", length, range(0.5f, 20000.0f, 0.5f, "Meters along Z"));
        v.field("color", color, kind(FieldKind::Color, "What white things look like through a stretch of water as long as its clarity"));
        v.field("clarity", clarity, range(0.05f, 200.0f, 0.02f, "Meters"));
        v.field("waveHeight", waveHeight, range(0.0f, 20.0f, 0.005f));
        v.field("waveLength", waveLength, range(0.2f, 400.0f, 0.05f, "Meters between the largest waves"));
        v.field("waveDirection", waveDirection, range(-360.0f, 360.0f, 1.0f));
        v.field("waveSpeed", waveSpeed, range(0.0f, 5.0f, 0.01f));
        v.field("spread", spread, range(0.0f, 3.0f, 0.01f, "How much the directions of the waves differ"));
        v.field("choppiness", choppiness, range(0.0f, 1.5f, 0.01f, "Sharp crests"));
        v.field("ripples", ripples, range(0.0f, 2.0f, 0.005f, "Small structure on the waves"));
        v.field("roughness", roughness, range(0.02f, 0.4f, 0.002f));
        v.field("foam", foam, range(0.0f, 4.0f, 0.01f));
        v.field("caustics", caustics, range(0.0f, 2.0f, 0.01f, "Patterns of sunlight on the ground"));
    }
};

// A cutscene or any other choreography: values of components over time, camera shots, clips, sounds, subtitles and
// calls into scripts. Edited in the Sequencer panel, played by Sequence.cpp.
struct Sequence {
    static constexpr const char* kName = "Sequence";
    float length = 5.0f;
    float speed = 1.0f;
    bool playOnStart = false;
    bool loop = false;
    Json tracks = Json::array();

    float time = 0.0f;
    bool playing = false;
    bool fresh = false;  // Has not shown its first frame yet.

    template <class V>
    void reflect(V& v) {
        v.field("length", length, range(0.05f, 3600.0f, 0.05f, "Seconds"));
        v.field("speed", speed, range(0.0f, 20.0f, 0.01f));
        v.field("playOnStart", playOnStart);
        v.field("loop", loop);
    }
};

// Finds the places in a box where agents can walk, when the game starts. One per scene.
struct NavArea {
    static constexpr const char* kName = "NavArea";
    Vec3 size{60, 20, 60};
    float cell = 0.25f;
    float agentRadius = 0.35f;
    float agentHeight = 1.8f;
    float stepHeight = 0.35f;
    float maxSlope = 45.0f;
    float maxWater = 0.6f;

    template <class V>
    void reflect(V& v) {
        v.field("size", size, range(1.0f, 1000.0f, 0.5f));
        v.field("cell", cell, range(0.05f, 5.0f, 0.01f, "Smaller finds narrower ways and takes longer"));
        v.field("agentRadius", agentRadius, range(0.05f, 5.0f, 0.01f));
        v.field("agentHeight", agentHeight, range(0.1f, 20.0f, 0.02f));
        v.field("stepHeight", stepHeight, range(0.0f, 5.0f, 0.01f));
        v.field("maxSlope", maxSlope, range(0.0f, 80.0f, 0.5f));
        v.field("maxWater", maxWater, range(0.0f, 1000.0f, 0.05f, "Deepest water that agents walk through"));
    }
};

// Walks to where a script sends it, around obstacles and other agents.
struct NavAgent {
    static constexpr const char* kName = "NavAgent";
    enum State { Idle, Waiting, Walking, Arrived };
    float speed = 3.5f;
    float acceleration = 14.0f;
    float turnSpeed = 540.0f;
    float radius = 0.35f;
    float stopDistance = 0.2f;
    bool avoid = true;

    int state = Idle;
    Vec3 target{};
    std::vector<Vec3> path;
    std::size_t corner = 0;
    bool complete = false;  // Whether the target can be reached.
    bool partial = false;   // The path is only the first part of the way.
    Vec3 velocity{};
    float stuck = 0;
    float lift = 0;  // Height of the origin above the ground.

    template <class V>
    void reflect(V& v) {
        v.field("speed", speed, range(0.0f, 100.0f, 0.02f));
        v.field("acceleration", acceleration, range(0.1f, 500.0f, 0.1f));
        v.field("turnSpeed", turnSpeed, range(0.0f, 5000.0f, 1.0f, "Degrees per second. 0 leaves the rotation alone"));
        v.field("radius", radius, range(0.05f, 5.0f, 0.01f, "Distance kept from other agents"));
        v.field("stopDistance", stopDistance, range(0.0f, 50.0f, 0.01f));
        v.field("avoid", avoid);
    }
};

// Every component except the always present Info and Transform.
// How much of each shape key of a mesh is shown, from 0 to 1. Clips of the model add to it. It also counts for parts
// right below, which a mesh with several materials is made of.
struct ShapeKeys {
    static constexpr const char* kName = "ShapeKeys";
    std::vector<std::pair<std::string, float>> values;  // By name, in the order of the alphabet.

    template <class V>
    void reflect(V& v) {
        for (auto& [name, value] : values) v.field(name.c_str(), value, range(0.0f, 1.0f, 0.005f));
    }
};

template <class... Ts>
struct TypeList {};
using OptionalComponents = TypeList<MeshRenderer, Light, Camera, RigidBody, Collider, CharacterController, Script,
                                    AudioSource, ParticleEmitter, Animator, ShapeKeys, Limbs, BoneAttachment, Joint, Terrain, Scatter, Path, Decal, Water, Sequence, NavArea, NavAgent, Zone, PlayerEntity>;

template <class Fn, class... Ts>
void forEachType(TypeList<Ts...>, Fn&& fn) {
    (fn.template operator()<Ts>(), ...);
}

struct Environment {
    Vec3 skyTop{0.10f, 0.22f, 0.48f};
    Vec3 skyHorizon{0.55f, 0.66f, 0.80f};
    Vec3 ground{0.16f, 0.14f, 0.12f};
    float skyIntensity = 1.0f;
    float ambient = 1.0f;
    Vec3 fogColor{0.55f, 0.64f, 0.76f};
    float fogDensity = 0.004f;
    float fogHeight = 0.08f;
    float fogLight = 1.0f;
    float windSpeed = 0.35f;
    float windDirection = 30.0f;
    float exposure = 1.0f;
    float eyeAdaptation = 0.0f;
    float eyeSpeed = 1.0f;
    float bloom = 0.06f;
    float aoStrength = 1.0f;
    float aoRadius = 0.6f;
    float bounce = 1.0f;
    float bounceDistance = 32.0f;
    float vignette = 0.25f;
    float saturation = 1.05f;
    float shadowDistance = 90.0f;
    Vec3 gravity{0.0f, -14.0f, 0.0f};

    template <class V>
    void reflect(V& v) {
        v.field("skyTop", skyTop, kind(FieldKind::Color));
        v.field("skyHorizon", skyHorizon, kind(FieldKind::Color));
        v.field("ground", ground, kind(FieldKind::Color));
        v.field("skyIntensity", skyIntensity, range(0.0f, 20.0f, 0.01f));
        v.field("ambient", ambient, range(0.0f, 5.0f, 0.01f));
        v.field("fogColor", fogColor, kind(FieldKind::Color));
        v.field("fogDensity", fogDensity, range(0.0f, 1.0f, 0.0005f));
        v.field("fogLight", fogLight, range(0.0f, 10.0f, 0.01f, "How bright the sun and lamps shine in fog. Shadows cut shafts into it"));
        v.field("windSpeed", windSpeed, range(0.0f, 2.0f, 0.005f, "Moves grass"));
        v.field("windDirection", windDirection, range(-360.0f, 360.0f, 1.0f));
        v.field("fogHeight", fogHeight, range(0.0f, 2.0f, 0.002f, "Falloff with height"));
        v.field("exposure", exposure, range(0.01f, 20.0f, 0.01f));
        v.field("eyeAdaptation", eyeAdaptation, range(0.0f, 1.0f, 0.01f, "How far the exposure follows the light in view. Needs bloom"));
        v.field("eyeSpeed", eyeSpeed, range(0.05f, 20.0f, 0.02f));
        v.field("bloom", bloom, range(0.0f, 1.0f, 0.002f));
        v.field("aoStrength", aoStrength, range(0.0f, 4.0f, 0.01f));
        v.field("aoRadius", aoRadius, range(0.05f, 5.0f, 0.01f));
        v.field("bounce", bounce, range(0.0f, 4.0f, 0.01f, "Sunlight that surfaces reflect onto each other"));
        v.field("bounceDistance", bounceDistance, range(8.0f, 200.0f, 0.5f, "How far from the camera light bounces. Smaller is more precise"));
        v.field("vignette", vignette, range(0.0f, 1.0f, 0.01f));
        v.field("saturation", saturation, range(0.0f, 2.0f, 0.01f));
        v.field("shadowDistance", shadowDistance, range(5.0f, 1000.0f, 0.5f));
        v.field("gravity", gravity);
    }
};

}  // namespace orange
