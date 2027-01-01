#pragma once

#include <functional>
#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "engine/physics/BodyTree.h"
#include "engine/physics/CollisionMesh.h"
#include "engine/scene/Scene.h"

namespace orange {

class AssetLibrary;
struct ParticleSurface;

struct RayHit {
    Entity entity = kNoEntity;
    Vec3 point{};
    Vec3 normal{};
    float distance = 0.0f;
};

struct CollisionEvent {
    Entity a = kNoEntity;
    Entity b = kNoEntity;
    bool trigger = false;
    bool begin = true;
    Vec3 point{};
    float impulse = 0.0f;
};

struct PhysicsStats {
    int bodies = 0;
    int awake = 0;
    int pairs = 0;
    int contacts = 0;
};

// Deterministic rigid body simulation. Single threaded, fixed step, no hash iteration in the solver:
// the same scene and inputs give the same result on the same build.
class PhysicsWorld {
public:
    double time = 0;  // Of the game, for the waves that things float on.

    // Mesh colliders need the asset library. Without one they fall back to their box size.
    void start(Scene& scene, AssetLibrary* assets = nullptr);
    void stop();
    void step(Scene& scene, float dt);
    // Gives new bodies and joints their place now, not with the next step.
    void refresh(Scene& scene) { sync(scene); }

    bool raycast(const Vec3& origin, const Vec3& direction, float maxDistance, RayHit& hit, Entity ignore = kNoEntity) const;
    // Only things that counts() agrees to.
    bool raycast(const Vec3& origin, const Vec3& direction, float maxDistance, RayHit& hit, const std::function<bool(Entity)>& counts) const;
    // For sound: only what stands still or is moved on purpose counts, not characters and loose things.
    float wallDistance(const Vec3& origin, const Vec3& direction, float maxDistance) const;
    // For particles: the flat piece that a ray meets, of things that stand still or are moved on purpose. It is
    // the whole side of a box, and of anything else as much as lies flat. Known ones are not measured again.
    bool surface(const Vec3& origin, const Vec3& direction, float maxDistance, const std::vector<ParticleSurface>* known, ParticleSurface& out) const;
    // Nothing solid between two points, except right at the second one, where a sound may sit in its own box.
    bool openBetween(const Vec3& a, const Vec3& b) const;
    void overlapSphere(const Vec3& center, float radius, std::vector<Entity>& out) const;

    void setVelocity(Entity e, const Vec3& velocity);
    Vec3 velocity(Entity e) const;
    Vec3 angularVelocity(Entity e) const;
    void setAngularVelocity(Entity e, const Vec3& velocity);
    void applyImpulse(Entity e, const Vec3& impulse, const Vec3* point = nullptr);
    void teleport(Scene& scene, Entity e);
    // For tests and debugging: degrees between the axes of a joint, and meters between its two ends.
    float jointLean(Entity e) const;
    float jointGap(Entity e) const;

    // Slides a CharacterController by (velocity * dt), resolving collisions.
    void moveCharacter(Scene& scene, Entity e, float dt);

    const std::vector<CollisionEvent>& events() const { return events_; }
    const PhysicsStats& stats() const { return stats_; }
    std::size_t bodyCount() const { return bodies_.size(); }

private:
    template <class Counts>
    bool nearest(const Vec3& origin, const Vec3& direction, float maxDistance, RayHit& hit, const Counts& counts) const;
    friend class NavMap;  // Looks at the static bodies.
    struct Body {
        Entity entity = kNoEntity;
        int type = RigidBody::Static;
        int shape = Collider::Box;
        const CollisionMesh* mesh = nullptr;  // Set only for shape Mesh.
        Vec3 meshScale{1, 1, 1};
        bool trigger = false;
        bool character = false;
        int group = 0;  // Bodies of one group pass through each other. 0 is none.
        bool lockRotation = false;
        Vec3 half{0.5f, 0.5f, 0.5f};
        float radius = 0.5f;      // Sphere and capsule.
        float halfSegment = 0.0f;  // Capsule, along local Y.
        Vec3 offset{};             // Scaled collider offset in body space.
        Vec3 position{};           // Collider center in world space.
        Quat rotation{};
        Vec3 velocity{};
        Vec3 angular{};
        float invMass = 0.0f;
        Vec3 invInertia{};
        float friction = 0.6f;
        float restitution = 0.0f;
        float linearDamping = 0.0f;
        float angularDamping = 0.0f;
        float gravityScale = 1.0f;
        float buoyancy = 2.0f;
        float sleepTime = 0.0f;
        bool asleep = false;
        bool written = false;  // The entity knows where it fell asleep.
        Vec3 aabbMin{};
        Vec3 aabbMax{};
        int leaf = -1;         // In the tree.
        bool settled = false;  // Has not moved since the last search for pairs, and does not move by itself.
    };

    // What the solver needs of a body, close together. Each island has its own, also of the ground it stands on, so that
    // islands can be solved at the same time.
    struct alignas(64) Mover {
        Vec3 velocity{};
        Vec3 angular{};
        Vec3 inertia[3];  // The inverse, in world space.
        float invMass = 0.0f;
        Quat rotation{};
        Quat startRotation{};
        Vec3 position{};
        Vec3 deltaPosition{};
        Vec3 startPosition{};
        Vec3 invInertia{};
        float gravityScale = 0.0f;
        float linearDamping = 0.0f;
        float angularDamping = 0.0f;
        int body = -1;
        bool falls = false;  // Pushed by gravity and by others.
        bool moves = false;
    };

