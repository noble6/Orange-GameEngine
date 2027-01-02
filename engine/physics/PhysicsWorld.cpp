#include "engine/physics/PhysicsWorld.h"

#include "engine/fx/ParticleSystem.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <numeric>

#include "engine/assets/AssetLibrary.h"
#include "engine/core/CpuProfiler.h"
#include "engine/core/Jobs.h"
#include "engine/water/Water.h"
#include "engine/core/Calc.h"

namespace orange {
namespace {

constexpr int kSubsteps = 4;
constexpr int kBigIsland = 256;  // Contacts, from which on an island is worth several threads.
constexpr float kMargin = 0.02f;
constexpr float kSlop = 0.004f;
constexpr float kMaxPushSpeed = 4.0f;
constexpr float kSleepSpeed = 0.06f;
constexpr float kSleepDelay = 0.5f;

float component(const Vec3& v, int i) {
    return i == 0 ? v.x : (i == 1 ? v.y : v.z);
}

float& component(Vec3& v, int i) {
    return i == 0 ? v.x : (i == 1 ? v.y : v.z);
}

Vec3 unit(int i) {
    return Vec3{i == 0 ? 1.0f : 0.0f, i == 1 ? 1.0f : 0.0f, i == 2 ? 1.0f : 0.0f};
}

void closestSegments(const Vec3& p1, const Vec3& d1, const Vec3& p2, const Vec3& d2, float& s, float& t) {
    const Vec3 r = p1 - p2;
    const float a = dot(d1, d1);
    const float e = dot(d2, d2);
    const float f = dot(d2, r);
    s = t = 0.0f;
    if (a < 1e-10f && e < 1e-10f) return;
    if (a < 1e-10f) {
        t = std::clamp(f / e, 0.0f, 1.0f);
        return;
    }
    const float c = dot(d1, r);
    if (e < 1e-10f) {
        s = std::clamp(-c / a, 0.0f, 1.0f);
        return;
    }
    const float b = dot(d1, d2);
    const float denom = a * e - b * b;
    s = denom > 1e-8f ? std::clamp((b * f - c * e) / denom, 0.0f, 1.0f) : 0.5f;
    t = (b * s + f) / e;
    if (t < 0.0f) {
        t = 0.0f;
        s = std::clamp(-c / a, 0.0f, 1.0f);
    } else if (t > 1.0f) {
        t = 1.0f;
        s = std::clamp((b - c) / a, 0.0f, 1.0f);
    }
}

// Signed distance from a local point to a box, with the surface normal.
float pointBox(const Vec3& p, const Vec3& half, Vec3& normal) {
    const Vec3 clamped = minVec(maxVec(p, -half), half);
    const Vec3 d = p - clamped;
    const float sq = lengthSquared(d);
    if (sq > 1e-12f) {
        const float l = std::sqrt(sq);
        normal = d * (1.0f / l);
        return l;
    }
    int axis = 0;
    float best = -std::numeric_limits<float>::max();
    for (int i = 0; i < 3; ++i) {
        const float depth = std::fabs(component(p, i)) - component(half, i);
        if (depth > best) {
            best = depth;
            axis = i;
        }
    }
    normal = unit(axis) * (component(p, axis) >= 0.0f ? 1.0f : -1.0f);
    return best;
}

std::uint64_t pairKey(Entity a, Entity b) {
    return a < b ? (static_cast<std::uint64_t>(a) << 32) | b : (static_cast<std::uint64_t>(b) << 32) | a;
}

}  // namespace

Vec3 PhysicsWorld::applyInverseInertia(const Body& b, const Vec3& v) {
    return rotate(b.rotation, rotate(conjugate(b.rotation), v) * b.invInertia);
}

void PhysicsWorld::cacheInertia(Mover& b) {
    if (b.invMass == 0) return;  // Stays zero.
    const Vec3 x = rotate(b.rotation, Vec3{1, 0, 0});
    const Vec3 y = rotate(b.rotation, Vec3{0, 1, 0});
    const Vec3 z = rotate(b.rotation, Vec3{0, 0, 1});
    const Vec3 k = b.invInertia;
    b.inertia[0] = x * (x.x * k.x) + y * (y.x * k.y) + z * (z.x * k.z);
    b.inertia[1] = x * (x.y * k.x) + y * (y.y * k.y) + z * (z.y * k.z);
    b.inertia[2] = x * (x.z * k.x) + y * (y.z * k.y) + z * (z.z * k.z);
}

void PhysicsWorld::wake(Body& b) const {
    if (b.type == RigidBody::Dynamic) {
        b.asleep = false;
        b.sleepTime = 0.0f;
    }
}

PhysicsWorld::Body* PhysicsWorld::bodyOf(Entity e) {
    const auto it = index_.find(e);
    return it != index_.end() ? &bodies_[static_cast<std::size_t>(it->second)] : nullptr;
}

const PhysicsWorld::Body* PhysicsWorld::bodyOf(Entity e) const {
    const auto it = index_.find(e);
    return it != index_.end() ? &bodies_[static_cast<std::size_t>(it->second)] : nullptr;
}

void PhysicsWorld::updateBounds(Body& b, float margin) {
    Vec3 extent;
    if (b.mesh != nullptr) {
        const Vec3 p = b.mesh->boundsMin() * b.meshScale;
        const Vec3 q = b.mesh->boundsMax() * b.meshScale;
        const Vec3 half = maxVec(p, q) * 0.5f - minVec(p, q) * 0.5f;
        const Vec3 x = rotate(b.rotation, Vec3{half.x, 0, 0});
        const Vec3 y = rotate(b.rotation, Vec3{0, half.y, 0});
        const Vec3 z = rotate(b.rotation, Vec3{0, 0, half.z});
        const Vec3 center = b.position + rotate(b.rotation, (p + q) * 0.5f);
        extent = Vec3{std::fabs(x.x) + std::fabs(y.x) + std::fabs(z.x) + margin, std::fabs(x.y) + std::fabs(y.y) + std::fabs(z.y) + margin,
                      std::fabs(x.z) + std::fabs(y.z) + std::fabs(z.z) + margin};
        b.aabbMin = center - extent;
        b.aabbMax = center + extent;
        return;
    }
    if (b.shape == Collider::Box) {
        const Vec3 x = rotate(b.rotation, Vec3{b.half.x, 0, 0});
        const Vec3 y = rotate(b.rotation, Vec3{0, b.half.y, 0});
        const Vec3 z = rotate(b.rotation, Vec3{0, 0, b.half.z});
        extent = Vec3{std::fabs(x.x) + std::fabs(y.x) + std::fabs(z.x), std::fabs(x.y) + std::fabs(y.y) + std::fabs(z.y),
                      std::fabs(x.z) + std::fabs(y.z) + std::fabs(z.z)};
    } else {
        const Vec3 y = rotate(b.rotation, Vec3{0, b.halfSegment, 0});
        extent = Vec3{std::fabs(y.x) + b.radius, std::fabs(y.y) + b.radius, std::fabs(y.z) + b.radius};
    }
    extent += Vec3{margin, margin, margin};
    b.aabbMin = b.position - extent;
    b.aabbMax = b.position + extent;
}

void PhysicsWorld::buildBody(Scene& scene, Entity e, Body& body) const {
    const Transform& t = scene.transform(e);
    const RigidBody* rb = scene.get<RigidBody>(e);
    const Collider* col = scene.get<Collider>(e);
    const CharacterController* cc = scene.get<CharacterController>(e);

    Vec3 position;
    Quat rotation;
    Vec3 scale;
    decomposeTransform(t.world, position, rotation, scale);
    const Vec3 signedScale = scale;
    scale = Vec3{std::fabs(scale.x), std::fabs(scale.y), std::fabs(scale.z)};

    body.entity = e;
    const Terrain* terrain = scene.get<Terrain>(e);
    const TerrainAsset* land = terrain != nullptr && terrain->solid && assets_ != nullptr ? assets_->terrain(terrain->file) : nullptr;
    if (land != nullptr) {
        body.type = RigidBody::Static;
        body.shape = Collider::Mesh;
        body.mesh = land->collision.get();
        body.meshScale = signedScale;
        body.friction = terrain->friction;
        body.rotation = rotation;
        body.position = position;
        updateBounds(body, kMargin);
        return;
    }
    if (cc != nullptr) {
        body.type = RigidBody::Kinematic;
        body.character = true;
        body.shape = Collider::Capsule;
        body.radius = cc->radius;
        body.halfSegment = std::max(0.0f, cc->height * 0.5f - cc->radius);
        body.offset = Vec3{0, cc->height * 0.5f, 0};  // Character origin is at the feet.
        rotation = Quat{};
    } else {
        body.type = rb != nullptr ? rb->type : static_cast<int>(RigidBody::Static);
        body.shape = col->shape;
        body.trigger = col->trigger;
        body.group = col->group;
        body.offset = col->offset * scale;
        body.half = maxVec(col->size * scale * 0.5f, Vec3{0.001f, 0.001f, 0.001f});
        if (body.shape == Collider::Mesh) {
            const MeshRenderer* renderer = scene.get<MeshRenderer>(e);
            const CollisionMesh* mesh = assets_ != nullptr && renderer != nullptr ? assets_->collision(renderer->mesh) : nullptr;
            if (mesh != nullptr && body.type != RigidBody::Dynamic && !mesh->empty()) {
                body.mesh = mesh;
                body.meshScale = signedScale;
            } else {
                body.shape = Collider::Box;
                if (mesh != nullptr) {
                    body.half = maxVec((mesh->boundsMax() - mesh->boundsMin()) * scale * 0.5f, Vec3{0.001f, 0.001f, 0.001f});
                    body.offset = (col->offset + (mesh->boundsMax() + mesh->boundsMin()) * 0.5f) * signedScale;
                }
            }
        }
        const float radial = body.shape == Collider::Sphere ? std::max({scale.x, scale.y, scale.z}) : std::max(scale.x, scale.z);
        body.radius = std::max(0.001f, col->radius * radial);
        body.halfSegment = body.shape == Collider::Capsule ? std::max(0.0f, col->height * scale.y * 0.5f - body.radius) : 0.0f;
    }
    body.rotation = rotation;
    body.position = position + rotate(rotation, body.offset);

    if (rb != nullptr) {
        body.friction = rb->friction;
        body.restitution = rb->restitution;
        body.linearDamping = rb->linearDamping;
        body.angularDamping = rb->angularDamping;
        body.gravityScale = rb->gravityScale;
        body.buoyancy = rb->buoyancy;
        body.lockRotation = rb->lockRotation;
        if (body.type == RigidBody::Dynamic) {
            const float m = std::max(rb->mass, 0.001f);
            body.invMass = 1.0f / m;
            Vec3 inertia;
            if (body.shape == Collider::Box) {
                const Vec3 s = body.half * 2.0f;
                inertia = Vec3{s.y * s.y + s.z * s.z, s.x * s.x + s.z * s.z, s.x * s.x + s.y * s.y} * (m / 12.0f);
            } else {
                // Capsule as cylinder plus sphere. A zero length segment reduces to a solid sphere.
                const float r = body.radius;
                const float h = body.halfSegment * 2.0f;
                const float cylinder = h * r * r;
                const float sphere = 4.0f / 3.0f * r * r * r;
                const float mc = m * cylinder / (cylinder + sphere);
                const float ms = m - mc;
                const float iy = mc * r * r * 0.5f + ms * 0.4f * r * r;
                const float ix = mc * (h * h / 12.0f + r * r / 4.0f) + ms * (0.4f * r * r + h * h / 4.0f + 3.0f / 8.0f * h * r);
                inertia = Vec3{ix, iy, ix};
            }
            if (!body.lockRotation) {
                body.invInertia = Vec3{1.0f / inertia.x, 1.0f / inertia.y, 1.0f / inertia.z};
            }
        }
    }
    updateBounds(body, kMargin);
}

void PhysicsWorld::start(Scene& scene, AssetLibrary* assets) {
    stop();
    assets_ = assets;
    scene.updateTransforms();
    sync(scene);
}

void PhysicsWorld::stop() {
    bodies_.clear();
    index_.clear();
    tree_.clear();
    pairs_.clear();
    manifolds_.clear();
    previous_.clear();
    triggers_.clear();
    previousTriggers_.clear();
    events_.clear();
    joints_.clear();
    unlinked_.clear();
    ground_ = Body{};
    versions_ = {};
    jointsStale_ = false;
    stats_ = PhysicsStats{};
}

bool PhysicsWorld::wanted(Scene& scene, Entity e) const {
    if (!scene.valid(e) || !scene.activeInHierarchy(e)) return false;
    if (scene.get<Collider>(e) != nullptr) return true;
    if (const CharacterController* cc = scene.get<CharacterController>(e); cc != nullptr && !cc->limp) return true;
    const Terrain* t = scene.get<Terrain>(e);
    return t != nullptr && t->solid && assets_ != nullptr && assets_->terrain(t->file) != nullptr;
}

void PhysicsWorld::carryOver(const Body& o, Body& body) {
    body.leaf = o.leaf;
    body.velocity = o.velocity;
    body.angular = o.angular;
    body.asleep = o.asleep && body.type == RigidBody::Dynamic;
    body.sleepTime = o.sleepTime;
    if (o.type == RigidBody::Dynamic) {
        body.position = o.position;
        body.rotation = o.rotation;
    }
}

// Follows entities and components that came, went or were edited, keeping existing motion.
void PhysicsWorld::sync(Scene& scene) {
    const std::array<const ChangeLog*, 7> logs{&scene.hierarchy, &scene.pool<Collider>().changes(), &scene.pool<RigidBody>().changes(), &scene.pool<CharacterController>().changes(),
                                               &scene.pool<Joint>().changes(), &scene.pool<Terrain>().changes(), &scene.pool<MeshRenderer>().changes()};
    bool same = !jointsStale_;
    for (std::size_t i = 0; i < logs.size(); ++i) same = same && logs[i]->version() == versions_[i];
    if (same) return;
    scene.updateTransforms();  // A script may have made something this very tick, and its body starts where it is.
    changed_.clear();
    bool few = true;
    std::vector<Entity> list;
    for (std::size_t i = 0; i < logs.size(); ++i) {
        list.clear();
        // Meshes only matter to colliders made from them. A world without those need not know what else is new.
        const bool meshes = i == 6;
        if (!meshes || hasMeshes_ || versions_[i] == 0) few = logs[i]->since(versions_[i], list) && few;
        versions_[i] = logs[i]->version();
        for (const Entity e : list) {
            if (i == 0 && scene.valid(e)) {
                scene.collectSubtree(e, changed_);
            } else if (const Collider* c = meshes ? scene.get<Collider>(e) : nullptr; !meshes || (c != nullptr && c->shape == Collider::Mesh)) {
                changed_.push_back(e);
            }
        }
    }
    std::sort(changed_.begin(), changed_.end());
    changed_.erase(std::unique(changed_.begin(), changed_.end()), changed_.end());
    if (few && changed_.size() <= ChangeLog::kKept) {
        update(scene, changed_);
    } else {
        rebuild(scene);
    }
    if (scene.pool<Joint>().size() > 0 || !joints_.empty() || !unlinked_.empty()) syncJoints(scene);
    jointsStale_ = false;
}

void PhysicsWorld::update(Scene& scene, const std::vector<Entity>& changed) {
    // What is gone leaves a hole, and the last bodies move into the holes.
    std::vector<Body> gone;
    std::vector<int> holes;
    for (const Entity e : changed) {
        const auto it = index_.find(e);
        if (it == index_.end() || wanted(scene, e)) continue;
        holes.push_back(it->second);
        gone.push_back(bodies_[static_cast<std::size_t>(it->second)]);
        tree_.remove(gone.back().leaf);
        index_.erase(it);
    }
    if (!holes.empty()) {
        std::sort(holes.begin(), holes.end());
        std::vector<int> target(bodies_.size());
        std::iota(target.begin(), target.end(), 0);
        for (const int h : holes) target[static_cast<std::size_t>(h)] = -1;
        std::size_t end = bodies_.size();
        const std::size_t left = bodies_.size() - holes.size();
        for (const int h : holes) {
            const std::size_t hole = static_cast<std::size_t>(h);
            if (hole >= left) break;
            do --end;
            while (target[end] < 0);
            bodies_[hole] = bodies_[end];
            target[end] = h;
            index_[bodies_[hole].entity] = h;
            tree_.rename(bodies_[hole].leaf, h);
        }
        bodies_.resize(left);
        std::erase_if(manifolds_, [&](Manifold& m) {
            m.a = target[static_cast<std::size_t>(m.a)];
            m.b = target[static_cast<std::size_t>(m.b)];
            return m.a < 0 || m.b < 0;
        });
        std::erase_if(pairs_, [&](std::pair<int, int>& p) {
            const int a = target[static_cast<std::size_t>(p.first)];
            const int b = target[static_cast<std::size_t>(p.second)];
            p = {std::min(a, b), std::max(a, b)};
            return p.first < 0;
        });
        std::sort(pairs_.begin(), pairs_.end());
        // Something a sleeping body rested on may be gone.
        for (const Body& g : gone) {
            near(g.aabbMin, g.aabbMax, candidates_);
            for (const int i : candidates_) {
                Body& b = bodies_[static_cast<std::size_t>(i)];
                if (b.asleep && b.aabbMin.x <= g.aabbMax.x && b.aabbMax.x >= g.aabbMin.x && b.aabbMin.y <= g.aabbMax.y && b.aabbMax.y >= g.aabbMin.y && b.aabbMin.z <= g.aabbMax.z && b.aabbMax.z >= g.aabbMin.z) wake(b);
            }
        }
    }
    for (const Entity e : changed) {
        if (!wanted(scene, e)) continue;
        if (const Collider* c = scene.get<Collider>(e)) hasMeshes_ |= c->shape == Collider::Mesh;
        Body body;
        buildBody(scene, e, body);
        const auto it = index_.find(e);
        if (it != index_.end()) {
            Body& b = bodies_[static_cast<std::size_t>(it->second)];
            carryOver(b, body);
            b = body;
            track(b);
            continue;
        }
        if (const RigidBody* rb = scene.get<RigidBody>(e)) body.velocity = rb->type != RigidBody::Static ? rb->initialVelocity : Vec3{};
        const int i = static_cast<int>(bodies_.size());
        body.leaf = tree_.insert(i, body.aabbMin, body.aabbMax);
        index_[e] = i;
        bodies_.push_back(body);
    }
}

void PhysicsWorld::rebuild(Scene& scene) {
    hasMeshes_ = false;
    for (std::size_t i = 0; i < scene.pool<Collider>().size() && !hasMeshes_; ++i) hasMeshes_ = scene.pool<Collider>().data()[i].shape == Collider::Mesh;
    std::vector<Body> old = std::move(bodies_);
    const std::unordered_map<Entity, int> oldIndex = std::move(index_);
    bodies_.clear();
    index_.clear();
    const auto addBody = [&](Entity e) {
        if (index_.count(e) != 0 || !scene.activeInHierarchy(e)) return;
        Body body;
        buildBody(scene, e, body);
        const auto it = oldIndex.find(e);
        if (it != oldIndex.end()) {
            carryOver(old[static_cast<std::size_t>(it->second)], body);
        } else if (const RigidBody* rb = scene.get<RigidBody>(e)) {
            body.velocity = rb->type != RigidBody::Static ? rb->initialVelocity : Vec3{};
        }
        index_[e] = static_cast<int>(bodies_.size());
        bodies_.push_back(body);
    };
    for (std::size_t i = 0; i < scene.pool<Terrain>().size(); ++i) {
        const Terrain& t = scene.pool<Terrain>().data()[i];
        if (t.solid && assets_ != nullptr && assets_->terrain(t.file) != nullptr) addBody(scene.pool<Terrain>().entities()[i]);
    }
    for (const Entity e : scene.pool<Collider>().entities()) addBody(e);
    for (const Entity e : scene.pool<CharacterController>().entities()) {
        if (!scene.get<CharacterController>(e)->limp) addBody(e);
    }

    // Something a sleeping body rested on may be gone.
    for (const auto& [e, i] : oldIndex) {
        if (index_.count(e) != 0) continue;
        const Body& gone = old[static_cast<std::size_t>(i)];
        for (Body& b : bodies_) {
            if (b.asleep && b.aabbMin.x <= gone.aabbMax.x && b.aabbMax.x >= gone.aabbMin.x && b.aabbMin.y <= gone.aabbMax.y &&
                b.aabbMax.y >= gone.aabbMin.y && b.aabbMin.z <= gone.aabbMax.z && b.aabbMax.z >= gone.aabbMin.z) {
                wake(b);
            }
        }
    }
    pairs_.clear();
    for (const Body& o : old) {
        if (index_.count(o.entity) == 0) tree_.remove(o.leaf);
    }
    for (std::size_t i = 0; i < bodies_.size(); ++i) {
        Body& b = bodies_[i];
        if (b.leaf < 0) {
            b.leaf = tree_.insert(static_cast<int>(i), b.aabbMin, b.aabbMax);
        } else {
            tree_.rename(b.leaf, static_cast<int>(i));
            track(b);
        }
    }

    // Body indices moved, so refresh the cached manifolds by entity.
    const auto remap = [&](std::vector<Manifold>& list) {
        std::size_t kept = 0;
        for (Manifold& m : list) {
            const auto a = index_.find(old[static_cast<std::size_t>(m.a)].entity);
            const auto b = index_.find(old[static_cast<std::size_t>(m.b)].entity);
            if (a == index_.end() || b == index_.end()) continue;
            m.a = a->second;
            m.b = b->second;
            list[kept++] = m;
        }
        list.resize(kept);
    };
    remap(manifolds_);
}

void PhysicsWorld::track(Body& b) {
    b.settled = false;
    // Where it is right now, and the box that the search for pairs goes by, which may reach further.
    const Vec3 low = b.aabbMin;
    const Vec3 high = b.aabbMax;
    updateBounds(b, kMargin);
    tree_.move(b.leaf, minVec(low, b.aabbMin), maxVec(high, b.aabbMax));
    b.aabbMin = low;
    b.aabbMax = high;
}

void PhysicsWorld::near(const Vec3& low, const Vec3& high, std::vector<int>& out) const {
    out.clear();
    tree_.query(low, high, [&](int i) { out.push_back(i); });
    std::sort(out.begin(), out.end());
}

// What rests keeps its pairs. Only what moves asks the tree.
void PhysicsWorld::broadphase() {
    ORANGE_PROFILE("pairs");
    keptPairs_.clear();
    for (const auto& p : pairs_) {
        if (bodies_[static_cast<std::size_t>(p.first)].settled && bodies_[static_cast<std::size_t>(p.second)].settled) keptPairs_.push_back(p);
    }
    pairs_.swap(keptPairs_);
    const std::size_t kept = pairs_.size();
    constexpr std::size_t kPiece = 64;
    const std::size_t count = (bodies_.size() + kPiece - 1) / kPiece;
    if (pieces_.size() < count) pieces_.resize(count);
    Jobs::inPieces(count, 1, [&](std::size_t piece) {
        std::vector<std::pair<int, int>>& out = pieces_[piece].pairs;
        out.clear();
        for (std::size_t n = piece * kPiece; n < std::min(bodies_.size(), (piece + 1) * kPiece); ++n) {
            const Body& b = bodies_[n];
            if (b.settled) continue;
            const int i = static_cast<int>(n);
            tree_.query(b.aabbMin, b.aabbMax, [&](int j) {
                const Body& o = bodies_[static_cast<std::size_t>(j)];
                if (j == i || (!o.settled && j < i)) return;  // The other one asks as well.
                if (b.type == RigidBody::Static && o.type == RigidBody::Static) return;
                if (o.aabbMin.x > b.aabbMax.x || o.aabbMax.x < b.aabbMin.x || o.aabbMin.y > b.aabbMax.y || o.aabbMax.y < b.aabbMin.y || o.aabbMin.z > b.aabbMax.z || o.aabbMax.z < b.aabbMin.z) return;
                const bool dynamic = b.type == RigidBody::Dynamic || o.type == RigidBody::Dynamic;
                if (!dynamic && !b.trigger && !o.trigger) return;
                if (b.group != 0 && b.group == o.group) return;
                if (!unlinked_.empty() && std::binary_search(unlinked_.begin(), unlinked_.end(), pairKey(b.entity, o.entity))) return;
                out.emplace_back(std::min(i, j), std::max(i, j));
            });
        }
    });
    for (std::size_t i = 0; i < count; ++i) pairs_.insert(pairs_.end(), pieces_[i].pairs.begin(), pieces_[i].pairs.end());
    std::sort(pairs_.begin() + static_cast<std::ptrdiff_t>(kept), pairs_.end());
    std::inplace_merge(pairs_.begin(), pairs_.begin() + static_cast<std::ptrdiff_t>(kept), pairs_.end());
    for (Body& b : bodies_) b.settled = b.type == RigidBody::Static ? !b.trigger : (b.type == RigidBody::Dynamic && b.asleep);
}

bool PhysicsWorld::collide(const Body& a, const Body& b, Manifold& m, float margin) {
    m.count = 0;
    if (a.mesh != nullptr || b.mesh != nullptr) return false;  // See collideAll().
    const auto add = [&m](const Vec3& p, float separation) {
        if (m.count < 4) {
            m.points[m.count] = ContactPoint{};
            m.points[m.count].position = p;
            m.points[m.count].separation = separation;
            ++m.count;
        }
    };

    if (a.shape != Collider::Box && b.shape != Collider::Box) {
        const Vec3 da = rotate(a.rotation, Vec3{0, a.halfSegment * 2, 0});
        const Vec3 db = rotate(b.rotation, Vec3{0, b.halfSegment * 2, 0});
        const Vec3 pa = a.position - da * 0.5f;
        const Vec3 pb = b.position - db * 0.5f;
        float s = 0;
        float t = 0;
        closestSegments(pa, da, pb, db, s, t);
        const Vec3 ca = pa + da * s;
        const Vec3 cb = pb + db * t;
        const Vec3 d = cb - ca;
        const float dist = length(d);
        const float separation = dist - a.radius - b.radius;
        if (separation > margin) return false;
        m.normal = dist > 1e-6f ? d * (1.0f / dist) : Vec3{0, 1, 0};
        // Two points for (nearly) parallel capsules, so they can rest on each other.
        const float la = length(da);
        const float lb = length(db);
        if (la > 1e-4f && lb > 1e-4f && std::fabs(dot(da, db)) > 0.996f * la * lb) {
            float lo = dot(pb - pa, da) / (la * la);
            float hi = dot(pb + db - pa, da) / (la * la);
            if (lo > hi) std::swap(lo, hi);
            lo = std::max(lo, 0.0f);
            hi = std::min(hi, 1.0f);
            if (hi - lo > 0.05f) {
                for (const float k : {lo, hi}) {
                    const Vec3 p = pa + da * k;
                    add(p + m.normal * (a.radius + separation * 0.5f), separation);
                }
                return true;
            }
        }
        add(ca + m.normal * (a.radius + separation * 0.5f), separation);
        return true;
    }

    if (a.shape != Collider::Box || b.shape != Collider::Box) {
        // Rounded segment against box.
        const bool flip = a.shape != Collider::Box;
        const Body& box = flip ? b : a;
        const Body& cap = flip ? a : b;
        const Quat inv = conjugate(box.rotation);
        const Vec3 center = rotate(inv, cap.position - box.position);
        const Vec3 axis = rotate(inv, rotate(cap.rotation, Vec3{0, cap.halfSegment, 0}));
        const auto sample = [&](float t, Vec3& n) { return pointBox(center + axis * t, box.half, n); };
        Vec3 n;
        float best = 0.0f;
        if (cap.halfSegment > 1e-5f) {
            float lo = -1.0f;
            float hi = 1.0f;
            Vec3 scratch;
            for (int i = 0; i < 24; ++i) {  // Distance to a convex shape is convex along the segment.
                const float m1 = lo + (hi - lo) / 3.0f;
                const float m2 = hi - (hi - lo) / 3.0f;
                if (sample(m1, scratch) <= sample(m2, scratch)) {
                    hi = m2;
                } else {
                    lo = m1;
                }
            }
            best = (lo + hi) * 0.5f;
        }
        const float distance = sample(best, n);
        if (distance - cap.radius > margin) return false;
        const Vec3 worldNormal = rotate(box.rotation, n);
        m.normal = flip ? -worldNormal : worldNormal;
        const auto emit = [&](float t) {
            Vec3 local;
            const Vec3 p = center + axis * t;
            // Measure along the shared normal so every point uses the same plane.
            const float d = sample(t, local);
            if (dot(local, n) < 0.95f || d - cap.radius > margin) return;
            const float separation = d - cap.radius;
            add(box.position + rotate(box.rotation, p - local * (cap.radius + separation * 0.5f)), separation);
        };
        if (cap.halfSegment > 1e-5f) {
            if (best > -0.9f) emit(-1.0f);
            if (best < 0.9f) emit(1.0f);
        }
        if (m.count < 2) emit(best);
        return m.count > 0;
    }

    // Box against box: separating axis test, then face clipping or an edge pair.
    Vec3 axA[3];
    Vec3 axB[3];
    for (int i = 0; i < 3; ++i) {
        axA[i] = rotate(a.rotation, unit(i));
        axB[i] = rotate(b.rotation, unit(i));
    }
    const Vec3 d = b.position - a.position;
    float R[3][3];
    float absR[3][3];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            R[i][j] = dot(axA[i], axB[j]);
            absR[i][j] = std::fabs(R[i][j]);
        }
    }
    float faceBest = -std::numeric_limits<float>::max();
    int faceAxis = 0;
    for (int i = 0; i < 6; ++i) {
        const bool onA = i < 3;
        const int k = i % 3;
        float reach = 0;
        for (int j = 0; j < 3; ++j) {
            reach += onA ? component(b.half, j) * absR[k][j] : component(a.half, j) * absR[j][k];
        }
        const float s = std::fabs(dot(d, onA ? axA[k] : axB[k])) - (onA ? component(a.half, k) : component(b.half, k)) - reach;
        if (s > margin) return false;
        if (s > faceBest + (i == 0 ? 0.0f : 1e-4f)) {
            faceBest = s;
            faceAxis = i;
        }
    }
    float edgeBest = -std::numeric_limits<float>::max();
    int edgeI = 0;
    int edgeJ = 0;
    Vec3 edgeNormal{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            Vec3 n = cross(axA[i], axB[j]);
            const float l = length(n);
            if (l < 0.02f) continue;
            n = n * (1.0f / l);
            float reach = 0;
            for (int k = 0; k < 3; ++k) {
                reach += component(a.half, k) * std::fabs(dot(axA[k], n)) + component(b.half, k) * std::fabs(dot(axB[k], n));
            }
            const float s = std::fabs(dot(d, n)) - reach;
            if (s > margin) return false;
            if (s > edgeBest) {
                edgeBest = s;
                edgeI = i;
                edgeJ = j;
                edgeNormal = dot(d, n) < 0 ? -n : n;
            }
        }
    }

    // Prefer faces: they give full manifolds and stable stacks.
    if (edgeBest > faceBest + 0.01f + 0.02f * std::fabs(faceBest)) {
        m.normal = edgeNormal;
        Vec3 pa = a.position;
        Vec3 pb = b.position;
        for (int k = 0; k < 3; ++k) {
            if (k != edgeI) pa += axA[k] * (component(a.half, k) * (dot(axA[k], edgeNormal) > 0 ? 1.0f : -1.0f));
            if (k != edgeJ) pb += axB[k] * (component(b.half, k) * (dot(axB[k], edgeNormal) > 0 ? -1.0f : 1.0f));
        }
        const Vec3 ea = axA[edgeI] * component(a.half, edgeI);
        const Vec3 eb = axB[edgeJ] * component(b.half, edgeJ);
        float s = 0;
        float t = 0;
        closestSegments(pa - ea, ea * 2.0f, pb - eb, eb * 2.0f, s, t);
        add(((pa - ea + ea * (2 * s)) + (pb - eb + eb * (2 * t))) * 0.5f, edgeBest);
        return true;
    }

    const bool refA = faceAxis < 3;
    const Body& ref = refA ? a : b;
    const Body& inc = refA ? b : a;
    const Vec3* refAx = refA ? axA : axB;
    const Vec3* incAx = refA ? axB : axA;
    const int k = faceAxis % 3;
    const Vec3 toInc = inc.position - ref.position;
    const Vec3 n = dot(toInc, refAx[k]) < 0 ? -refAx[k] : refAx[k];
    m.normal = refA ? n : -n;

    int incFace = 0;
    float most = -1.0f;
    for (int i = 0; i < 3; ++i) {
        const float c = std::fabs(dot(incAx[i], n));
        if (c > most) {
            most = c;
            incFace = i;
        }
    }
    const Vec3 incNormal = dot(incAx[incFace], n) > 0 ? -incAx[incFace] : incAx[incFace];
    const int iu = (incFace + 1) % 3;
    const int iv = (incFace + 2) % 3;
    const Vec3 fc = inc.position + incNormal * component(inc.half, incFace);
    const Vec3 fu = incAx[iu] * component(inc.half, iu);
    const Vec3 fv = incAx[iv] * component(inc.half, iv);
    Vec3 poly[16] = {fc + fu + fv, fc - fu + fv, fc - fu - fv, fc + fu - fv};
    int count = 4;
    for (int side = 0; side < 4 && count > 0; ++side) {
        const int ax = (k + 1 + side / 2) % 3;
        const Vec3 pn = refAx[ax] * (side % 2 == 0 ? 1.0f : -1.0f);
        const float limit = dot(pn, ref.position) + component(ref.half, ax);
        Vec3 out[16];
        int outCount = 0;
        for (int i = 0; i < count; ++i) {
            const Vec3& p = poly[i];
            const Vec3& q = poly[(i + 1) % count];
            const float dp = dot(pn, p) - limit;
            const float dq = dot(pn, q) - limit;
            if (dp <= 0) out[outCount++] = p;
            if ((dp < 0 && dq > 0) || (dp > 0 && dq < 0)) out[outCount++] = p + (q - p) * (dp / (dp - dq));
        }
        count = outCount;
        std::copy(out, out + count, poly);
    }
    const float plane = dot(n, ref.position) + component(ref.half, k);
    Vec3 pts[16];
    float seps[16];
    int kept = 0;
    for (int i = 0; i < count; ++i) {
        const float s = dot(n, poly[i]) - plane;
        if (s <= margin) {
            pts[kept] = poly[i] - n * (s * 0.5f);
            seps[kept++] = s;
        }
    }
    if (kept == 0) return false;
    reduce(m, pts, seps, kept);
    return true;
}

