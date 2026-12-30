// Contacts between triangle meshes and the convex shapes. Triangles are one sided: a body that ends up
// slightly behind a face is pushed back out through its front.
#include <algorithm>
#include <cmath>
#include <limits>

#include "engine/physics/PhysicsWorld.h"

namespace orange {
namespace {

constexpr int kMaxParts = 6;

struct Face {
    Vec3 v[3];
    Vec3 n{};
    std::uint32_t active = 0;
};

struct Contact {
    Vec3 normal{};
    Vec3 position{};
    float separation = 0;
};

// Closest point of a triangle. feature: 0 face, 1..3 edge (v[i-1], v[i]), 4..6 corner v[i-4].
Vec3 closest(const Face& f, const Vec3& p, int& feature) {
    const Vec3 ab = f.v[1] - f.v[0];
    const Vec3 ac = f.v[2] - f.v[0];
    const Vec3 ap = p - f.v[0];
    const float d1 = dot(ab, ap);
    const float d2 = dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) return feature = 4, f.v[0];
    const Vec3 bp = p - f.v[1];
    const float d3 = dot(ab, bp);
    const float d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) return feature = 5, f.v[1];
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) return feature = 1, f.v[0] + ab * (d1 / (d1 - d3));
    const Vec3 cp = p - f.v[2];
    const float d5 = dot(ab, cp);
    const float d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) return feature = 6, f.v[2];
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) return feature = 3, f.v[0] + ac * (d2 / (d2 - d6));
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0) return feature = 2, f.v[1] + (f.v[2] - f.v[1]) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
    const float k = 1.0f / (va + vb + vc);
    return feature = 0, f.v[0] + ab * (vb * k) + ac * (vc * k);
}

bool sticksOut(const Face& f, int feature) {
    if (feature == 0) return false;
    if (feature <= 3) return (f.active >> (feature - 1) & 1u) != 0;
    const int corner = feature - 4;
    return ((f.active >> corner | f.active >> ((corner + 2) % 3)) & 1u) != 0;
}

void roundContact(const Face& f, const Vec3& center, float radius, float margin, std::vector<Contact>& out) {
    const float plane = dot(center - f.v[0], f.n);
    if (plane > radius + margin || plane < -radius) return;
    int feature = 0;
    const Vec3 c = closest(f, center, feature);
    const Vec3 d = center - c;
    const float distance = length(d);
    if (distance - radius > margin) return;
    if (plane <= 0 && feature != 0) return;  // Beside or behind: a neighbour handles it.
    if (feature == 0 || !sticksOut(f, feature) || distance < 1e-6f) {
        // On a smooth seam the sphere touches the neighbour's face, not this edge.
        if (feature != 0 && distance > 1e-6f && dot(d, f.n) < 0.7f * distance) return;
        out.push_back({f.n, center - f.n * (0.5f * (radius + plane)), plane - radius});
        return;
    }
    const Vec3 n = d * (1.0f / distance);
    out.push_back({n, c + n * (0.5f * (distance - radius)), distance - radius});
}

// The point of a segment nearest to the triangle, refined because the distance is convex along it.
float nearestOnSegment(const Face& f, const Vec3& center, const Vec3& axis) {
    float lo = -1;
    float hi = 1;
    int feature = 0;
    const auto sample = [&](float t) {
        const Vec3 p = center + axis * t;
        return distanceSquared(p, closest(f, p, feature));
    };
    for (int i = 0; i < 24; ++i) {
        const float a = lo + (hi - lo) / 3;
        const float b = hi - (hi - lo) / 3;
        if (sample(a) <= sample(b)) hi = b;
        else lo = a;
    }
    return (lo + hi) * 0.5f;
}

int clip(Vec3* poly, int count, const Vec3& n, float limit) {
    Vec3 out[16];
    int kept = 0;
    for (int i = 0; i < count; ++i) {
        const Vec3& p = poly[i];
        const Vec3& q = poly[(i + 1) % count];
        const float dp = dot(n, p) - limit;
        const float dq = dot(n, q) - limit;
        if (dp <= 0 && kept < 16) out[kept++] = p;
        if (((dp < 0 && dq > 0) || (dp > 0 && dq < 0)) && kept < 16) out[kept++] = p + (q - p) * (dp / (dp - dq));
    }
    std::copy(out, out + kept, poly);
    return kept;
}

