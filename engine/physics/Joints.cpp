// Joint constraints. They run inside the same substeps as contacts, with the same soft position correction.
#include <algorithm>
#include <cmath>

#include "engine/physics/PhysicsWorld.h"

namespace orange {
namespace {

struct Mat3 {
    Vec3 c[3];  // Columns.
};

Vec3 solve3(const Mat3& m, const Vec3& b) {
    const Vec3 r0 = cross(m.c[1], m.c[2]);
    const float det = dot(m.c[0], r0);
    if (std::fabs(det) < 1e-12f) return Vec3{};
    const float k = 1.0f / det;
    return Vec3{dot(b, r0) * k, dot(b, cross(m.c[2], m.c[0])) * k, dot(b, cross(m.c[0], m.c[1])) * k};
}

// Rotation vector (axis times angle) of the short way round.
Vec3 rotationVector(Quat q) {
    if (q.w < 0) q = Quat{-q.x, -q.y, -q.z, -q.w};
    const Vec3 v{q.x, q.y, q.z};
    const float s = length(v);
    return s > 1e-6f ? v * (2 * std::atan2(s, q.w) / s) : v * 2.0f;
}

Vec3 anyTangent(const Vec3& n) { return normalizedOrZero(std::fabs(n.x) > 0.7f ? cross(n, Vec3{0, 1, 0}) : cross(n, Vec3{1, 0, 0})); }

}  // namespace

// Matches joint components to bodies. A joint keeps the frames it was created with, so it remembers its rest pose.
void PhysicsWorld::syncJoints(Scene& scene) {
    Pool<Joint>& pool = scene.pool<Joint>();
    std::vector<JointState> old = std::move(joints_);
    joints_.clear();
    unlinked_.clear();
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Entity e = pool.entities()[i];
        const Joint& def = pool.data()[i];
        const auto self = index_.find(e);
        if (self == index_.end() || def.broken) continue;
        JointState j;
        j.entity = e;
        j.b = self->second;
        Entity other = kNoEntity;
        const Entity parent = scene.transform(e).parent;
        if (def.connected.empty()) {
            for (Entity p = parent; scene.valid(p) && other == kNoEntity; p = scene.transform(p).parent) {
                if (index_.count(p) != 0) other = p;
            }
        } else {
            // Siblings first, so copies of a prefab connect within themselves.
            if (scene.valid(parent)) {
                for (const Entity c : scene.transform(parent).children) {
                    if (c != e && other == kNoEntity && scene.info(c).name == def.connected) other = c;
                }
            }
            if (other == kNoEntity) other = scene.find(def.connected);
            if (index_.count(other) == 0 || other == e) continue;
        }
        j.other = other;
        j.a = other != kNoEntity ? index_.at(other) : -1;
        const Body& b = bodies_[static_cast<std::size_t>(j.b)];
        const Body& a = j.a >= 0 ? bodies_[static_cast<std::size_t>(j.a)] : ground_;
        if (a.type != RigidBody::Dynamic && b.type != RigidBody::Dynamic) continue;
        const auto known = std::find_if(old.begin(), old.end(), [&](const JointState& o) { return o.entity == e && o.other == other && o.def.type == def.type && lengthSquared(o.def.anchor - def.anchor) == 0 && lengthSquared(o.def.axis - def.axis) == 0; });
        if (known != old.end()) {
            const int bodyA = j.a;
            const int bodyB = j.b;
            const bool changed = known->def.motorSpeed != def.motorSpeed || known->def.motorTorque != def.motorTorque || known->def.limited != def.limited || known->def.swing != def.swing || known->def.friction != def.friction || known->def.lowerAngle != def.lowerAngle ||
                                 known->def.upperAngle != def.upperAngle || known->def.length != def.length || known->def.frequency != def.frequency;
            j = *known;
            j.a = bodyA;
            j.b = bodyB;
            if (changed) {
                wake(bodies_[static_cast<std::size_t>(j.b)]);
                if (j.a >= 0) wake(bodies_[static_cast<std::size_t>(j.a)]);
            }
        } else {
            const Transform& t = scene.transform(e);
            Vec3 p;
            Quat q;
            Vec3 s;
            decomposeTransform(t.world, p, q, s);
            const Vec3 anchor = transformPoint(t.world, def.anchor);
            const Vec3 axis = normalizedOrZero(rotate(q, def.axis));
            j.anchorB = rotate(conjugate(b.rotation), anchor - b.position);
            j.anchorA = rotate(conjugate(a.rotation), anchor - a.position);
            if (def.type == Joint::Distance && j.a >= 0) j.anchorA = Vec3{};  // Rope from the middle of the other body.
            if (def.type == Joint::Distance && j.a < 0) j.anchorA = anchor + Vec3{0, std::max(def.length, 0.01f), 0};
            j.axisB = rotate(conjugate(b.rotation), lengthSquared(axis) > 0.5f ? axis : Vec3{0, 1, 0});
            j.axisA = rotate(conjugate(a.rotation), rotate(b.rotation, j.axisB));
            j.reference = conjugate(a.rotation) * b.rotation;
            const Vec3 span = b.position + rotate(b.rotation, j.anchorB) - a.position - rotate(a.rotation, j.anchorA);
            j.restLength = length(span);
        }
        j.def = def;
        if (!def.collide && other != kNoEntity) unlinked_.push_back(other < e ? (static_cast<std::uint64_t>(other) << 32) | e : (static_cast<std::uint64_t>(e) << 32) | other);
        joints_.push_back(j);
    }
    std::sort(unlinked_.begin(), unlinked_.end());
}

