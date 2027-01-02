#include "engine/geometry/Sculpt.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>

#include "engine/assets/AssetLibrary.h"
#include "engine/core/Jobs.h"
#include "engine/core/Calc.h"

namespace orange {
namespace {

std::size_t at_(int i) { return static_cast<std::size_t>(i); }

}  // namespace

void Sculptor::reset(const PolyMesh& mesh) {
    const std::size_t points = mesh.points.size(), faces = mesh.faces.size();
    triangles_.clear();
    triangleFace_.clear();
    normals_.resize(faces);
    faces_.first.assign(points + 1, 0);
    neighbors_.first.assign(points + 1, 0);
    vertices_.clear();
    touched_.clear();
    marks_.assign(points, 0);
    std::vector<std::vector<int>> cut(faces);
    Jobs::inPieces(faces, 512, [&](std::size_t f) {
        cut[f] = mesh.triangles(static_cast<int>(f));
        normals_[f] = mesh.normal(static_cast<int>(f));
    });
    for (std::size_t f = 0; f < faces; ++f) {
        const std::vector<int>& p = mesh.faces[f].points;
        for (const int c : cut[f]) triangles_.push_back(static_cast<std::uint32_t>(p[at_(c)]));
        triangleFace_.insert(triangleFace_.end(), cut[f].size() / 3, static_cast<int>(f));
        for (const int i : p) {
            ++faces_.first[at_(i) + 1];
            neighbors_.first[at_(i) + 1] += 2;
        }
    }
    for (std::size_t i = 0; i < points; ++i) {
        faces_.first[i + 1] += faces_.first[i];
        neighbors_.first[i + 1] += neighbors_.first[i];
    }
    faces_.all.resize(at_(faces_.first[points]));
    neighbors_.all.resize(at_(neighbors_.first[points]));
    std::vector<int> nextFace = faces_.first, nextPoint = neighbors_.first;
    for (std::size_t f = 0; f < faces; ++f) {
        const std::vector<int>& p = mesh.faces[f].points;
        for (std::size_t i = 0; i < p.size(); ++i) {
            faces_.all[at_(nextFace[at_(p[i])]++)] = static_cast<int>(f);
            // Inside a closed surface each one comes twice, so all of them count the same.
            neighbors_.all[at_(nextPoint[at_(p[i])]++)] = p[(i + 1) % p.size()];
            neighbors_.all[at_(nextPoint[at_(p[i])]++)] = p[(i + p.size() - 1) % p.size()];
        }
    }
    begin(mesh);
}

int Sculptor::ray(const PolyMesh& mesh, const Vec3& from, const Vec3& way, float& distance) const {
    std::mutex lock;
    int best = -1;
    const std::size_t count = triangleFace_.size();
    constexpr std::size_t kPiece = 8192;
    Jobs::inPieces((count + kPiece - 1) / kPiece, 1, [&](std::size_t piece) {
        float nearest = distance;
        int found = -1;
        for (std::size_t i = piece * kPiece; i < std::min(count, (piece + 1) * kPiece); ++i) {
            const Vec3& a = mesh.points[triangles_[i * 3]];
            const Vec3 e1 = mesh.points[triangles_[i * 3 + 1]] - a, e2 = mesh.points[triangles_[i * 3 + 2]] - a;
            const Vec3 h = cross(way, e2);
            const float det = dot(e1, h);
            if (det < 1e-14f) continue;
            const Vec3 o = from - a;
            const float u = dot(o, h);
            if (u < 0 || u > det) continue;
            const Vec3 q = cross(o, e1);
            const float v = dot(way, q);
            if (v < 0 || u + v > det) continue;
            const float t = dot(e2, q) / det;
            if (t <= 0 || t >= nearest) continue;
            nearest = t;
            found = triangleFace_[i];
        }
        if (found < 0) return;
        const std::lock_guard hold(lock);
        if (nearest < distance || (nearest == distance && found < best)) {
            distance = nearest;
            best = found;
        }
    });
    return best;
}

void Sculptor::begin(const PolyMesh& mesh) {
    starts_ = mesh.points;
    held_[0].clear();
    held_[1].clear();
}

// Points that hang together with the face inside of the brush, and how much it does to them. So the other side of a
// thin wall stays as it is.
std::vector<std::pair<int, float>> Sculptor::reach(const PolyMesh& mesh, const SculptBrush& b, const Vec3& at, int face) const {
    std::vector<std::pair<int, float>> out;
    if (face < 0 || at_(face) >= mesh.faces.size()) return out;
    std::vector<int> open;
    std::vector<int> seen;
    const auto add = [&](int p) {
        if (marks_[at_(p)] != 0) return;
        marks_[at_(p)] = 1;
        seen.push_back(p);
        const float d = length(mesh.points[at_(p)] - at) / std::max(b.radius, 1e-6f);
        if (d >= 1) return;
        const float hard = std::clamp(b.hardness, 0.0f, 0.95f);
        const float t = std::clamp((1 - d) / (1 - hard), 0.0f, 1.0f);
        out.emplace_back(p, t * t * (3 - 2 * t));
        open.push_back(p);
    };
    for (const int p : mesh.faces[at_(face)].points) add(p);
    while (!open.empty()) {
        const int p = open.back();
        open.pop_back();
        for (const int* n = neighbors_.begin(p); n != neighbors_.end(p); ++n) add(*n);
    }
    for (const int p : seen) marks_[at_(p)] = 0;
    std::sort(out.begin(), out.end());
    return out;
}

Vec3 Sculptor::pointNormal(const PolyMesh& mesh, int point) const {
    Vec3 n;
    for (const int* f = faces_.begin(point); f != faces_.end(point); ++f) n += normals_[at_(*f)] * mesh.area(*f);
    return normalizedOrZero(n);
}

bool Sculptor::touch(PolyMesh& mesh, const SculptBrush& b, const Vec3& at, int face, float seconds) {
    const std::vector<std::pair<int, float>> in = reach(mesh, b, at, face);
    if (in.empty()) return false;
    // The same in a second, whatever the frame rate.
    const float share = 1 - calc::exp(-std::clamp(b.strength, 0.0f, 1.0f) * 12 * seconds);
    const float step = b.radius * std::clamp(b.strength, 0.0f, 1.0f) * 1.5f * seconds * (b.lower ? -1.0f : 1.0f);
    Vec3 normal, middle;
    float all = 0;
    std::vector<Vec3> normals(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        normals[i] = pointNormal(mesh, in[i].first);
        normal += normals[i] * in[i].second;
        middle += mesh.points[at_(in[i].first)] * in[i].second;
        all += in[i].second;
    }
    if (all <= 0) return false;
    normal = normalizedOrZero(normal);
    middle = middle * (1 / all);
    std::vector<Vec3> to(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        const auto [p, w] = in[i];
        const Vec3& now = mesh.points[at_(p)];
        Vec3 by;
        switch (b.mode) {
            case SculptBrush::Raise: by = normal * (step * w); break;
            case SculptBrush::Inflate: by = normals[i] * (step * w); break;
            case SculptBrush::Flatten: by = normal * (-dot(now - middle, normal) * share * w * (b.lower ? -0.3f : 1.0f)); break;
            case SculptBrush::Pinch: {
                const Vec3 d = at - now;
                by = (d - normal * dot(d, normal)) * (share * w * 0.35f * (b.lower ? -1.0f : 1.0f));
                break;
            }
            default: {
                Vec3 mean;
                int n = 0;
                for (const int* k = neighbors_.begin(p); k != neighbors_.end(p); ++k, ++n) mean += mesh.points[at_(*k)];
                if (n > 0) by = (mean * (1.0f / static_cast<float>(n)) - now) * (share * w);
                break;
            }
        }
        to[i] = now + by;
    }
    for (std::size_t i = 0; i < in.size(); ++i) {
        mesh.points[at_(in[i].first)] = to[i];
        touched_.push_back(in[i].first);
    }
    return true;
}

namespace {

// The place on the other side, if there is a surface near it.
int across(const PolyMesh& mesh, const std::vector<std::uint32_t>& triangles, const std::vector<int>& faceOf, const Vec3& at, float radius) {
    std::atomic<int> best{-1};
    std::mutex lock;
    float nearest = radius * radius;
    const std::size_t count = faceOf.size();
    constexpr std::size_t kPiece = 8192;
    Jobs::inPieces((count + kPiece - 1) / kPiece, 1, [&](std::size_t piece) {
        float mine = radius * radius;
        int found = -1;
        for (std::size_t i = piece * kPiece; i < std::min(count, (piece + 1) * kPiece); ++i) {
            const Vec3 c = (mesh.points[triangles[i * 3]] + mesh.points[triangles[i * 3 + 1]] + mesh.points[triangles[i * 3 + 2]]) * (1.0f / 3);
            const float d = lengthSquared(c - at);
            if (d >= mine) continue;
            mine = d;
            found = faceOf[i];
        }
        const std::lock_guard hold(lock);
        if (found >= 0 && (mine < nearest || (mine == nearest && found < best))) {
            nearest = mine;
            best = found;
        }
    });
    return best;
}

Vec3 flipped(const Vec3& v) { return {-v.x, v.y, v.z}; }

}  // namespace

bool Sculptor::dab(PolyMesh& mesh, const SculptBrush& b, const Vec3& at, int face, float seconds) {
    touched_.clear();
    bool any = touch(mesh, b, at, face, seconds);
    // In the middle both sides are the same place, and the brush must not work twice there.
    if (b.mirror && std::fabs(at.x) > b.radius * 0.02f) any |= touch(mesh, b, flipped(at), across(mesh, triangles_, triangleFace_, flipped(at), b.radius), seconds);
    std::sort(touched_.begin(), touched_.end());
    touched_.erase(std::unique(touched_.begin(), touched_.end()), touched_.end());
    return any;
}

bool Sculptor::grab(PolyMesh& mesh, const SculptBrush& b, const Vec3& at, int face, const Vec3& by) {
    touched_.clear();
    if (held_[0].empty()) {
        held_[0] = reach(mesh, b, at, face);
        if (b.mirror) held_[1] = reach(mesh, b, flipped(at), across(mesh, triangles_, triangleFace_, flipped(at), b.radius));
    }
    for (int side = 0; side < 2; ++side) {
        for (const auto& [p, w] : held_[side]) {
            if (marks_[at_(p)] == 0) mesh.points[at_(p)] = starts_[at_(p)];
            marks_[at_(p)] = 1;
            mesh.points[at_(p)] += (side == 0 ? by : flipped(by)) * w;
            touched_.push_back(p);
        }
    }
    for (const int p : touched_) marks_[at_(p)] = 0;
    std::sort(touched_.begin(), touched_.end());
    touched_.erase(std::unique(touched_.begin(), touched_.end()), touched_.end());
    return !touched_.empty();
}

void Sculptor::touch(const std::vector<std::pair<int, Vec3>>& points) {
    touched_.clear();
    for (const auto& [p, at] : points) {
        if (at_(p) < starts_.size()) touched_.push_back(p);
    }
}

std::vector<std::pair<int, Vec3>> Sculptor::moved(const PolyMesh& mesh) const {
    std::vector<std::pair<int, Vec3>> out;
    for (std::size_t i = 0; i < starts_.size() && i < mesh.points.size(); ++i) {
        if (lengthSquared(starts_[i] - mesh.points[i]) > 0) out.emplace_back(static_cast<int>(i), starts_[i]);
    }
    return out;
}

std::vector<int> Sculptor::under(const PolyMesh& mesh, const Vec3& at, int face, float radius) const {
    SculptBrush b;
    b.radius = radius;
    std::vector<int> out;
    if (face >= 0) out.push_back(face);
    for (const auto& [p, w] : reach(mesh, b, at, face)) out.insert(out.end(), faces_.begin(p), faces_.end(p));
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// ---- The picture ------------------------------------------------------------------------------------------

Vec3 Sculptor::vertexNormal(const PolyMesh& mesh, int vertex) const {
    const Corner& c = vertices_[at_(vertex)];
    const int point = mesh.faces[at_(c.face)].points[at_(c.corner)];
    const Vec3& here = mesh.points[at_(point)];
    Vec3 n;
    for (const int* f = blend_.begin(vertex); f != blend_.end(vertex); ++f) {
        // By the angle that a face takes up here, as in PolyMesh::build().
        const std::vector<int>& q = mesh.faces[at_(*f)].points;
        const std::size_t k = static_cast<std::size_t>(std::find(q.begin(), q.end(), point) - q.begin());
        const Vec3 u = normalizedOrZero(mesh.points[at_(q[(k + 1) % q.size()])] - here);
        const Vec3 v = normalizedOrZero(mesh.points[at_(q[(k + q.size() - 1) % q.size()])] - here);
        n += normals_[at_(*f)] * calc::acos(std::clamp(dot(u, v), -1.0f, 1.0f));
    }
    n = normalizedOrZero(n);
    if (lengthSquared(n) < 0.5f) n = normals_[at_(c.face)];
    return lengthSquared(n) > 0.5f ? n : Vec3{0, 1, 0};
}

void Sculptor::build(const PolyMesh& mesh, std::vector<MeshAsset>& out) {
    out.clear();
    out.resize(at_(mesh.slots()));
    vertices_.clear();
    blend_.first.assign(1, 0);
    blend_.all.clear();
    const float least = calc::cos(radians(std::clamp(mesh.smooth, 0.0f, 180.0f)) + 1e-4f);
    std::vector<int> firstOf(mesh.faces.size() + 1, 0);
    for (std::size_t f = 0; f < mesh.faces.size(); ++f) firstOf[f + 1] = firstOf[f] + static_cast<int>(mesh.faces[f].points.size());
    // Corners of one point that look the same are one vertex.
    std::vector<int> vertexAt(at_(firstOf.back()), -1);
    std::vector<int> mine;
    std::vector<int> count(out.size(), 0);
    std::vector<std::vector<int>> cornersOf(mesh.points.size());
    for (std::size_t f = 0; f < mesh.faces.size(); ++f) {
        const PolyFace& g = mesh.faces[f];
        for (std::size_t i = 0; i < g.points.size(); ++i) {
            mine.clear();
            for (const int* o = faces_.begin(g.points[i]); o != faces_.end(g.points[i]); ++o) {
                if (*o == static_cast<int>(f) || (mesh.smooth > 0 && dot(normals_[at_(*o)], normals_[f]) >= least)) mine.push_back(*o);
            }
            const Vec2 uv = mesh.uvAt(static_cast<int>(f), static_cast<int>(i));
            int found = -1;
            if (g.uv.size() == g.points.size()) {
                for (const int v : cornersOf[at_(g.points[i])]) {
                    const Corner& c = vertices_[at_(v)];
                    const PolyFace& h = mesh.faces[at_(c.face)];
                    if (c.slot != g.slot || h.uv.size() != h.points.size()) continue;
                    const Vec2 other = mesh.uvAt(c.face, c.corner);
                    if (std::fabs(other.x - uv.x) < 1e-5f && std::fabs(other.y - uv.y) < 1e-5f && std::equal(mine.begin(), mine.end(), blend_.begin(v), blend_.end(v))) found = v;
                }
            }
            if (found < 0) {
                found = static_cast<int>(vertices_.size());
                vertices_.push_back({static_cast<int>(f), static_cast<int>(i), g.slot, count[at_(g.slot)]++});
                blend_.all.insert(blend_.all.end(), mine.begin(), mine.end());
                blend_.first.push_back(static_cast<int>(blend_.all.size()));
                cornersOf[at_(g.points[i])].push_back(found);
            }
            vertexAt[at_(firstOf[f]) + i] = found;
        }
    }
    vertexOf_.first.assign(mesh.faces.size() + 1, 0);
    for (const int f : blend_.all) ++vertexOf_.first[at_(f) + 1];
    for (std::size_t f = 0; f < mesh.faces.size(); ++f) vertexOf_.first[f + 1] += vertexOf_.first[f];
    vertexOf_.all.resize(blend_.all.size());
    std::vector<int> next = vertexOf_.first;
    for (std::size_t v = 0; v < vertices_.size(); ++v) {
        for (const int* f = blend_.begin(static_cast<int>(v)); f != blend_.end(static_cast<int>(v)); ++f) vertexOf_.all[at_(next[at_(*f)]++)] = static_cast<int>(v);
    }
    for (std::size_t k = 0; k < out.size(); ++k) out[k].vertices.resize(at_(count[k]));
    Jobs::inPieces(vertices_.size(), 2048, [&](std::size_t v) {
        const Corner& c = vertices_[v];
        SourceVertex s;
        s.position = mesh.points[at_(mesh.faces[at_(c.face)].points[at_(c.corner)])];
        s.normal = vertexNormal(mesh, static_cast<int>(v));
        s.uv = mesh.uvAt(c.face, c.corner);
        out[at_(c.slot)].vertices[at_(c.place)] = AssetLibrary::pack(s);
    });
    for (std::size_t t = 0; t < triangleFace_.size(); ++t) {
        const std::size_t f = at_(triangleFace_[t]);
        const PolyFace& g = mesh.faces[f];
        for (std::size_t k = 0; k < 3; ++k) {
            const auto corner = static_cast<std::size_t>(std::find(g.points.begin(), g.points.end(), static_cast<int>(triangles_[t * 3 + k])) - g.points.begin());
            out[at_(g.slot)].indices.push_back(static_cast<std::uint32_t>(vertices_[at_(vertexAt[at_(firstOf[f]) + corner])].place));
        }
    }
    for (MeshAsset& m : out) {
        if (m.vertices.empty() || m.indices.empty()) {
            m.vertices.clear();
            m.indices.clear();
            continue;
        }
        m.lods.push_back(MeshLod{0, static_cast<std::uint32_t>(m.indices.size()), 0.0f});
        m.boundsMin = m.boundsMax = m.vertices[0].position;
        for (const PackedVertex& v : m.vertices) {
            m.boundsMin = minVec(m.boundsMin, v.position);
            m.boundsMax = maxVec(m.boundsMax, v.position);
        }
        m.center = (m.boundsMin + m.boundsMax) * 0.5f;
        m.radius = length(m.boundsMax - m.boundsMin) * 0.5f;
    }
}

std::vector<bool> Sculptor::refresh(const PolyMesh& mesh, std::vector<MeshAsset*>& meshes) {
    std::vector<bool> changed(meshes.size(), false);
    std::vector<int> faces;
    for (const int p : touched_) faces.insert(faces.end(), faces_.begin(p), faces_.end(p));
    std::sort(faces.begin(), faces.end());
    faces.erase(std::unique(faces.begin(), faces.end()), faces.end());
    Jobs::inPieces(faces.size(), 1024, [&](std::size_t i) { normals_[at_(faces[i])] = mesh.normal(faces[i]); });
    std::vector<int> vertices;
    for (const int f : faces) vertices.insert(vertices.end(), vertexOf_.begin(f), vertexOf_.end(f));
    std::sort(vertices.begin(), vertices.end());
    vertices.erase(std::unique(vertices.begin(), vertices.end()), vertices.end());
    Jobs::inPieces(vertices.size(), 512, [&](std::size_t i) {
        const Corner& c = vertices_[at_(vertices[i])];
        SourceVertex s;
        s.position = mesh.points[at_(mesh.faces[at_(c.face)].points[at_(c.corner)])];
        s.normal = vertexNormal(mesh, vertices[i]);
        s.uv = mesh.uvAt(c.face, c.corner);
        if (at_(c.slot) < meshes.size() && at_(c.place) < meshes[at_(c.slot)]->vertices.size()) meshes[at_(c.slot)]->vertices[at_(c.place)] = AssetLibrary::pack(s);
    });
    for (const int v : vertices) {
        const Corner& c = vertices_[at_(v)];
        if (at_(c.slot) >= meshes.size()) continue;
        MeshAsset& m = *meshes[at_(c.slot)];
        const Vec3& p = mesh.points[at_(mesh.faces[at_(c.face)].points[at_(c.corner)])];
        m.boundsMin = minVec(m.boundsMin, p);  // They only grow until the shape is finished.
        m.boundsMax = maxVec(m.boundsMax, p);
        changed[at_(c.slot)] = true;
    }
    for (std::size_t k = 0; k < meshes.size(); ++k) {
        if (!changed[k]) continue;
        meshes[k]->center = (meshes[k]->boundsMin + meshes[k]->boundsMax) * 0.5f;
        meshes[k]->radius = length(meshes[k]->boundsMax - meshes[k]->boundsMin) * 0.5f;
    }
    return changed;
}

}  // namespace orange