void PhysicsWorld::reduce(Manifold& m, const Vec3* pts, const float* seps, int count) {
    m.count = 0;
    const auto add = [&](int i) {
        m.points[m.count] = ContactPoint{};
        m.points[m.count].position = pts[i];
        m.points[m.count].separation = seps[i];
        ++m.count;
    };
    if (count <= 4) {
        for (int i = 0; i < count; ++i) add(i);
        return;
    }
    // Deepest, farthest from it, then the widest on both sides of that line.
    int i0 = 0;
    for (int i = 1; i < count; ++i) {
        if (seps[i] < seps[i0] - 1e-5f) i0 = i;
    }
    int i1 = i0;
    float far = -1;
    for (int i = 0; i < count; ++i) {
        const float s = distanceSquared(pts[i], pts[i0]);
        if (s > far) {
            far = s;
            i1 = i;
        }
    }
    int i2 = -1;
    int i3 = -1;
    float hi = 1e-7f;
    float lo = -1e-7f;
    for (int i = 0; i < count; ++i) {
        const float area = dot(m.normal, cross(pts[i1] - pts[i0], pts[i] - pts[i0]));
        if (area > hi) {
            hi = area;
            i2 = i;
        }
        if (area < lo) {
            lo = area;
            i3 = i;
        }
    }
    for (const int i : {i0, i1, i2, i3}) {
        if (i >= 0) add(i);
    }
}