bool PhysicsWorld::jointActive(const JointState& j) const {
    const Body& b = bodies_[static_cast<std::size_t>(j.b)];
    const Body& a = j.a >= 0 ? bodies_[static_cast<std::size_t>(j.a)] : ground_;
    return !j.broken && ((a.type == RigidBody::Dynamic && !a.asleep) || (b.type == RigidBody::Dynamic && !b.asleep));
}

void PhysicsWorld::warmStartJoints() {
    for (JointState& j : joints_) {
        if (!jointActive(j)) continue;
        Body& b = bodies_[static_cast<std::size_t>(j.b)];
        Body& a = j.a >= 0 ? bodies_[static_cast<std::size_t>(j.a)] : ground_;
        const Vec3 rA = rotate(a.rotation, j.anchorA);
        const Vec3 rB = rotate(b.rotation, j.anchorB);
        const Vec3 turn = j.angular + rotate(a.rotation, j.axisA) * (j.motor + j.lower - j.upper);
        a.velocity -= j.linear * a.invMass;
        a.angular -= inverseInertia(a, cross(rA, j.linear) + turn);
        b.velocity += j.linear * b.invMass;
        b.angular += inverseInertia(b, cross(rB, j.linear) + turn);
    }
}

void PhysicsWorld::solveJoints(float h, bool useBias, float biasRate, float massScale, float impulseScale) {
    const float invH = 1.0f / h;
    const float ms = useBias ? massScale : 1.0f;
    const float is = useBias ? impulseScale : 0.0f;
    for (JointState& j : joints_) {
        if (!jointActive(j)) continue;
        Body& b = bodies_[static_cast<std::size_t>(j.b)];
        Body& a = j.a >= 0 ? bodies_[static_cast<std::size_t>(j.a)] : ground_;
        const auto twist = [&](const Vec3& impulse) {
            a.angular -= inverseInertia(a, impulse);
            b.angular += inverseInertia(b, impulse);
        };

        if (j.def.type == Joint::Hinge) {
            const Vec3 axis = rotate(a.rotation, j.axisA);
            const float mass = dot(axis, inverseInertia(a, axis)) + dot(axis, inverseInertia(b, axis));
            const float inverse = mass > 0 ? 1.0f / mass : 0.0f;
            const auto spin = [&] { return dot(b.angular - a.angular, axis); };
            if (j.def.motorTorque > 0) {
                const float limit = j.def.motorTorque * h;
                const float total = std::clamp(j.motor - inverse * (spin() - radians(j.def.motorSpeed)), -limit, limit);
                twist(axis * (total - j.motor));
                j.motor = total;
            } else {
                j.motor = 0;
            }
            if (j.def.limited) {
                const Quat d = conjugate(a.rotation * j.reference) * b.rotation;
                const float angle = [&] {
                    float v = 2 * std::atan2(dot(Vec3{d.x, d.y, d.z}, j.axisB), d.w);
                    if (v > kPi) v -= 2 * kPi;
                    if (v < -kPi) v += 2 * kPi;
                    return v;
                }();
                const auto stop = [&](float room, float direction, float& impulse) {
                    float bias = 0;
                    float m = 1;
                    float soft = 0;
                    if (room > 0) bias = room * invH;
                    else if (useBias) {
                        bias = std::max(biasRate * room, -4.0f);
                        m = massScale;
                        soft = impulseScale;
                    }
                    const float total = std::max(0.0f, impulse - inverse * m * (spin() * direction + bias) - soft * impulse);
                    twist(axis * (direction * (total - impulse)));
                    impulse = total;
                };
                stop(angle - radians(j.def.lowerAngle), 1, j.lower);
                stop(radians(j.def.upperAngle) - angle, -1, j.upper);
            } else {
                j.lower = j.upper = 0;
            }
            // Keep the two axes parallel.
            const Vec3 u = anyTangent(axis);
            const Vec3 v = cross(axis, u);
            const Vec3 error = cross(axis, rotate(b.rotation, j.axisB));
            Vec3 kept = j.angular;
            j.angular = Vec3{};
            for (const Vec3& t : {u, v}) {
                const float m = dot(t, inverseInertia(a, t)) + dot(t, inverseInertia(b, t));
                if (m <= 0) continue;
                const float had = dot(kept, t);
                const float impulse = -(dot(b.angular - a.angular, t) + (useBias ? biasRate * dot(error, t) : 0.0f)) * ms / m - is * had;
                twist(t * impulse);
                j.angular += t * (had + impulse);
            }
        } else if (j.def.type == Joint::Fixed) {
            const Vec3 error = rotationVector(b.rotation * conjugate(a.rotation * j.reference));
            Mat3 k;
            for (int i = 0; i < 3; ++i) {
                const Vec3 e{i == 0 ? 1.0f : 0.0f, i == 1 ? 1.0f : 0.0f, i == 2 ? 1.0f : 0.0f};
                k.c[i] = inverseInertia(a, e) + inverseInertia(b, e);
            }
            const Vec3 impulse = solve3(k, b.angular - a.angular + (useBias ? error * biasRate : Vec3{})) * -ms - j.angular * is;
            twist(impulse);
            j.angular += impulse;
        } else if (j.def.type == Joint::Ball && j.def.limited) {
            if (j.def.friction > 0) {
                const Vec3 spin = b.angular - a.angular;
                const Vec3 n = normalizedOrZero(spin);
                const float k = dot(n, inverseInertia(a, n)) + dot(n, inverseInertia(b, n));
                if (k > 0) twist(n * -std::min(length(spin) / k, j.def.friction * h));
            }
            j.motor = 0;
            // One sided: pushes back once the room is used up. rate is how fast the room grows.
            const auto stop = [&](const Vec3& n, float room, float had) {
                const float k = dot(n, inverseInertia(a, n)) + dot(n, inverseInertia(b, n));
                if (k <= 0) return 0.0f;
                float bias = 0;
                float m = 1;
                float soft = 0;
                if (room > 0) bias = room * invH;
                else if (useBias) {
                    bias = std::max(biasRate * room, -4.0f);
                    m = massScale;
                    soft = impulseScale;
                }
                const float total = std::max(0.0f, had - m / k * (dot(b.angular - a.angular, n) + bias) - soft * had);
                twist(n * (total - had));
                return total;
            };
            const Vec3 from = rotate(a.rotation, j.axisA);
            const Vec3 to = rotate(b.rotation, j.axisB);
            // Around n the lean gets smaller.
            const Vec3 n = normalizedOrZero(cross(to, from));
            const float had = std::max(dot(j.angular, n), 0.0f);
            twist(n * had - j.angular);  // What the warm start pushed in a direction that no longer fits.
            j.angular = n * (lengthSquared(n) > 0.5f ? stop(n, radians(j.def.swing) - std::acos(std::clamp(dot(from, to), -1.0f, 1.0f)), had) : 0.0f);
            const Quat d = conjugate(a.rotation * j.reference) * b.rotation;
            float angle = 2 * std::atan2(dot(Vec3{d.x, d.y, d.z}, j.axisB), d.w);
            if (angle > kPi) angle -= 2 * kPi;
            if (angle < -kPi) angle += 2 * kPi;
            j.lower = stop(from, angle - radians(j.def.lowerAngle), j.lower);
            j.upper = stop(-from, radians(j.def.upperAngle) - angle, j.upper);
        } else {
            j.angular = Vec3{};
            j.motor = j.lower = j.upper = 0;
        }

        const Vec3 rA = rotate(a.rotation, j.anchorA);
        const Vec3 rB = rotate(b.rotation, j.anchorB);
        const Vec3 error = b.position + rB - a.position - rA;
        const Vec3 speed = b.velocity + cross(b.angular, rB) - a.velocity - cross(a.angular, rA);
        const auto pull = [&](const Vec3& impulse) {
            a.velocity -= impulse * a.invMass;
            a.angular -= inverseInertia(a, cross(rA, impulse));
            b.velocity += impulse * b.invMass;
            b.angular += inverseInertia(b, cross(rB, impulse));
        };
        if (j.def.type == Joint::Distance) {
            const float distance = length(error);
            const Vec3 n = distance > 1e-6f ? error * (1.0f / distance) : Vec3{0, -1, 0};
            const Vec3 ra = cross(rA, n);
            const Vec3 rb = cross(rB, n);
            const float k = a.invMass + b.invMass + dot(ra, inverseInertia(a, ra)) + dot(rb, inverseInertia(b, rb));
            if (k <= 0) continue;
            const float c = distance - (j.def.length > 0 ? j.def.length : j.restLength);
            const float had = dot(j.linear, n);
            float impulse = 0;
            if (j.def.frequency > 0) {  // A spring, solved implicitly so any stiffness is stable.
                const float omega = 2 * kPi * j.def.frequency;
                const float a1 = 2 * j.def.damping + h * omega;
                const float a2 = h * omega * a1;
                const float a3 = 1 / (1 + a2);
                impulse = -(dot(speed, n) + c * omega / a1) * (a2 * a3) / k - a3 * had;
            } else {
                impulse = -(dot(speed, n) + (useBias ? std::clamp(biasRate * c, -4.0f, 4.0f) : 0.0f)) * ms / k - is * had;
            }
            pull(n * impulse);
            j.linear = n * (had + impulse);
        } else {
            Mat3 k;
            for (int i = 0; i < 3; ++i) {
                const Vec3 e{i == 0 ? 1.0f : 0.0f, i == 1 ? 1.0f : 0.0f, i == 2 ? 1.0f : 0.0f};
                k.c[i] = e * (a.invMass + b.invMass) + cross(inverseInertia(a, cross(rA, e)), rA) + cross(inverseInertia(b, cross(rB, e)), rB);
            }
            const Vec3 impulse = solve3(k, speed + (useBias ? error * biasRate : Vec3{})) * -ms - j.linear * is;
            pull(impulse);
            j.linear += impulse;
        }
        if (j.def.breakForce > 0) j.peak = std::max(j.peak, length(j.linear) * invH);
    }
}