    struct JointState {
        Entity entity = kNoEntity;
        Entity other = kNoEntity;
        int a = -1;  // Body index, -1 is the world.
        int b = 0;
        Joint def;
        Vec3 anchorA{}, anchorB{};  // In body space.
        Vec3 axisA{}, axisB{};
        Quat reference{};
        float restLength = 0;
        Vec3 linear{}, angular{};  // Accumulated impulses.
        float motor = 0, lower = 0, upper = 0;
        float peak = 0;
        bool broken = false;
    };

    struct ContactPoint {
        Vec3 position{};
        float separation = 0.0f;
        float normalImpulse = 0.0f;
        float tangentImpulse[2] = {0.0f, 0.0f};
        float maxImpulse = 0.0f;
        Vec3 rA{}, rB{};
        float adjusted = 0.0f;
        float normalMass = 0.0f;
        float tangentMass[2] = {0.0f, 0.0f};
        float approach = 0.0f;
    };

    struct Manifold {
        int a = 0;
        int b = 0;
        std::uint64_t key = 0;
        int part = 0;  // One pair has several manifolds when a body touches a mesh in more than one direction.
        Vec3 normal{};  // From a to b.
        Vec3 tangent[2];
        int count = 0;
        ContactPoint points[4];
        float friction = 0.0f;
        float restitution = 0.0f;
    };

    void sync(Scene& scene);
    bool wanted(Scene& scene, Entity e) const;
    static void carryOver(const Body& old, Body& body);  // How it moves, for a body that was built anew.
    void rebuild(Scene& scene);
    void update(Scene& scene, const std::vector<Entity>& changed);
    void buildBody(Scene& scene, Entity e, Body& body) const;
    static void updateBounds(Body& body, float margin);
    static bool collide(const Body& a, const Body& b, Manifold& m, float margin);
    // Appends every manifold of a pair. Same as collide() except for meshes.
    static bool collideAll(const Body& a, const Body& b, std::vector<Manifold>& out, float margin);
    static void collideMesh(const Body& mesh, const Body& other, bool flip, std::vector<Manifold>& out, float margin);
    // Keeps at most four points: the deepest and the ones that span the largest area.
    static void reduce(Manifold& m, const Vec3* points, const float* separations, int count);
    void broadphase();
    // Tells the tree where a body is, now that it was moved.
    void track(Body& body);
    // Bodies whose boxes may touch this one, in the order of bodies_, so that results do not depend on the tree.
    void near(const Vec3& low, const Vec3& high, std::vector<int>& out) const;
    // Bodies that touch each other, directly or through others. Islands do not know of each other while they are solved.
    struct Link {
        int item = 0;  // In manifolds_ or joints_.
        int a = 0;     // In movers_.
        int b = 0;
    };
    struct Island {
        int movers = 0, moversEnd = 0;
        int contacts = 0, contactsEnd = 0;
        int joints = 0, jointsEnd = 0;
    };

    void collidePairs(float dt);
    const Manifold* findOld(std::uint64_t key) const;  // The first one of this pair in previous_.
    void solve(float dt, const Vec3& gravity);
    void findIslands();
    void solveIsland(const Island& island, float dt, const Vec3& gravity);
    // Sorts them by color. Returns where those without one begin.
    int colorContacts(const Island& island, std::vector<int>& ends);
    static Mover moverOf(const Body& body, int index);
    static void advance(Mover& mover, float h);
    void floatBodies(Scene& scene, float dt);
    void updateSleep(float dt);
    void syncJoints(Scene& scene);
    bool jointActive(const JointState& joint) const;
    static void warmStartJoint(JointState& joint, Mover& a, Mover& b);
    static void solveJoint(JointState& joint, Mover& a, Mover& b, float h, bool useBias, float biasRate, float massScale, float impulseScale);
    void breakJoints(Scene& scene);
    Body* bodyOf(Entity e);
    const Body* bodyOf(Entity e) const;
    static bool rayBody(const Body& body, const Vec3& origin, const Vec3& direction, float maxDistance, RayHit& hit);
    static Vec3 applyInverseInertia(const Body& b, const Vec3& v);
    static void cacheInertia(Mover& b);
    static Vec3 inverseInertia(const Mover& b, const Vec3& v) { return b.inertia[0] * v.x + b.inertia[1] * v.y + b.inertia[2] * v.z; }
    void wake(Body& b) const;

    std::vector<Body> bodies_;
    std::unordered_map<Entity, int> index_;
    BodyTree tree_;
    std::vector<int> candidates_;
    std::vector<std::pair<int, int>> pairs_;
    std::vector<std::pair<int, int>> keptPairs_;
    std::vector<Manifold> manifolds_;
    std::vector<Manifold> previous_;
    std::vector<std::uint64_t> triggers_;
    std::vector<std::uint64_t> previousTriggers_;
    std::vector<CollisionEvent> events_;
    std::vector<JointState> joints_;
    std::vector<std::uint64_t> unlinked_;  // Pairs that a joint keeps from colliding, sorted.
    Body ground_;
    std::vector<Manifold> found_;
    std::vector<std::pair<std::uint64_t, int>> oldKeys_;  // Sorted, to find a pair in previous_.
    // The search for contacts, a few pairs at a time.
    struct Found {
        int count = 0;
        bool resting = false;
        bool touching = false;
    };
    struct Piece {
        std::vector<Manifold> manifolds;
        std::vector<std::pair<int, int>> pairs;
    };
    std::vector<Piece> pieces_;
    std::vector<Found> foundPairs_;
    std::vector<Mover> movers_;
    std::vector<Link> contactLinks_;
    std::vector<Link> jointLinks_;
    std::vector<Island> islands_;
    AssetLibrary* assets_ = nullptr;
    bool hasMeshes_ = false;
    std::array<std::uint64_t, 7> versions_{};  // Of the changes that sync has seen. All 0: none yet.
    bool jointsStale_ = false;
    std::vector<Entity> changed_;
    PhysicsStats stats_;
};

}  // namespace orange