void PhysicsWorld::floatBodies(Scene& scene, float dt) {
    if (scene.pool<Water>().size() == 0) return;
    const Vec3 gravity = scene.environment.gravity;
    for (Body& b : bodies_) {
        if (b.type != RigidBody::Dynamic || b.trigger || b.asleep) continue;
        const float size = std::max({b.half.x, b.half.y, b.half.z, b.radius + b.halfSegment});
        float level = 0;
        Vec3 up;
        if (!waterAt(scene, time, b.position.x, b.position.z, level, &up) || b.position.y - size * 1.8f > level + 5) continue;
        Vec3 points[8];
        int count = 0;
        float reach = b.radius;  // How far a part extends up and down from its point.
        const bool round = b.shape == Collider::Sphere || b.shape == Collider::Capsule;
        if (b.shape == Collider::Sphere) {
            points[count++] = b.position;
        } else if (b.shape == Collider::Capsule) {
            for (const float t : {-1.0f, 0.0f, 1.0f}) points[count++] = b.position + rotate(b.rotation, Vec3{0, b.halfSegment * t, 0});
        } else {
            const Vec3 x = rotate(b.rotation, Vec3{b.half.x * 0.5f, 0, 0});
            const Vec3 y = rotate(b.rotation, Vec3{0, b.half.y * 0.5f, 0});
            const Vec3 z = rotate(b.rotation, Vec3{0, 0, b.half.z * 0.5f});
            for (int i = 0; i < 8; ++i) points[count++] = b.position + x * (i & 1 ? 1.0f : -1.0f) + y * (i & 2 ? 1.0f : -1.0f) + z * (i & 4 ? 1.0f : -1.0f);
            reach = std::fabs(x.y) + std::fabs(y.y) + std::fabs(z.y);
        }
        const float part = 1.0f / static_cast<float>(count);
        float wet = 0;
        for (int i = 0; i < count; ++i) {
            const Vec3 arm = points[i] - b.position;
            float h = level;
            // Small things see the water as flat, large ones reach from one wave to the next.
            if (size > 2) waterAt(scene, time, points[i].x, points[i].z, h);
            else h -= (up.x * arm.x + up.z * arm.z) / std::max(up.y, 0.2f);
            float share = std::clamp((h - points[i].y) / (2 * std::max(reach, 1e-3f)) + 0.5f, 0.0f, 1.0f);
            if (round) share = share * share * (3 - 2 * share);
            if (share <= 0) continue;
            wet += share * part;
            const Vec3 lift = gravity * (-b.buoyancy * b.gravityScale * share * part * dt / b.invMass);
            b.velocity += lift * b.invMass;
            if (!b.lockRotation) b.angular += applyInverseInertia(b, cross(arm, lift));
        }
        if (wet <= 0) continue;
        b.velocity = b.velocity * (1 / (1 + 1.6f * wet * dt));
        b.angular = b.angular * (1 / (1 + 2.0f * wet * dt));
        if (b.buoyancy > 1) b.sleepTime = 0;  // The next wave will come.
    }
}