float PhysicsWorld::jointLean(Entity e) const {
    for (const JointState& j : joints_) {
        if (j.entity != e) continue;
        const Body& a = j.a >= 0 ? bodies_[static_cast<std::size_t>(j.a)] : ground_;
        return degrees(std::acos(std::clamp(dot(rotate(a.rotation, j.axisA), rotate(bodies_[static_cast<std::size_t>(j.b)].rotation, j.axisB)), -1.0f, 1.0f)));
    }
    return 0;
}

float PhysicsWorld::jointGap(Entity e) const {
    for (const JointState& j : joints_) {
        if (j.entity != e) continue;
        const Body& a = j.a >= 0 ? bodies_[static_cast<std::size_t>(j.a)] : ground_;
        const Body& b = bodies_[static_cast<std::size_t>(j.b)];
        return length(b.position + rotate(b.rotation, j.anchorB) - a.position - rotate(a.rotation, j.anchorA));
    }
    return 0;
}

void PhysicsWorld::breakJoints(Scene& scene) {
    for (JointState& j : joints_) {
        if (j.def.breakForce > 0 && j.peak > j.def.breakForce && !j.broken) {
            j.broken = true;
            if (Joint* def = scene.get<Joint>(j.entity)) def->broken = true;
            wake(bodies_[static_cast<std::size_t>(j.b)]);
            jointsStale_ = true;  // Collisions between the two come back.
        }
        j.peak = 0;
    }
}

}  // namespace orange