void boxContact(const Face& f, const Vec3& center, const Vec3* axes, const float* half, float margin, std::vector<Contact>& out) {
    Vec3 v[3];
    for (int i = 0; i < 3; ++i) v[i] = f.v[i] - center;
    const auto reach = [&](const Vec3& n) { return std::fabs(dot(axes[0], n)) * half[0] + std::fabs(dot(axes[1], n)) * half[1] + std::fabs(dot(axes[2], n)) * half[2]; };

    // Separation along the face normal. The box center has to be in front.
    const float middle = -dot(v[0], f.n);
    const float faceReach = reach(f.n);
    const float faceSeparation = middle - faceReach;
    if (faceSeparation > margin || middle < -0.5f * faceReach) return;

    float best = -std::numeric_limits<float>::max();
    Vec3 bestNormal{};
    int bestBox = -1;
    int bestEdge = -1;
    const auto test = [&](const Vec3& axis, int box, int edge) {
        float lo = std::numeric_limits<float>::max();
        float hi = -lo;
        for (const Vec3& p : v) {
            const float s = dot(p, axis);
            lo = std::min(lo, s);
            hi = std::max(hi, s);
        }
        const float r = reach(axis);
        // Both directions, but only the one that pushes the box towards the front of the triangle counts.
        const float up = lo - r;     // Triangle lies on the +axis side: normal is -axis.
        const float down = -hi - r;  // Triangle lies on the -axis side: normal is +axis.
        if (up > margin || down > margin) return false;
        const float s = std::max(up, down);
        const Vec3 n = up > down ? -axis : axis;
        if (s > best && dot(n, f.n) > -1e-3f) {
            best = s;
            bestNormal = n;
            bestBox = box;
            bestEdge = edge;
        }
        return true;
    };
    for (int i = 0; i < 3; ++i) {
        if (!test(axes[i], i, -1)) return;
    }
    for (int i = 0; i < 3; ++i) {
        for (int e = 0; e < 3; ++e) {
            const Vec3 axis = cross(axes[i], normalizedOrZero(f.v[(e + 1) % 3] - f.v[e]));
            const float l = length(axis);
            if (l > 0.02f && !test(axis * (1 / l), i, e)) return;
        }
    }

    // Leave the face only for a clearly better axis, and never for a seam that does not stick out.
    bool useFace = best <= faceSeparation + 0.005f + 0.02f * std::fabs(faceSeparation) || dot(bestNormal, f.n) > 0.999f;
    if (!useFace) {
        float top = -std::numeric_limits<float>::max();
        for (const Vec3& p : v) top = std::max(top, dot(p, bestNormal));
        std::uint32_t touching = 0;
        for (int i = 0; i < 3; ++i) {
            if (dot(v[i], bestNormal) > top - 1e-3f) touching |= 1u << i;
        }
        bool active = false;
        for (int e = 0; e < 3; ++e) {
            const std::uint32_t ends = 1u << e | 1u << ((e + 1) % 3);
            const bool whole = (touching & ends) == ends;
            const bool corner = (touching & (touching - 1)) == 0 && (touching & ends) != 0;
            if ((whole || corner) && (f.active >> e & 1u) != 0) active = true;
        }
        useFace = !active;
    }

    if (useFace) {
        // Clip the box face that looks at the triangle.
        int face = 0;
        float most = -1;
        for (int i = 0; i < 3; ++i) {
            const float c = std::fabs(dot(axes[i], f.n));
            if (c > most) {
                most = c;
                face = i;
            }
        }
        const Vec3 down = dot(axes[face], f.n) > 0 ? -axes[face] : axes[face];
        const Vec3 u = axes[(face + 1) % 3] * half[(face + 1) % 3];
        const Vec3 w = axes[(face + 2) % 3] * half[(face + 2) % 3];
        const Vec3 c = down * half[face];
        Vec3 poly[16] = {c + u + w, c - u + w, c - u - w, c + u - w};
        int count = 4;
        for (int e = 0; e < 3 && count > 0; ++e) {
            const Vec3 side = normalizedOrZero(cross(v[(e + 1) % 3] - v[e], f.n));
            count = clip(poly, count, side, dot(side, v[e]) + 1e-4f);
        }
        for (int i = 0; i < count; ++i) {
            const float s = dot(poly[i] - v[0], f.n);
            if (s <= margin) out.push_back({f.n, center + poly[i] - f.n * (0.5f * s), s});
        }
        return;
    }
    if (bestEdge >= 0) {
        // Edge of the box against an edge of the triangle.
        Vec3 p{};
        for (int k = 0; k < 3; ++k) {
            if (k != bestBox) p -= axes[k] * (half[k] * (dot(axes[k], bestNormal) > 0 ? 1.0f : -1.0f));
        }
        const Vec3 d1 = axes[bestBox];
        const Vec3 a = v[bestEdge];
        const Vec3 d2 = normalizedOrZero(v[(bestEdge + 1) % 3] - a);
        const float b = dot(d1, d2);
        const float denominator = 1 - b * b;
        if (denominator < 1e-5f) return;
        const Vec3 r = p - a;
        const float t = std::clamp((dot(d2, r) - b * dot(d1, r)) / denominator, 0.0f, length(v[(bestEdge + 1) % 3] - a));
        out.push_back({bestNormal, center + a + d2 * t + bestNormal * (0.5f * best), best});
        return;
    }
    // Face of the box: clip the triangle against it.
    Vec3 poly[16] = {v[0], v[1], v[2]};
    int count = 3;
    for (int k = 0; k < 3 && count > 0; ++k) {
        if (k == bestBox) continue;
        count = clip(poly, count, axes[k], half[k]);
        if (count > 0) count = clip(poly, count, -axes[k], half[k]);
    }
    for (int i = 0; i < count; ++i) {
        const float s = -dot(poly[i], bestNormal) - half[bestBox];
        if (s <= margin) out.push_back({bestNormal, center + poly[i] + bestNormal * (0.5f * s), s});
    }
}

}  // namespace