PhysicsWorld::Mover PhysicsWorld::moverOf(const Body& b, int index) {
    Mover m;
    m.velocity = b.velocity;
    m.angular = b.angular;
    m.invMass = b.invMass;
    m.rotation = m.startRotation = b.rotation;
    m.position = m.startPosition = b.position;
    m.invInertia = b.invInertia;
    m.gravityScale = b.gravityScale;
    m.linearDamping = b.linearDamping;
    m.angularDamping = b.angularDamping;
    m.body = index;
    m.falls = b.type == RigidBody::Dynamic && !b.asleep;
    m.moves = b.type != RigidBody::Static && !b.character && !b.asleep;
    cacheInertia(m);
    return m;
}

void PhysicsWorld::advance(Mover& b, float h) {
    b.deltaPosition += b.velocity * h;
    const Quat w{b.angular.x * h * 0.5f, b.angular.y * h * 0.5f, b.angular.z * h * 0.5f, 0};
    const Quat dq = w * b.rotation;
    b.rotation = normalized(Quat{b.rotation.x + dq.x, b.rotation.y + dq.y, b.rotation.z + dq.z, b.rotation.w + dq.w});
    b.position = b.startPosition + b.deltaPosition;
    cacheInertia(b);
}

void PhysicsWorld::findIslands() {
    const std::size_t n = bodies_.size();
    const auto dynamic = [&](int i) { return i >= 0 && bodies_[static_cast<std::size_t>(i)].type == RigidBody::Dynamic; };
    std::vector<int> parent(n);
    std::iota(parent.begin(), parent.end(), 0);
    const auto find = [&](int i) {
        while (parent[static_cast<std::size_t>(i)] != i) i = parent[static_cast<std::size_t>(i)] = parent[static_cast<std::size_t>(parent[static_cast<std::size_t>(i)])];
        return i;
    };
    std::vector<int> contacts;
    std::vector<int> joints;
    std::vector<char> used(n, 0);
    for (std::size_t i = 0; i < n; ++i) used[i] = bodies_[i].type == RigidBody::Dynamic && !bodies_[i].asleep;
    const auto connect = [&](int a, int b) {
        for (const int i : {a, b}) {
            if (dynamic(i)) used[static_cast<std::size_t>(i)] = 1;
        }
        if (dynamic(a) && dynamic(b)) parent[static_cast<std::size_t>(find(a))] = find(b);
    };
    for (std::size_t i = 0; i < manifolds_.size(); ++i) {
        const Manifold& m = manifolds_[i];
        const Body& a = bodies_[static_cast<std::size_t>(m.a)];
        const Body& b = bodies_[static_cast<std::size_t>(m.b)];
        if (!(a.type == RigidBody::Dynamic && !a.asleep) && !(b.type == RigidBody::Dynamic && !b.asleep)) continue;
        contacts.push_back(static_cast<int>(i));
        connect(m.a, m.b);
    }
    for (std::size_t i = 0; i < joints_.size(); ++i) {
        if (!jointActive(joints_[i])) continue;
        joints.push_back(static_cast<int>(i));
        connect(joints_[i].a, joints_[i].b);
    }

    // Numbered by their first body. Within an island everything keeps its order, so the result is that of one long list.
    islands_.clear();
    std::vector<int> number(n, -1);
    const auto islandOf = [&](int a, int b) { return static_cast<std::size_t>(number[static_cast<std::size_t>(find(dynamic(a) ? a : b))]); };
    std::vector<int> place(n, -1);
    for (std::size_t i = 0; i < n; ++i) {
        if (used[i] == 0) continue;
        int& k = number[static_cast<std::size_t>(find(static_cast<int>(i)))];
        if (k < 0) {
            k = static_cast<int>(islands_.size());
            islands_.emplace_back();
        }
        ++islands_[static_cast<std::size_t>(k)].moversEnd;
    }
    for (const int i : contacts) ++islands_[islandOf(manifolds_[static_cast<std::size_t>(i)].a, manifolds_[static_cast<std::size_t>(i)].b)].contactsEnd;
    for (const int i : joints) ++islands_[islandOf(joints_[static_cast<std::size_t>(i)].a, joints_[static_cast<std::size_t>(i)].b)].jointsEnd;
    int c = 0;
    int j = 0;
    for (Island& island : islands_) {
        island.contacts = c;
        c += std::exchange(island.contactsEnd, c);
        island.joints = j;
        j += std::exchange(island.jointsEnd, j);
    }
    contactLinks_.resize(contacts.size());
    jointLinks_.resize(joints.size());
    for (const int i : contacts) {
        const Manifold& m = manifolds_[static_cast<std::size_t>(i)];
        contactLinks_[static_cast<std::size_t>(islands_[islandOf(m.a, m.b)].contactsEnd++)] = {i, m.a, m.b};
    }
    for (const int i : joints) {
        const JointState& s = joints_[static_cast<std::size_t>(i)];
        jointLinks_[static_cast<std::size_t>(islands_[islandOf(s.a, s.b)].jointsEnd++)] = {i, s.a, s.b};
    }

    // Bodies next, and behind those of an island its own copies of whatever it touches that nothing can push.
    std::vector<int> order(n);
    std::vector<int> start(islands_.size() + 1, 0);
    for (std::size_t i = 0; i < islands_.size(); ++i) start[i + 1] = start[i] + islands_[i].moversEnd;
    for (std::size_t i = 0; i < n; ++i) {
        if (used[i] != 0) order[static_cast<std::size_t>(start[static_cast<std::size_t>(number[static_cast<std::size_t>(find(static_cast<int>(i)))])]++)] = static_cast<int>(i);
    }
    movers_.clear();
    int first = 0;
    for (Island& island : islands_) {
        const int bodies = island.moversEnd;
        island.movers = static_cast<int>(movers_.size());
        const auto add = [&](int body) {
            place[static_cast<std::size_t>(body)] = static_cast<int>(movers_.size());
            movers_.emplace_back().body = body;
        };
        for (int i = first; i < first + bodies; ++i) add(order[static_cast<std::size_t>(i)]);
        first += bodies;
        int ground = -1;
        const auto placeOf = [&](int body) {
            if (body < 0) {
                if (ground < 0) {
                    ground = static_cast<int>(movers_.size());
                    movers_.emplace_back();
                }
                return ground;
            }
            if (place[static_cast<std::size_t>(body)] < island.movers) add(body);
            return place[static_cast<std::size_t>(body)];
        };
        for (int i = island.contacts; i < island.contactsEnd; ++i) {
            Link& l = contactLinks_[static_cast<std::size_t>(i)];
            l.a = placeOf(l.a);
            l.b = placeOf(l.b);
        }
        for (int i = island.joints; i < island.jointsEnd; ++i) {
            Link& l = jointLinks_[static_cast<std::size_t>(i)];
            l.a = placeOf(l.a);
            l.b = placeOf(l.b);
        }
        island.moversEnd = static_cast<int>(movers_.size());
    }
}

void PhysicsWorld::solve(float dt, const Vec3& gravity) {
    {
        ORANGE_PROFILE("islands");
        findIslands();
    }
    ORANGE_PROFILE("solver");
    // Small islands go together, and the largest pieces of work first. Who does what makes no difference.
    struct Batch {
        std::size_t first, last;
        int work;
    };
    std::vector<Batch> batches;
    for (std::size_t i = 0; i < islands_.size(); ++i) {
        const Island& s = islands_[i];
        if (s.contactsEnd - s.contacts >= kBigIsland) {
            solveIsland(s, dt, gravity);
            continue;
        }
        const int work = (s.contactsEnd - s.contacts) * 4 + (s.jointsEnd - s.joints) * 4 + s.moversEnd - s.movers;
        if (batches.empty() || batches.back().last != i || batches.back().work + work > 256) batches.push_back({i, i, 0});
        batches.back().last = i + 1;
        batches.back().work += work;
    }
    std::stable_sort(batches.begin(), batches.end(), [](const Batch& a, const Batch& b) { return a.work > b.work; });
    Jobs::inPieces(batches.size(), 1, [&](std::size_t n) {
        for (std::size_t i = batches[n].first; i < batches[n].last; ++i) solveIsland(islands_[i], dt, gravity);
    });
    // What moves by itself and is not pushed: the islands only had copies of these.
    for (std::size_t i = 0; i < bodies_.size(); ++i) {
        Body& b = bodies_[i];
        if (b.type != RigidBody::Kinematic || b.character || b.asleep) continue;
        Mover m = moverOf(b, static_cast<int>(i));
        for (int k = 0; k < kSubsteps; ++k) advance(m, dt / static_cast<float>(kSubsteps));
        b.position = m.position;
        b.rotation = m.rotation;
    }
}

void PhysicsWorld::solveIsland(const Island& island, float dt, const Vec3& gravity) {
    const float h = dt / static_cast<float>(kSubsteps);
    const float invH = 1.0f / h;

    // Soft contact constraint: an over damped spring, so penetration is pushed out without adding energy.
    const float zeta = 10.0f;
    const float omega = 2.0f * kPi * std::min(30.0f, 0.25f * invH);
    const float a1 = 2.0f * zeta + h * omega;
    const float a2 = h * omega * a1;
    const float a3 = 1.0f / (1.0f + a2);
    const float biasRate = omega / a1;
    const float massScale = a2 * a3;
    const float impulseScale = a3;

    Mover* const movers = movers_.data();
    const auto load = [&](int first, int last) {
        for (int i = first; i < last; ++i) {
            if (movers[i].body >= 0) movers[i] = moverOf(bodies_[static_cast<std::size_t>(movers[i].body)], movers[i].body);
        }
    };
    const Link* const links = contactLinks_.data();
    const Link* const firstJoint = jointLinks_.data() + island.joints;
    const Link* const lastJoint = jointLinks_.data() + island.jointsEnd;
    const auto velocityAt = [](const Mover& a, const Mover& b, const ContactPoint& p) {
        return b.velocity + cross(b.angular, p.rB) - a.velocity - cross(a.angular, p.rA);
    };
    const auto applyAt = [](Mover& a, Mover& b, const ContactPoint& p, const Vec3& impulse) {
        // What cannot be pushed is not written to: other threads may be reading it.
        if (a.invMass > 0) {
            a.velocity -= impulse * a.invMass;
            a.angular -= inverseInertia(a, cross(p.rA, impulse));
        }
        if (b.invMass > 0) {
            b.velocity += impulse * b.invMass;
            b.angular += inverseInertia(b, cross(p.rB, impulse));
        }
    };

    const auto prepare = [&](int first, int last) {
        for (const Link* l = links + first; l != links + last; ++l) {
            Manifold& m = manifolds_[static_cast<std::size_t>(l->item)];
            const Mover& a = movers[l->a];
            const Mover& b = movers[l->b];
            const Body& bodyA = bodies_[static_cast<std::size_t>(m.a)];
            const Body& bodyB = bodies_[static_cast<std::size_t>(m.b)];
            m.friction = std::sqrt(bodyA.friction * bodyB.friction);
            m.restitution = std::max(bodyA.restitution, bodyB.restitution);
            m.tangent[0] = normalizedOrZero(std::fabs(m.normal.x) > 0.7f ? cross(m.normal, Vec3{0, 1, 0}) : cross(m.normal, Vec3{1, 0, 0}));
            m.tangent[1] = cross(m.normal, m.tangent[0]);
            for (int i = 0; i < m.count; ++i) {
                ContactPoint& p = m.points[i];
                p.rA = p.position - a.position;
                p.rB = p.position - b.position;
                p.adjusted = p.separation - dot(p.rB - p.rA, m.normal);
                p.maxImpulse = 0;
                const auto effective = [&](const Vec3& n) {
                    const Vec3 ra = cross(p.rA, n);
                    const Vec3 rb = cross(p.rB, n);
                    const float k = a.invMass + b.invMass + dot(ra, inverseInertia(a, ra)) + dot(rb, inverseInertia(b, rb));
                    return k > 0 ? 1.0f / k : 0.0f;
                };
                p.normalMass = effective(m.normal);
                p.tangentMass[0] = effective(m.tangent[0]);
                p.tangentMass[1] = effective(m.tangent[1]);
                p.approach = dot(velocityAt(a, b, p), m.normal);
            }
        }
    };
    const auto contacts = [&](int first, int last, bool useBias) {
        for (const Link* l = links + first; l != links + last; ++l) {
            Manifold& m = manifolds_[static_cast<std::size_t>(l->item)];
            Mover& a = movers[l->a];
            Mover& b = movers[l->b];
            const Quat dqA = a.rotation * conjugate(a.startRotation);
            const Quat dqB = b.rotation * conjugate(b.startRotation);
            for (int i = 0; i < m.count; ++i) {
                ContactPoint& p = m.points[i];
                const Vec3 drift = b.deltaPosition - a.deltaPosition + rotate(dqB, p.rB) - rotate(dqA, p.rA);
                const float s = dot(drift, m.normal) + p.adjusted;
                float bias = 0;
                float ms = 1;
                float is = 0;
                if (s > 0) {
                    bias = s * invH;
                } else if (useBias) {
                    bias = std::max(biasRate * std::min(0.0f, s + kSlop), -kMaxPushSpeed);
                    ms = massScale;
                    is = impulseScale;
                }
                const float vn = dot(velocityAt(a, b, p), m.normal);
                const float raw = -p.normalMass * ms * (vn + bias) - is * p.normalImpulse;
                const float total = std::max(p.normalImpulse + raw, 0.0f);
                const float applied = total - p.normalImpulse;
                p.normalImpulse = total;
                p.maxImpulse = std::max(p.maxImpulse, total);
                applyAt(a, b, p, m.normal * applied);
            }
            for (int i = 0; i < m.count; ++i) {
                ContactPoint& p = m.points[i];
                const Vec3 v = velocityAt(a, b, p);
                const float limit = m.friction * p.normalImpulse;
                float t0 = p.tangentImpulse[0] - p.tangentMass[0] * dot(v, m.tangent[0]);
                float t1 = p.tangentImpulse[1] - p.tangentMass[1] * dot(v, m.tangent[1]);
                const float size = std::sqrt(t0 * t0 + t1 * t1);
                if (size > limit) {
                    const float k = size > 0 ? limit / size : 0.0f;
                    t0 *= k;
                    t1 *= k;
                }
                applyAt(a, b, p, m.tangent[0] * (t0 - p.tangentImpulse[0]) + m.tangent[1] * (t1 - p.tangentImpulse[1]));
                p.tangentImpulse[0] = t0;
                p.tangentImpulse[1] = t1;
            }
        }
    };

    const auto fall = [&](int first, int last) {
        for (int i = first; i < last; ++i) {
            Mover& b = movers[i];
            if (!b.falls) continue;
            b.velocity = (b.velocity + gravity * (b.gravityScale * h)) * (1.0f / (1.0f + h * b.linearDamping));
            b.angular = b.angular * (1.0f / (1.0f + h * b.angularDamping));
        }
    };
    const auto warmStart = [&](int first, int last) {
        for (const Link* l = links + first; l != links + last; ++l) {
            const Manifold& m = manifolds_[static_cast<std::size_t>(l->item)];
            for (int i = 0; i < m.count; ++i) {
                const ContactPoint& p = m.points[i];
                applyAt(movers[l->a], movers[l->b], p, m.normal * p.normalImpulse + m.tangent[0] * p.tangentImpulse[0] + m.tangent[1] * p.tangentImpulse[1]);
            }
        }
    };
    const auto warmStartJoints = [&] {
        for (const Link* l = firstJoint; l != lastJoint; ++l) warmStartJoint(joints_[static_cast<std::size_t>(l->item)], movers[l->a], movers[l->b]);
    };
    const auto joints = [&](bool useBias) {
        for (const Link* l = firstJoint; l != lastJoint; ++l) {
            solveJoint(joints_[static_cast<std::size_t>(l->item)], movers[l->a], movers[l->b], h, useBias, useBias ? biasRate : 0, useBias ? massScale : 1, useBias ? impulseScale : 0);
        }
    };
    const auto move = [&](int first, int last) {
        for (int i = first; i < last; ++i) {
            if (movers[i].moves) advance(movers[i], h);
        }
    };
    const auto bounce = [&](int first, int last) {
        for (const Link* l = links + first; l != links + last; ++l) {
            Manifold& m = manifolds_[static_cast<std::size_t>(l->item)];
            if (m.restitution <= 0) continue;
            Mover& a = movers[l->a];
            Mover& b = movers[l->b];
            for (int i = 0; i < m.count; ++i) {
                ContactPoint& p = m.points[i];
                if (p.approach > -1.0f || p.maxImpulse <= 0) continue;
                const float vn = dot(velocityAt(a, b, p), m.normal);
                const float raw = -p.normalMass * (vn + m.restitution * p.approach);
                const float total = std::max(p.normalImpulse + raw, 0.0f);
                applyAt(a, b, p, m.normal * (total - p.normalImpulse));
                p.normalImpulse = total;
            }
        }
    };
    const auto store = [&](int first, int last) {
        for (int i = first; i < last; ++i) {
            const Mover& m = movers[i];
            if (m.body < 0) continue;
            Body& b = bodies_[static_cast<std::size_t>(m.body)];
            if (b.type != RigidBody::Dynamic) continue;
            b.velocity = m.velocity;
            b.angular = m.angular;
            b.position = m.position;
            b.rotation = m.rotation;
        }
    };

    const int m0 = island.movers;
    const int m1 = island.moversEnd;
    const int c0 = island.contacts;
    const int c1 = island.contactsEnd;
    if (c1 - c0 < kBigIsland) {
        load(m0, m1);
        prepare(c0, c1);
        for (int step = 0; step < kSubsteps; ++step) {
            fall(m0, m1);
            warmStartJoints();
            warmStart(c0, c1);
            joints(true);
            contacts(c0, c1, true);
            move(m0, m1);
            joints(false);
            contacts(c0, c1, false);
        }
        bounce(c0, c1);
        store(m0, m1);
        return;
    }

    // One large heap. Contacts of one color have no body in common that can be pushed, so they can be solved at the same
    // time. The colors only depend on the order of the contacts, never on the threads.
    std::vector<int> colors{c0};
    const int single = colorContacts(island, colors);
    struct Stage {
        std::size_t work;
        int first, last, piece;
    };
    std::vector<Stage> stages;
    std::vector<std::uint32_t> blocks;
    const auto add = [&](std::size_t what, int first, int last, int piece) {
        if (first == last) return;
        stages.push_back({what, first, last, piece});
        blocks.push_back(static_cast<std::uint32_t>((last - first + piece - 1) / piece));
    };
    const auto addColors = [&](std::size_t what) {
        for (std::size_t c = 0; c + 1 < colors.size(); ++c) add(what, colors[c], colors[c + 1], 24);
        add(what, single, c1, c1 - c0);  // Those that found no color, one after the other.
    };
    enum : std::size_t { Load, Prepare, Fall, WarmJoints, Warm, SoftJoints, Soft, Move, HardJoints, Hard, Bounce, Store };
    const int hasJoints = firstJoint != lastJoint ? 1 : 0;
    add(Load, m0, m1, 128);
    add(Prepare, c0, c1, 24);
    for (int step = 0; step < kSubsteps; ++step) {
        add(Fall, m0, m1, 256);
        add(WarmJoints, 0, hasJoints, 1);
        addColors(Warm);
        add(SoftJoints, 0, hasJoints, 1);
        addColors(Soft);
        add(Move, m0, m1, 128);
        add(HardJoints, 0, hasJoints, 1);
        addColors(Hard);
    }
    addColors(Bounce);
    add(Store, m0, m1, 256);
    Jobs::stages(blocks, [&](std::uint32_t s, std::uint32_t block) {
        const Stage& stage = stages[s];
        const int first = stage.first + static_cast<int>(block) * stage.piece;
        const int last = std::min(first + stage.piece, stage.last);
        switch (stage.work) {
            case Load: return load(first, last);
            case Prepare: return prepare(first, last);
            case Fall: return fall(first, last);
            case WarmJoints: return warmStartJoints();
            case Warm: return warmStart(first, last);
            case SoftJoints: return joints(true);
            case Soft: return contacts(first, last, true);
            case Move: return move(first, last);
            case HardJoints: return joints(false);
            case Hard: return contacts(first, last, false);
            case Bounce: return bounce(first, last);
            default: return store(first, last);
        }
    });
}