bool PhysicsWorld::collideAll(const Body& a, const Body& b, std::vector<Manifold>& out, float margin) {
    if (a.mesh != nullptr || b.mesh != nullptr) {
        if (a.mesh != nullptr && b.mesh != nullptr) return false;
        const std::size_t before = out.size();
        if (a.mesh != nullptr) collideMesh(a, b, false, out, margin);
        else collideMesh(b, a, true, out, margin);
        return out.size() > before;
    }
    Manifold m;
    if (!collide(a, b, m, margin)) return false;
    out.push_back(m);
    return true;
}

void PhysicsWorld::collideMesh(const Body& mesh, const Body& other, bool flip, std::vector<Manifold>& out, float margin) {
    // Work in the unscaled orientation of the mesh, so triangles only need a scale.
    const Quat inverse = conjugate(mesh.rotation);
    const Quat turn = inverse * other.rotation;
    const Vec3 center = rotate(inverse, other.position - mesh.position);
    const Vec3 axes[3] = {rotate(turn, Vec3{1, 0, 0}), rotate(turn, Vec3{0, 1, 0}), rotate(turn, Vec3{0, 0, 1})};
    const float half[3] = {other.half.x, other.half.y, other.half.z};
    Vec3 extent;
    if (other.shape == Collider::Box) {
        for (int i = 0; i < 3; ++i) extent += Vec3{std::fabs(axes[i].x), std::fabs(axes[i].y), std::fabs(axes[i].z)} * half[i];
    } else {
        extent = Vec3{std::fabs(axes[1].x), std::fabs(axes[1].y), std::fabs(axes[1].z)} * other.halfSegment + Vec3{other.radius, other.radius, other.radius};
    }
    extent += Vec3{margin, margin, margin};
    const Vec3 k = mesh.meshScale;
    const Vec3 toLocal{1 / k.x, 1 / k.y, 1 / k.z};
    const Vec3 p = (center - extent) * toLocal;
    const Vec3 q = (center + extent) * toLocal;
    const bool mirrored = k.x * k.y * k.z < 0;

    static thread_local std::vector<Contact> contacts;
    contacts.clear();
    mesh.mesh->query(minVec(p, q), maxVec(p, q), [&](int index) {
        const CollisionMesh::Triangle& t = mesh.mesh->triangles()[static_cast<std::size_t>(index)];
        Face f;
        for (int i = 0; i < 3; ++i) f.v[i] = t.v[i] * k;
        f.active = t.activeEdges;
        if (mirrored) {
            // Swapping two corners flips the winding back. Edges 0 and 2 trade places with it.
            std::swap(f.v[1], f.v[2]);
            f.active = (t.activeEdges >> 2 & 1u) | (t.activeEdges & 2u) | (t.activeEdges & 1u) << 2;
        }
        f.n = normalizedOrZero(cross(f.v[1] - f.v[0], f.v[2] - f.v[0]));
        if (lengthSquared(f.n) < 0.5f) return;
        if (other.shape == Collider::Box) {
            boxContact(f, center, axes, half, margin, contacts);
        } else if (other.halfSegment < 1e-5f) {
            roundContact(f, center, other.radius, margin, contacts);
        } else {
            const Vec3 axis = axes[1] * other.halfSegment;
            const float best = nearestOnSegment(f, center, axis);
            roundContact(f, center - axis, other.radius, margin, contacts);
            roundContact(f, center + axis, other.radius, margin, contacts);
            if (std::fabs(best) < 0.95f) roundContact(f, center + axis * best, other.radius, margin, contacts);
        }
    });
    if (contacts.empty()) return;

    // Group by direction, deepest first, so the contact that matters most defines each group's normal.
    std::stable_sort(contacts.begin(), contacts.end(), [](const Contact& x, const Contact& y) { return x.separation < y.separation; });
    static thread_local std::vector<Vec3> points;
    static thread_local std::vector<float> separations;
    std::size_t left = contacts.size();
    for (int part = 0; part < kMaxParts && left > 0; ++part) {
        Manifold m;
        const Vec3 n = contacts[0].normal;
        m.normal = n;
        points.clear();
        separations.clear();
        std::size_t rest = 0;
        for (std::size_t i = 0; i < left; ++i) {
            const Contact c = contacts[i];
            if (dot(c.normal, n) < 0.99f) {
                contacts[rest++] = c;
                continue;
            }
            const bool repeated = std::any_of(points.begin(), points.end(), [&](const Vec3& o) { return distanceSquared(o, c.position) < 1e-4f; });
            if (repeated) continue;
            points.push_back(c.position);
            separations.push_back(c.separation);
        }
        left = rest;
        reduce(m, points.data(), separations.data(), static_cast<int>(points.size()));
        m.normal = rotate(mesh.rotation, flip ? -n : n);
        for (int i = 0; i < m.count; ++i) m.points[i].position = mesh.position + rotate(mesh.rotation, m.points[i].position);
        out.push_back(m);
    }
}

}  // namespace orange