int PhysicsWorld::colorContacts(const Island& island, std::vector<int>& ends) {
    constexpr int kColors = 24;
    const std::size_t count = static_cast<std::size_t>(island.contactsEnd - island.contacts);
    Link* const links = contactLinks_.data() + island.contacts;
    std::vector<std::uint32_t> taken(static_cast<std::size_t>(island.moversEnd - island.movers), 0);
    std::vector<std::uint8_t> color(count);
    int size[kColors + 1] = {};
    const auto pushed = [&](int mover) { return bodies_[static_cast<std::size_t>(movers_[static_cast<std::size_t>(mover)].body)].invMass > 0; };
    for (std::size_t i = 0; i < count; ++i) {
        std::uint32_t none = 0;
        std::uint32_t& a = pushed(links[i].a) ? taken[static_cast<std::size_t>(links[i].a - island.movers)] : none;
        std::uint32_t& b = pushed(links[i].b) ? taken[static_cast<std::size_t>(links[i].b - island.movers)] : none;
        const int c = std::min(std::countr_one(a | b), kColors);
        color[i] = static_cast<std::uint8_t>(c);
        ++size[c];
        if (c == kColors) continue;
        a |= 1u << c;
        b |= 1u << c;
    }
    int at[kColors + 1];
    int sum = 0;
    for (int c = 0; c <= kColors; ++c) {
        at[c] = sum;
        sum += size[c];
        if (c < kColors && size[c] > 0) ends.push_back(island.contacts + sum);
    }
    const std::vector<Link> old(links, links + count);
    for (std::size_t i = 0; i < count; ++i) links[at[color[i]]++] = old[i];
    return ends.back();
}

// Bodies sleep in whole contact islands, so a stack never has a frozen block under a moving one.
void PhysicsWorld::updateSleep(float dt) {
    ORANGE_PROFILE("sleep");
    std::vector<int> parent(bodies_.size());
    std::iota(parent.begin(), parent.end(), 0);
    const auto find = [&](int i) {
        while (parent[static_cast<std::size_t>(i)] != i) {
            parent[static_cast<std::size_t>(i)] = parent[static_cast<std::size_t>(parent[static_cast<std::size_t>(i)])];
            i = parent[static_cast<std::size_t>(i)];
        }
        return i;
    };
    for (Body& b : bodies_) {
        if (b.type != RigidBody::Dynamic || b.asleep) continue;
        const bool slow = lengthSquared(b.velocity) < kSleepSpeed * kSleepSpeed && lengthSquared(b.angular) < 4 * kSleepSpeed * kSleepSpeed;
        b.sleepTime = slow ? b.sleepTime + dt : 0.0f;
    }
    std::vector<float> rest(bodies_.size(), std::numeric_limits<float>::max());
    for (const Manifold& m : manifolds_) {
        const Body& a = bodies_[static_cast<std::size_t>(m.a)];
        const Body& b = bodies_[static_cast<std::size_t>(m.b)];
        if (a.type == RigidBody::Dynamic && b.type == RigidBody::Dynamic) {
            parent[static_cast<std::size_t>(find(m.a))] = find(m.b);
        }
    }
    for (const JointState& j : joints_) {
        if (j.a < 0 || j.broken) continue;
        if (bodies_[static_cast<std::size_t>(j.a)].type == RigidBody::Dynamic && bodies_[static_cast<std::size_t>(j.b)].type == RigidBody::Dynamic) parent[static_cast<std::size_t>(find(j.a))] = find(j.b);
    }
    for (std::size_t i = 0; i < bodies_.size(); ++i) {
        if (bodies_[i].type != RigidBody::Dynamic) continue;
        float& r = rest[static_cast<std::size_t>(find(static_cast<int>(i)))];
        r = std::min(r, bodies_[i].sleepTime);
    }
    // A moving kinematic body keeps whatever it touches awake.
    for (const Manifold& m : manifolds_) {
        const Body& a = bodies_[static_cast<std::size_t>(m.a)];
        const Body& b = bodies_[static_cast<std::size_t>(m.b)];
        if (a.type == RigidBody::Kinematic && lengthSquared(a.velocity) > 1e-6f) rest[static_cast<std::size_t>(find(m.b))] = 0;
        if (b.type == RigidBody::Kinematic && lengthSquared(b.velocity) > 1e-6f) rest[static_cast<std::size_t>(find(m.a))] = 0;
    }
    for (const JointState& j : joints_) {
        if (j.a < 0 || j.broken) continue;
        for (const auto& [mover, held] : {std::pair(j.a, j.b), std::pair(j.b, j.a)}) {
            const Body& m = bodies_[static_cast<std::size_t>(mover)];
            if (m.type == RigidBody::Kinematic && (lengthSquared(m.velocity) > 1e-6f || lengthSquared(m.angular) > 1e-6f)) rest[static_cast<std::size_t>(find(held))] = 0;
        }
    }
    for (std::size_t i = 0; i < bodies_.size(); ++i) {
        Body& b = bodies_[i];
        if (b.type != RigidBody::Dynamic) continue;
        const bool sleep = rest[static_cast<std::size_t>(find(static_cast<int>(i)))] >= kSleepDelay;
        if (sleep && !b.asleep) {
            b.velocity = b.angular = Vec3{};
        } else if (!sleep && b.asleep) {
            b.sleepTime = 0;
        }
        b.asleep = sleep;
    }
}

const PhysicsWorld::Manifold* PhysicsWorld::findOld(std::uint64_t key) const {
    const auto it = std::lower_bound(oldKeys_.begin(), oldKeys_.end(), key, [](const auto& entry, std::uint64_t k) { return entry.first < k; });
    return it != oldKeys_.end() && it->first == key ? &previous_[static_cast<std::size_t>(it->second)] : nullptr;
}

void PhysicsWorld::collidePairs(float dt) {
    ORANGE_PROFILE("contacts");
    previous_.swap(manifolds_);
    manifolds_.clear();
    previousTriggers_.swap(triggers_);
    triggers_.clear();
    oldKeys_.clear();
    for (std::size_t i = 0; i < previous_.size(); ++i) {
        // Manifolds of one pair are neighbours.
        if (i == 0 || previous_[i].key != previous_[i - 1].key) oldKeys_.emplace_back(previous_[i].key, static_cast<int>(i));
    }
    std::sort(oldKeys_.begin(), oldKeys_.end());

    const Manifold* const end = previous_.data() + previous_.size();
    const auto test = [&](std::size_t n, std::vector<Manifold>& out) {
        const auto [ia, ib] = pairs_[n];
        const Body& a = bodies_[static_cast<std::size_t>(ia)];
        const Body& b = bodies_[static_cast<std::size_t>(ib)];
        const std::size_t first = out.size();
        Found result;
        if (a.trigger || b.trigger) {
            result.touching = collideAll(a, b, out, 0.0f);
            out.resize(first);
            return result;
        }
        const std::uint64_t key = pairKey(a.entity, b.entity);
        const Manifold* const old = findOld(key);
        const bool restA = a.type != RigidBody::Dynamic || a.asleep;
        const bool restB = b.type != RigidBody::Dynamic || b.asleep;
        const bool pushed = (a.type == RigidBody::Kinematic && lengthSquared(a.velocity) > 1e-6f) ||
                            (b.type == RigidBody::Kinematic && lengthSquared(b.velocity) > 1e-6f);
        if (restA && restB && !pushed) {
            result.resting = true;
            for (const Manifold* o = old; o != nullptr && o != end && o->key == key; ++o) out.push_back(*o);
            result.count = static_cast<int>(out.size() - first);
            return result;
        }
        // Speculative margin: contacts are created early enough that a fast body cannot tunnel.
        const float approach = length(b.velocity - a.velocity) * dt;
        if (!collideAll(a, b, out, kMargin + approach)) {
            out.resize(first);
            return result;
        }
        result.count = static_cast<int>(out.size() - first);
        for (int part = 0; part < result.count; ++part) {
            Manifold& m = out[first + static_cast<std::size_t>(part)];
            m.a = ia;
            m.b = ib;
            m.key = key;
            m.part = part;
            for (int i = 0; i < m.count; ++i) result.touching |= m.points[i].separation < kMargin;
            for (const Manifold* o = old; o != nullptr && o != end && o->key == key; ++o) {
                if (dot(o->normal, m.normal) < 0.9f && result.count > 1) continue;
                for (int i = 0; i < m.count; ++i) {
                    for (int j = 0; j < o->count; ++j) {
                        if (distanceSquared(m.points[i].position, o->points[j].position) < 0.03f * 0.03f) {
                            m.points[i].normalImpulse = o->points[j].normalImpulse;
                            m.points[i].tangentImpulse[0] = o->points[j].tangentImpulse[0];
                            m.points[i].tangentImpulse[1] = o->points[j].tangentImpulse[1];
                            break;
                        }
                    }
                }
            }
        }
        return result;
    };

    constexpr std::size_t kPiece = 64;
    const std::size_t count = (pairs_.size() + kPiece - 1) / kPiece;
    if (pieces_.size() < count) pieces_.resize(count);
    foundPairs_.resize(pairs_.size());
    Jobs::inPieces(count, 1, [&](std::size_t piece) {
        std::vector<Manifold>& out = pieces_[piece].manifolds;
        out.clear();
        for (std::size_t n = piece * kPiece; n < std::min(pairs_.size(), (piece + 1) * kPiece); ++n) foundPairs_[n] = test(n, out);
    });

    // In the order of the pairs, whoever found them.
    for (std::size_t piece = 0; piece < count; ++piece) {
        const Manifold* next = pieces_[piece].manifolds.data();
        for (std::size_t n = piece * kPiece; n < std::min(pairs_.size(), (piece + 1) * kPiece); ++n) {
            Found f = foundPairs_[n];
            Body& a = bodies_[static_cast<std::size_t>(pairs_[n].first)];
            Body& b = bodies_[static_cast<std::size_t>(pairs_[n].second)];
            const Manifold* from = std::exchange(next, next + f.count);
            if (a.trigger || b.trigger) {
                if (f.touching) triggers_.push_back(pairKey(a.entity, b.entity));
                continue;
            }
            if (f.resting && ((a.type == RigidBody::Dynamic && !a.asleep) || (b.type == RigidBody::Dynamic && !b.asleep))) {
                // An earlier pair woke one of them.
                found_.clear();
                f = test(n, found_);
                from = found_.data();
            }
            manifolds_.insert(manifolds_.end(), from, from + f.count);
            if (f.touching) {
                // Only sleepers: waking an awake body restarts its rest timer, and nothing would ever settle.
                if (a.asleep) wake(a);
                if (b.asleep) wake(b);
            }
        }
    }
}
void PhysicsWorld::step(Scene& scene, float dt) {
    scene.updateTransforms();
    sync(scene);
    events_.clear();

    // Static and kinematic bodies follow their transforms.
    for (Body& b : bodies_) {
        if (b.type == RigidBody::Dynamic) continue;
        const Transform& t = scene.transform(b.entity);
        const Vec3 origin{t.world.m[3][0], t.world.m[3][1], t.world.m[3][2]};
        if (b.type == RigidBody::Static && !b.trigger) {
            continue;  // Static geometry only moves through teleport().
        }
        Vec3 p;
        Quat q;
        Vec3 s;
        decomposeTransform(t.world, p, q, s);
        const Quat rotation = b.character ? Quat{} : q;
        const Vec3 target = origin + rotate(rotation, b.offset);
        if (!b.character && b.type == RigidBody::Kinematic) {
            b.velocity = (target - b.position) * (1.0f / dt);
            const Quat dq = rotation * conjugate(b.rotation);
            const float sign = dq.w < 0 ? -2.0f : 2.0f;
            b.angular = Vec3{dq.x, dq.y, dq.z} * (sign / dt);
        } else {
            b.position = target;
            b.rotation = rotation;
        }
    }
    for (Body& b : bodies_) {
        if (b.asleep || b.type == RigidBody::Static) continue;
        updateBounds(b, kMargin);
        // Extend along the motion so fast bodies are caught before they arrive.
        const Vec3 sweep = b.velocity * dt;
        b.aabbMin = b.aabbMin + minVec(sweep, Vec3{});
        b.aabbMax = b.aabbMax + maxVec(sweep, Vec3{});
        track(b);
    }
    broadphase();

    collidePairs(dt);
    floatBodies(scene, dt);
    solve(dt, scene.environment.gravity);
    breakJoints(scene);
    updateSleep(dt);

    // Manifolds of one pair are neighbours in both lists, so a pair reports a single event.
    const auto wasTouching = [](const Manifold* m, const std::vector<Manifold>& list) {
        for (const Manifold* o = m; o != nullptr && o != list.data() + list.size() && o->key == m->key; ++o) {
            for (int i = 0; i < o->count; ++i) {
                if (o->points[i].maxImpulse > 0) return true;
            }
        }
        return false;
    };
    for (std::size_t first = 0; first < manifolds_.size();) {
        const Manifold& m = manifolds_[first];
        std::size_t last = first;
        while (last < manifolds_.size() && manifolds_[last].key == m.key) ++last;
        if (wasTouching(&m, manifolds_) && !wasTouching(findOld(m.key), previous_)) {
            CollisionEvent e;
            e.a = bodies_[static_cast<std::size_t>(m.a)].entity;
            e.b = bodies_[static_cast<std::size_t>(m.b)].entity;
            for (std::size_t k = first; k < last; ++k) {
                for (int i = 0; i < manifolds_[k].count; ++i) {
                    if (manifolds_[k].points[i].maxImpulse >= e.impulse) {
                        e.impulse = manifolds_[k].points[i].maxImpulse;
                        e.point = manifolds_[k].points[i].position;
                    }
                }
            }
            events_.push_back(e);
        }
        first = last;
    }
    std::sort(triggers_.begin(), triggers_.end());
    const auto emitTriggers = [&](const std::vector<std::uint64_t>& from, const std::vector<std::uint64_t>& other, bool begin) {
        for (const std::uint64_t key : from) {
            if (std::binary_search(other.begin(), other.end(), key)) continue;
            CollisionEvent e;
            e.a = static_cast<Entity>(key >> 32);
            e.b = static_cast<Entity>(key & 0xFFFFFFFFu);
            e.trigger = true;
            e.begin = begin;
            events_.push_back(e);
        }
    };
    emitTriggers(triggers_, previousTriggers_, true);
    emitTriggers(previousTriggers_, triggers_, false);

    stats_ = PhysicsStats{};
    stats_.bodies = static_cast<int>(bodies_.size());
    stats_.pairs = static_cast<int>(pairs_.size());
    for (const Manifold& m : manifolds_) stats_.contacts += m.count;
    for (Body& b : bodies_) {
        if (b.type == RigidBody::Static || (b.asleep && b.written)) continue;
        b.written = b.asleep;
        track(b);  // For rays, until the next step.
        if (b.type != RigidBody::Dynamic) continue;
        stats_.awake += !b.asleep;
        scene.setWorldTransform(b.entity, b.position - rotate(b.rotation, b.offset), b.rotation);
    }
    scene.updateTransforms();
}

void PhysicsWorld::moveCharacter(Scene& scene, Entity e, float dt) {
    CharacterController* cc = scene.get<CharacterController>(e);
    if (cc == nullptr) return;
    sync(scene);
    Body* self = bodyOf(e);
    if (self == nullptr) return;

    cc->velocity += scene.environment.gravity * (cc->gravityScale * dt);
    cc->submerged = 0;
    if (float level = 0; scene.pool<Water>().size() > 0 && waterAt(scene, time, self->position.x, self->position.z, level)) {
        // A person floats with the head out of the water.
        cc->submerged = std::clamp((level - (self->position.y - cc->height * 0.5f)) / cc->height, 0.0f, 1.0f);
        cc->velocity += scene.environment.gravity * (-1.2f * cc->submerged * cc->gravityScale * dt);
        cc->velocity.y *= 1 / (1 + 3 * cc->submerged * dt);
    }
    const bool wasGrounded = cc->grounded;
    const float slopeLimit = calc::cos(radians(cc->maxSlope));
    const Vec3 origin{scene.transform(e).world.m[3][0], scene.transform(e).world.m[3][1], scene.transform(e).world.m[3][2]};
    Body probe = *self;
    probe.position = origin + probe.offset;
    const Vec3 motion = cc->velocity * dt;
    const int steps = std::clamp(static_cast<int>(std::ceil(length(motion) / (cc->radius * 0.4f))), 1, 32);
    cc->grounded = false;
    const float rising = std::max(cc->velocity.y, 0.0f);

    std::vector<Manifold> hits;
    const auto resolve = [&]() {
        for (int iteration = 0; iteration < 4; ++iteration) {
            bool moved = false;
            updateBounds(probe, kMargin);
            near(probe.aabbMin, probe.aabbMax, candidates_);
            for (const int index : candidates_) {
                Body& other = bodies_[static_cast<std::size_t>(index)];
                if (other.entity == e || other.trigger) continue;
                if (other.aabbMin.x > probe.aabbMax.x || other.aabbMax.x < probe.aabbMin.x || other.aabbMin.y > probe.aabbMax.y ||
                    other.aabbMax.y < probe.aabbMin.y || other.aabbMin.z > probe.aabbMax.z || other.aabbMax.z < probe.aabbMin.z) {
                    continue;
                }
                hits.clear();
                if (!collideAll(other, probe, hits, 0.0f)) continue;
                const Vec3 entered = probe.position;
                for (const Manifold& m : hits) {
                    Vec3 n = m.normal;
                    float depth = 0;
                    for (int i = 0; i < m.count; ++i) depth = std::max(depth, -m.points[i].separation);
                    depth -= dot(probe.position - entered, n);  // An earlier contact may have solved this one.
                    if (other.character) {
                        // Characters only push each other sideways. Otherwise a crowd squeezes its members
                        // into the ground or lets them climb on each other.
                        const Vec3 apart{probe.position.x - other.position.x, 0, probe.position.z - other.position.z};
                        const float gap = length(apart);
                        n = gap > 1e-4f ? apart * (1.0f / gap) : Vec3{probe.entity < other.entity ? 1.0f : -1.0f, 0, 0};
                        depth = std::min(probe.radius + other.radius - gap, 0.05f);
                    }
                    if (n.y > slopeLimit) {
                        cc->grounded = true;
                    }
                    if (other.type == RigidBody::Dynamic) {
                        const float into = -dot(cc->velocity - other.velocity, n);
                        if (into > 0 && n.y < 0.5f) {
                            wake(other);
                            const float push = std::min(cc->pushForce, into / std::max(other.invMass, 1e-6f)) * dt * 10.0f;
                            other.velocity -= Vec3{n.x, 0, n.z} * (push * other.invMass);
                        }
                    }
                    if (depth <= 0) continue;
                    // Walkable ground pushes straight up, so standing on a slope does not slide.
                    const Vec3 out = n.y > slopeLimit ? Vec3{0, depth / n.y, 0} : n * depth;
                    probe.position += out;
                    const float vn = dot(cc->velocity, n);
                    if (vn < 0) {
                        if (n.y > slopeLimit) {
                            cc->velocity.y = std::max(cc->velocity.y, 0.0f);
                        } else {
                            cc->velocity -= n * vn;
                        }
                    }
                    moved = true;
                }
            }
            if (!moved) break;
        }
    };
    for (int i = 0; i < steps; ++i) {
        probe.position += motion * (1.0f / static_cast<float>(steps));
        resolve();
    }
    // Walking against something round or steep may push the character up it, but never throw it into the air.
    cc->velocity.y = std::min(cc->velocity.y, rising);
    // Stay glued to the ground when walking down slopes and small steps.
    if (wasGrounded && !cc->grounded && cc->velocity.y <= 0.0f) {
        const Vec3 before = probe.position;
        const Vec3 velocity = cc->velocity;
        probe.position.y -= 0.25f;
        resolve();
        if (!cc->grounded) {
            probe.position = before;
            cc->velocity = velocity;
        }
    }
    self->position = probe.position;
    self->velocity = Vec3{};
    updateBounds(*self, kMargin);
    track(*self);
    const Transform& t = scene.transform(e);
    Vec3 p;
    Quat q;
    Vec3 s;
    decomposeTransform(t.world, p, q, s);
    scene.setWorldTransform(e, probe.position - probe.offset, q);
    scene.updateTransforms();
}

bool PhysicsWorld::rayBody(const Body& b, const Vec3& origin, const Vec3& dir, float maxDistance, RayHit& hit) {
    const Quat inv = conjugate(b.rotation);
    const Vec3 o = rotate(inv, origin - b.position);
    const Vec3 d = rotate(inv, dir);
    float best = maxDistance;
    Vec3 normal{};
    bool found = false;
    if (b.mesh != nullptr) {
        // Scaling origin and direction together keeps the ray parameter in world units.
        const Vec3 inverse{1 / b.meshScale.x, 1 / b.meshScale.y, 1 / b.meshScale.z};
        found = b.mesh->raycast(o * inverse, d * inverse, best, normal);
        normal = normalizedOrZero(normal * inverse);
    } else if (b.shape == Collider::Box) {
        float lo = 0;
        float hi = maxDistance;
        int axis = -1;
        for (int i = 0; i < 3; ++i) {
            const float di = component(d, i);
            const float oi = component(o, i);
            const float e = component(b.half, i);
            if (std::fabs(di) < 1e-9f) {
                if (std::fabs(oi) > e) return false;
                continue;
            }
            float t1 = (-e - oi) / di;
            float t2 = (e - oi) / di;
            if (t1 > t2) std::swap(t1, t2);
            if (t1 > lo) {
                lo = t1;
                axis = i;
            }
            hi = std::min(hi, t2);
            if (lo > hi) return false;
        }
        if (axis < 0) return false;  // Started inside.
        best = lo;
        component(normal, axis) = component(d, axis) > 0 ? -1.0f : 1.0f;
        found = true;
    } else {
        const auto sphere = [&](float cy) {
            const Vec3 m = o - Vec3{0, cy, 0};
            const float bq = dot(m, d);
            const float c = dot(m, m) - b.radius * b.radius;
            const float disc = bq * bq - c;
            if (disc < 0 || c < 0) return;
            const float t = -bq - std::sqrt(disc);
            if (t >= 0 && t < best) {
                best = t;
                normal = normalizedOrZero(m + d * t);
                found = true;
            }
        };
        sphere(b.halfSegment);
        if (b.halfSegment > 0) {
            sphere(-b.halfSegment);
            const float a = d.x * d.x + d.z * d.z;
            const float bq = o.x * d.x + o.z * d.z;
            const float c = o.x * o.x + o.z * o.z - b.radius * b.radius;
            const float disc = bq * bq - a * c;
            if (a > 1e-9f && disc >= 0 && c > 0) {
                const float t = (-bq - std::sqrt(disc)) / a;
                if (t >= 0 && t < best && std::fabs(o.y + d.y * t) <= b.halfSegment) {
                    best = t;
                    normal = normalizedOrZero(Vec3{o.x + d.x * t, 0, o.z + d.z * t});
                    found = true;
                }
            }
        }
    }
    if (!found) return false;
    hit.entity = b.entity;
    hit.distance = best;
    hit.point = origin + dir * best;
    hit.normal = rotate(b.rotation, normal);
    return true;
}

bool PhysicsWorld::raycast(const Vec3& origin, const Vec3& direction, float maxDistance, RayHit& hit, Entity ignore) const {
    return nearest(origin, direction, maxDistance, hit, [ignore](Entity e) { return e != ignore; });
}

bool PhysicsWorld::raycast(const Vec3& origin, const Vec3& direction, float maxDistance, RayHit& hit, const std::function<bool(Entity)>& counts) const {
    return nearest(origin, direction, maxDistance, hit, counts);
}

template <class Counts>
bool PhysicsWorld::nearest(const Vec3& origin, const Vec3& direction, float maxDistance, RayHit& hit, const Counts& counts) const {
    const Vec3 dir = normalizedOrZero(direction);
    if (lengthSquared(dir) == 0) return false;
    bool found = false;
    float best = maxDistance;
    int last = -1;
    tree_.ray(origin, dir, maxDistance, [&](int i) {
        const Body& b = bodies_[static_cast<std::size_t>(i)];
        if (b.trigger || !counts(b.entity)) return best;
        // Bounding sphere rejection first, it is much cheaper than the exact test.
        const Vec3 to = (b.mesh != nullptr ? (b.aabbMin + b.aabbMax) * 0.5f : b.position) - origin;
        const float reach = b.mesh != nullptr ? length(b.aabbMax - b.aabbMin) * 0.5f : (b.shape == Collider::Box ? length(b.half) : b.halfSegment + b.radius);
        const float along = dot(to, dir);
        if (along < -reach || along > best + reach || lengthSquared(to) - along * along > reach * reach) return best;
        RayHit candidate;
        // At the same distance the one that comes later in the scene counts, whatever the tree looks like.
        if (rayBody(b, origin, dir, best, candidate) && (candidate.distance < best || (candidate.distance == best && i > last))) {
            best = candidate.distance;
            last = i;
            hit = candidate;
            found = true;
        }
        return best;
    });
    return found;
}

float PhysicsWorld::wallDistance(const Vec3& origin, const Vec3& direction, float maxDistance) const {
    float best = maxDistance;
    tree_.ray(origin, direction, maxDistance, [&](int i) {
        const Body& b = bodies_[static_cast<std::size_t>(i)];
        RayHit hit;
        if (!b.trigger && !b.character && b.type != RigidBody::Dynamic && rayBody(b, origin, direction, best, hit)) best = std::min(best, hit.distance);
        return best;
    });
    return best;
}

bool PhysicsWorld::surface(const Vec3& origin, const Vec3& direction, float maxDistance, const std::vector<ParticleSurface>* known, ParticleSurface& out) const {
    float best = maxDistance;
    int last = -1;
    RayHit found;
    tree_.ray(origin, direction, maxDistance, [&](int i) {
        const Body& b = bodies_[static_cast<std::size_t>(i)];
        RayHit hit;
        if (!b.trigger && !b.character && b.type != RigidBody::Dynamic && rayBody(b, origin, direction, best, hit) && (hit.distance < best || (hit.distance == best && i > last))) {
            best = hit.distance;
            last = i;
            found = hit;
        }
        return best;
    });
    if (last < 0 || dot(found.normal, direction) >= 0) return false;
    const Body& b = bodies_[static_cast<std::size_t>(last)];
    out.normal = found.normal;
    if (b.mesh == nullptr && b.shape == Collider::Box) {
        const Vec3 n = rotate(conjugate(b.rotation), found.normal);
        const int axis = std::fabs(n.x) > 0.7f ? 0 : std::fabs(n.y) > 0.7f ? 1 : 2;
        const auto side = [&](int i) { return Vec3{i == 0 ? 1.0f : 0.0f, i == 1 ? 1.0f : 0.0f, i == 2 ? 1.0f : 0.0f}; };
        out.center = b.position + found.normal * component(b.half, axis);
        out.u = rotate(b.rotation, side((axis + 1) % 3));
        out.halfU = component(b.half, (axis + 1) % 3);
        out.halfV = component(b.half, (axis + 2) % 3);
    } else {
        for (std::size_t i = 0; known != nullptr && i < known->size(); ++i) {
            const ParticleSurface& k = (*known)[i];
            const Vec3 off = found.point - k.center;
            if (dot(k.normal, found.normal) < 0.999f || std::fabs(dot(k.normal, off)) > 0.03f || std::fabs(dot(off, k.u)) > k.halfU || std::fabs(dot(off, cross(k.normal, k.u))) > k.halfV) continue;
            out = k;
            return true;
        }
        // Feel the way from here to all four sides, in steps that grow as long as it stays flat.
        const Quat inv = conjugate(b.rotation);
        const Vec3 local = rotate(inv, found.normal);
        out.u = normalizedOrZero(rotate(b.rotation, cross(std::fabs(local.y) > 0.7f ? Vec3{0, 0, 1} : Vec3{0, 1, 0}, local)));
        const Vec3 v = cross(found.normal, out.u);
        const auto flat = [&](float x, float y) {
            RayHit hit;
            return rayBody(b, found.point + out.u * x + v * y + found.normal * 0.1f, found.normal * -1.0f, 0.2f, hit) && std::fabs(hit.distance - 0.1f) < 0.03f;
        };
        constexpr float kLeast = 0.1f;
        constexpr float kMost = 40;
        float reach[4] = {kLeast, kLeast, kLeast, kLeast};  // To +u, +v, -u and -v.
        float stride[4] = {0.25f, 0.25f, 0.25f, 0.25f};
        for (int round = 0; round < 18; ++round) {
            for (int side = 0; side < 4; ++side) {
                if (stride[side] < 0.01f || reach[side] >= kMost) continue;
                const float sign = side < 2 ? 1.0f : -1.0f;
                const float hi = reach[side % 2 == 0 ? 1 : 0];
                const float lo = -reach[side % 2 == 0 ? 3 : 2];
                bool open = true;
                for (int k = 0; k < 10 && open; ++k) {
                    const float along = mathLerp(lo, hi, static_cast<float>(k % 5) * 0.245f + 0.01f);
                    const float away = sign * (reach[side] + stride[side] * (k < 5 ? 1.0f : 0.5f));
                    open = side % 2 == 0 ? flat(away, along) : flat(along, away);
                }
                if (open) reach[side] += stride[side];
                stride[side] *= open ? 2.0f : 0.4f;
            }
        }
        out.center = found.point + out.u * ((reach[0] - reach[2]) * 0.5f) + v * ((reach[1] - reach[3]) * 0.5f);
        out.halfU = (reach[0] + reach[2]) * 0.5f;
        out.halfV = (reach[1] + reach[3]) * 0.5f;
    }
    out.distance = dot(out.normal, out.center);
    return true;
}

bool PhysicsWorld::openBetween(const Vec3& a, const Vec3& b) const {
    const float distance = length(b - a);
    if (distance < 0.5f) return true;
    const Vec3 direction = (b - a) * (1 / distance);
    bool open = true;
    tree_.ray(a, direction, distance - 0.4f, [&](int i) {
        const Body& body = bodies_[static_cast<std::size_t>(i)];
        RayHit hit;
        if (body.trigger || body.character || body.type == RigidBody::Dynamic || !rayBody(body, a, direction, distance - 0.4f, hit)) return distance;
        // Rays that start inside of something do not hit it. So the point is inside, and this is its own box.
        if (body.mesh == nullptr && !rayBody(body, b, direction * -1.0f, distance, hit)) return distance;
        open = false;
        return -1.0f;
    });
    return open;
}

void PhysicsWorld::overlapSphere(const Vec3& center, float radius, std::vector<Entity>& out) const {
    Body probe;
    probe.shape = Collider::Sphere;
    probe.radius = radius;
    probe.position = center;
    updateBounds(probe, 0.0f);
    std::vector<Manifold> hits;
    std::vector<int> found;
    near(probe.aabbMin, probe.aabbMax, found);
    for (const int i : found) {
        const Body& b = bodies_[static_cast<std::size_t>(i)];
        hits.clear();
        if (!b.trigger && collideAll(b, probe, hits, 0.0f)) out.push_back(b.entity);
    }
}

void PhysicsWorld::setVelocity(Entity e, const Vec3& v) {
    if (Body* b = bodyOf(e)) {
        b->velocity = v;
        wake(*b);
    }
}

Vec3 PhysicsWorld::velocity(Entity e) const {
    const Body* b = bodyOf(e);
    return b != nullptr ? b->velocity : Vec3{};
}

Vec3 PhysicsWorld::angularVelocity(Entity e) const {
    const Body* b = bodyOf(e);
    return b != nullptr ? b->angular : Vec3{};
}

void PhysicsWorld::setAngularVelocity(Entity e, const Vec3& v) {
    if (Body* b = bodyOf(e)) {
        b->angular = v;
        wake(*b);
    }
}

void PhysicsWorld::applyImpulse(Entity e, const Vec3& impulse, const Vec3* point) {
    Body* b = bodyOf(e);
    if (b == nullptr || b->type != RigidBody::Dynamic) return;
    wake(*b);
    b->velocity += impulse * b->invMass;
    if (point != nullptr) b->angular += applyInverseInertia(*b, cross(*point - b->position, impulse));
}

void PhysicsWorld::teleport(Scene& scene, Entity e) {
    scene.updateTransforms();
    if (Body* b = bodyOf(e)) {
        Vec3 p;
        Quat q;
        Vec3 s;
        decomposeTransform(scene.transform(e).world, p, q, s);
        b->rotation = b->character ? Quat{} : q;
        b->position = p + rotate(b->rotation, b->offset);
        updateBounds(*b, kMargin);
        track(*b);
        wake(*b);
    }
}

}  // namespace orange
