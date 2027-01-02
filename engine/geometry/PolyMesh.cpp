#include "engine/geometry/PolyMesh.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>
#include <set>
#include <fstream>
#include <unordered_map>

#include "engine/assets/AssetLibrary.h"
#include "engine/core/Files.h"
#include "engine/core/Calc.h"

namespace orange {
namespace {

Vec2 operator+(const Vec2& a, const Vec2& b) { return {a.x + b.x, a.y + b.y}; }
Vec2 operator-(const Vec2& a, const Vec2& b) { return {a.x - b.x, a.y - b.y}; }
Vec2 operator*(const Vec2& a, float s) { return {a.x * s, a.y * s}; }

Vec3 loopNormal(const std::vector<Vec3>& p) {
    Vec3 n{};
    for (std::size_t i = 0; i < p.size(); ++i) n += cross(p[i] - p[0], p[(i + 1) % p.size()] - p[0]);
    return n;
}

// Two directions across a face, as pictures lie on it: to the right, and down.
void across(const Vec3& n, Vec3& right, Vec3& down) {
    if (std::fabs(n.y) > 0.999f || lengthSquared(n) < 0.5f) {
        right = Vec3{1, 0, 0};
        down = Vec3{0, 0, n.y < 0 ? -1.0f : 1.0f};
        return;
    }
    right = normalizedOrZero(cross(Vec3{0, 1, 0}, n));
    down = -cross(n, right);
}

// Gives every place on a face the spot of the picture that belongs there, also where a tool makes new corners.
struct FaceMap {
    bool own = false;
    Vec3 origin{}, du{}, dv{};
    Vec2 base{};
    FaceMap(const PolyMesh& mesh, int face) {
        const PolyFace& f = mesh.faces[static_cast<std::size_t>(face)];
        own = f.uv.size() == f.points.size() && !f.uv.empty();
        if (!own) return;
        // The corners that say most about it.
        const std::size_t n = f.points.size();
        float best = 0;
        std::size_t a = 0, b = 1, c = 2;
        for (std::size_t i = 0; i < n; ++i) {
            const Vec3 p = mesh.points[static_cast<std::size_t>(f.points[i])];
            const std::size_t j = (i + 1) % n, k = (i + n - 1) % n;
            const float size = lengthSquared(cross(mesh.points[static_cast<std::size_t>(f.points[j])] - p, mesh.points[static_cast<std::size_t>(f.points[k])] - p));
            if (size > best) {
                best = size;
                a = i;
                b = j;
                c = k;
            }
        }
        origin = mesh.points[static_cast<std::size_t>(f.points[a])];
        base = f.uv[a];
        if (best <= 0) return;
        const Vec3 e1 = mesh.points[static_cast<std::size_t>(f.points[b])] - origin;
        const Vec3 e2 = mesh.points[static_cast<std::size_t>(f.points[c])] - origin;
        const Vec2 t1 = f.uv[b] - base, t2 = f.uv[c] - base;
        const Vec3 nn = cross(e1, e2);
        const float inv = 1.0f / dot(nn, nn);
        const Vec3 g1 = cross(e2, nn) * inv;  // Along which only the share of e1 grows.
        const Vec3 g2 = cross(nn, e1) * inv;
        du = g1 * t1.x + g2 * t2.x;
        dv = g1 * t1.y + g2 * t2.y;
    }
    Vec2 at(const Vec3& p) const { return {base.x + dot(du, p - origin), base.y + dot(dv, p - origin)}; }
    void give(PolyFace& f, const PolyMesh& mesh) const {
        f.uv.clear();
        if (!own) return;
        for (const int i : f.points) f.uv.push_back(at(mesh.points[static_cast<std::size_t>(i)]));
    }
};

// Loops made of steps from one point to the next. Where a loop touches itself, it becomes two.
std::vector<std::vector<int>> trace(const std::vector<std::pair<int, int>>& steps, bool alsoOpen = false) {
    std::multimap<int, int> next(steps.begin(), steps.end());
    std::map<int, int> arrivals;
    for (const auto& [a, b] : steps) ++arrivals[b];
    std::vector<std::vector<int>> out;
    const auto follow = [&](int start, bool open) {
        std::vector<int> path{start};
        for (;;) {
            const auto it = next.find(path.back());
            if (it == next.end()) break;
            const int to = it->second;
            next.erase(it);
            const auto there = std::find(path.begin(), path.end(), to);
            if (there == path.end()) {
                path.push_back(to);
                continue;
            }
            if (path.end() - there > 2) out.emplace_back(there, path.end());
            path.erase(there + 1, path.end());
        }
        if (open && path.size() > 1) out.push_back(std::move(path));
    };
    for (const auto& [a, b] : steps) {
        if (arrivals.count(a) == 0 && next.count(a) != 0) follow(a, alsoOpen);
    }
    while (!next.empty()) follow(next.begin()->first, alsoOpen);
    return out;
}

// Gives the corners of a group of faces that stay together one number each. Faces that only touch at a point do not.
class Corners {
public:
    Corners(const PolyMesh& mesh, const std::vector<int>& region) {
        std::map<PolyEdge, int> first;
        for (const int f : region) {
            const std::vector<int>& p = mesh.faces[static_cast<std::size_t>(f)].points;
            for (const int q : p) up_.emplace(std::pair{f, q}, std::pair{f, q});
            for (std::size_t i = 0; i < p.size(); ++i) {
                const int a = p[i], b = p[(i + 1) % p.size()];
                const auto [it, fresh] = first.emplace(PolyMesh::edge(a, b), f);
                if (fresh) continue;
                up_[root({f, a})] = root({it->second, a});
                up_[root({f, b})] = root({it->second, b});
            }
        }
    }
    std::pair<int, int> root(std::pair<int, int> x) {
        while (up_.at(x) != x) x = up_[x] = up_.at(up_.at(x));
        return x;
    }

private:
    std::map<std::pair<int, int>, std::pair<int, int>> up_;
};

template <class T>
void unique(std::vector<T>& v) {
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
}

// Both faces as one, if what they share is one piece of their rims.
bool unite(const std::vector<int>& a, const std::vector<int>& b, std::vector<int>& out) {
    std::vector<std::pair<int, int>> steps;
    std::set<std::pair<int, int>> other;
    for (std::size_t i = 0; i < b.size(); ++i) other.emplace(b[i], b[(i + 1) % b.size()]);
    std::size_t shared = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const int p = a[i], q = a[(i + 1) % a.size()];
        if (other.erase({q, p}) != 0) ++shared;
        else steps.emplace_back(p, q);
    }
    if (shared == 0) return false;
    steps.insert(steps.end(), other.begin(), other.end());
    const std::vector<std::vector<int>> loops = trace(steps);
    if (loops.size() != 1 || loops[0].size() != steps.size() || loops[0].size() < 3) return false;
    out = loops[0];
    return true;
}

}  // namespace

void PolySelection::clear() {
    points.clear();
    edges.clear();
    faces.clear();
}

// ---- Questions ------------------------------------------------------------------------------------------

Vec3 PolyMesh::normal(int face) const {
    const PolyFace& f = faces[static_cast<std::size_t>(face)];
    Vec3 n{};
    const Vec3& o = points[static_cast<std::size_t>(f.points[0])];
    for (std::size_t i = 1; i + 1 < f.points.size(); ++i) n += cross(points[static_cast<std::size_t>(f.points[i])] - o, points[static_cast<std::size_t>(f.points[i + 1])] - o);
    const float l = length(n);
    return l > 1e-12f ? n * (1 / l) : Vec3{};
}

Vec3 PolyMesh::center(int face) const {
    Vec3 sum{};
    const PolyFace& f = faces[static_cast<std::size_t>(face)];
    for (const int p : f.points) sum += points[static_cast<std::size_t>(p)];
    return sum * (1.0f / static_cast<float>(f.points.size()));
}

float PolyMesh::area(int face) const {
    std::vector<Vec3> p;
    for (const int i : faces[static_cast<std::size_t>(face)].points) p.push_back(points[static_cast<std::size_t>(i)]);
    return length(loopNormal(p)) * 0.5f;
}

float PolyMesh::volume() const {
    double sum = 0;
    for (const PolyFace& f : faces) {
        const Vec3& o = points[static_cast<std::size_t>(f.points[0])];
        for (std::size_t i = 1; i + 1 < f.points.size(); ++i) sum += static_cast<double>(dot(o, cross(points[static_cast<std::size_t>(f.points[i])], points[static_cast<std::size_t>(f.points[i + 1])])));
    }
    return static_cast<float>(sum / 6);
}

int PolyMesh::slots() const {
    int n = 1;
    for (const PolyFace& f : faces) n = std::max(n, f.slot + 1);
    return n;
}

std::map<PolyEdge, std::vector<int>> PolyMesh::edges() const {
    std::map<PolyEdge, std::vector<int>> out;
    for (std::size_t f = 0; f < faces.size(); ++f) {
        const std::vector<int>& p = faces[f].points;
        for (std::size_t i = 0; i < p.size(); ++i) out[edge(p[i], p[(i + 1) % p.size()])].push_back(static_cast<int>(f));
    }
    return out;
}

bool PolyMesh::closed() const {
    std::map<std::pair<int, int>, int> steps;
    for (const PolyFace& f : faces) {
        for (std::size_t i = 0; i < f.points.size(); ++i) ++steps[{f.points[i], f.points[(i + 1) % f.points.size()]}];
    }
    for (const auto& [step, count] : steps) {
        const auto back = steps.find({step.second, step.first});
        if (count != 1 || back == steps.end() || back->second != 1) return false;
    }
    return !faces.empty();
}

std::string PolyMesh::check() const {
    for (const Vec3& p : points) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return "a point is nowhere";
    }
    for (const PolyFace& f : faces) {
        if (f.points.size() < 3) return "a face has less than three corners";
        if (!f.uv.empty() && f.uv.size() != f.points.size()) return "a face has the wrong number of picture corners";
        if (f.slot < 0) return "a face has no material";
        std::set<int> seen;
        for (const int p : f.points) {
            if (p < 0 || p >= static_cast<int>(points.size())) return "a corner names no point";
            if (!seen.insert(p).second) return "a face touches itself";
        }
    }
    return {};
}

std::vector<int> PolyMesh::pointsOf(const PolySelection& s) const {
    std::vector<int> out;
    if (s.mode == PolySelection::Points) out = s.points;
    else if (s.mode == PolySelection::Edges) {
        for (const auto& [a, b] : s.edges) {
            out.push_back(a);
            out.push_back(b);
        }
    } else {
        for (const int f : s.faces) out.insert(out.end(), faces[static_cast<std::size_t>(f)].points.begin(), faces[static_cast<std::size_t>(f)].points.end());
    }
    unique(out);
    return out;
}

PolySelection PolyMesh::as(const PolySelection& s, int mode) const {
    PolySelection out;
    out.mode = mode;
    if (s.mode == mode) {
        out = s;
        return out;
    }
    const std::vector<int> used = pointsOf(s);
    const std::set<int> there(used.begin(), used.end());
    if (mode == PolySelection::Points) out.points = used;
    else if (mode == PolySelection::Edges) {
        if (s.mode == PolySelection::Faces) {
            for (const int f : s.faces) {
                const std::vector<int>& p = faces[static_cast<std::size_t>(f)].points;
                for (std::size_t i = 0; i < p.size(); ++i) out.edges.push_back(edge(p[i], p[(i + 1) % p.size()]));
            }
            unique(out.edges);
        } else {
            for (const auto& [e, f] : edges()) {
                if (there.count(e.first) != 0 && there.count(e.second) != 0) out.edges.push_back(e);
            }
        }
    } else {
        for (std::size_t f = 0; f < faces.size(); ++f) {
            if (std::all_of(faces[f].points.begin(), faces[f].points.end(), [&](int p) { return there.count(p) != 0; })) out.faces.push_back(static_cast<int>(f));
        }
    }
    return out;
}

std::vector<int> PolyMesh::triangles(int face) const {
    const PolyFace& f = faces[static_cast<std::size_t>(face)];
    const int n = static_cast<int>(f.points.size());
    std::vector<int> out;
    if (n == 3) return {0, 1, 2};
    const auto at = [&](int i) -> const Vec3& { return points[static_cast<std::size_t>(f.points[static_cast<std::size_t>(i)])]; };
    const Vec3 up = normal(face);
    if (n == 4) {
        // Across the corner that points inwards, if there is one, else the short way.
        const auto good = [&](int a, int b, int c, int d) { return dot(cross(at(b) - at(a), at(c) - at(a)), up) > 0 && dot(cross(at(c) - at(a), at(d) - at(a)), up) > 0; };
        const bool first = good(0, 1, 2, 3), second = good(1, 2, 3, 0);
        if (second && (!first || lengthSquared(at(3) - at(1)) < lengthSquared(at(2) - at(0)) * 0.9999f)) return {1, 2, 3, 1, 3, 0};
        return {0, 1, 2, 0, 2, 3};
    }
    Vec3 right, down;
    across(up, right, down);
    std::vector<Vec2> flat;
    for (int i = 0; i < n; ++i) flat.push_back({dot(at(i), right), -dot(at(i), down)});
    std::vector<int> left(static_cast<std::size_t>(n));
    std::iota(left.begin(), left.end(), 0);
    const auto turn = [&](int a, int b, int c) {
        const Vec2 p = flat[static_cast<std::size_t>(a)], q = flat[static_cast<std::size_t>(b)], r = flat[static_cast<std::size_t>(c)];
        return (q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x);
    };
    while (left.size() > 3) {
        int best = -1;
        float quality = -1;
        const std::size_t m = left.size();
        for (std::size_t i = 0; i < m; ++i) {
            const int a = left[(i + m - 1) % m], b = left[i], c = left[(i + 1) % m];
            const float size = turn(a, b, c);
            if (size <= 0) continue;
            bool clear = true;
            for (const int k : left) {
                if (k == a || k == b || k == c) continue;
                if (turn(a, b, k) >= 0 && turn(b, c, k) >= 0 && turn(c, a, k) >= 0) clear = false;
            }
            if (!clear) continue;
            // Fat triangles first.
            const float q = size / std::max({lengthSquared(at(b) - at(a)), lengthSquared(at(c) - at(b)), lengthSquared(at(a) - at(c)), 1e-12f});
            if (q > quality) {
                quality = q;
                best = static_cast<int>(i);
            }
        }
        if (best < 0) {
            // Corners on one line, or a face that crosses itself. Something has to go.
            float least = 1e30f;
            for (std::size_t i = 0; i < m; ++i) {
                const float size = std::fabs(turn(left[(i + m - 1) % m], left[i], left[(i + 1) % m]));
                if (size < least) {
                    least = size;
                    best = static_cast<int>(i);
                }
            }
        }
        const std::size_t i = static_cast<std::size_t>(best);
        out.insert(out.end(), {left[(i + m - 1) % m], left[i], left[(i + 1) % m]});
        left.erase(left.begin() + best);
    }
    out.insert(out.end(), left.begin(), left.end());
    return out;
}

Vec2 PolyMesh::uvAt(int face, int corner) const {
    const PolyFace& f = faces[static_cast<std::size_t>(face)];
    Vec2 t;
    if (f.uv.size() == f.points.size()) {
        t = f.uv[static_cast<std::size_t>(corner)];
    } else {
        Vec3 right, down;
        across(normal(face), right, down);
        const Vec3& p = points[static_cast<std::size_t>(f.points[static_cast<std::size_t>(corner)])];
        t = {dot(p, right), dot(p, down)};
    }
    const float a = radians(f.angle);
    const float c = calc::cos(a), s = calc::sin(a);
    return {(t.x * c - t.y * s) * f.repeat.x + f.shift.x, (t.x * s + t.y * c) * f.repeat.y + f.shift.y};
}

std::vector<PolyEdge> PolyMesh::ring(PolyEdge start) const {
    const auto all = edges();
    std::vector<PolyEdge> out{start};
    std::set<PolyEdge> seen{start};
    std::set<int> passed;
    const auto it = all.find(start);
    if (it == all.end()) return {};
    for (std::size_t side = 0; side < std::min<std::size_t>(it->second.size(), 2); ++side) {
        PolyEdge e = start;
        int f = it->second[side];
        std::vector<PolyEdge> found;
        while (f >= 0 && faces[static_cast<std::size_t>(f)].points.size() == 4 && passed.insert(f).second) {
            const std::vector<int>& p = faces[static_cast<std::size_t>(f)].points;
            std::size_t i = 0;
            while (i < 4 && edge(p[i], p[(i + 1) % 4]) != e) ++i;
            e = edge(p[(i + 2) % 4], p[(i + 3) % 4]);
            if (!seen.insert(e).second) break;
            found.push_back(e);
            const std::vector<int>& there = all.at(e);
            f = there.size() == 2 ? (there[0] == f ? there[1] : there[0]) : -1;
        }
        if (side == 0) out.insert(out.end(), found.begin(), found.end());
        else out.insert(out.begin(), found.rbegin(), found.rend());
    }
    return out;
}

std::vector<PolyEdge> PolyMesh::loop(PolyEdge start) const {
    const auto all = edges();
    const auto it = all.find(start);
    if (it == all.end()) return {};
    std::map<int, std::vector<PolyEdge>> at;
    for (const auto& [e, f] : all) {
        at[e.first].push_back(e);
        at[e.second].push_back(e);
    }
    std::vector<PolyEdge> out{start};
    std::set<PolyEdge> seen{start};
    const bool open = it->second.size() == 1;
    for (int point : {start.second, start.first}) {
        PolyEdge e = start;
        for (;;) {
            // Straight on: where four edges meet, the one that shares no face with this one. Along a rim, the next of it.
            const std::vector<PolyEdge>& here = at[point];
            if (!open && here.size() != 4) break;
            std::vector<PolyEdge> next;
            for (const PolyEdge& c : here) {
                if (c == e) continue;
                const std::vector<int>& f = all.at(c);
                if (open ? f.size() == 1 : std::none_of(f.begin(), f.end(), [&](int x) { const auto& m = all.at(e); return std::find(m.begin(), m.end(), x) != m.end(); })) next.push_back(c);
            }
            if (next.size() != 1 || !seen.insert(next[0]).second) break;
            e = next[0];
            out.push_back(e);
            point = e.first == point ? e.second : e.first;
        }
    }
    return out;
}

PolySelection PolyMesh::grow(const PolySelection& s) const {
    PolySelection out;
    out.mode = s.mode;
    const std::vector<int> used = pointsOf(s);
    const std::set<int> there(used.begin(), used.end());
    for (std::size_t f = 0; f < faces.size(); ++f) {
        const std::vector<int>& p = faces[f].points;
        if (s.mode == PolySelection::Faces) {
            if (std::any_of(p.begin(), p.end(), [&](int i) { return there.count(i) != 0; })) out.faces.push_back(static_cast<int>(f));
            continue;
        }
        for (std::size_t i = 0; i < p.size(); ++i) {
            const int a = p[i], b = p[(i + 1) % p.size()];
            if (there.count(a) == 0 && there.count(b) == 0) continue;
            out.edges.push_back(edge(a, b));
            out.points.push_back(a);
            out.points.push_back(b);
        }
    }
    unique(out.edges);
    unique(out.points);
    if (s.mode == PolySelection::Points) out.edges.clear();
    else out.points.clear();
    return out;
}

PolySelection PolyMesh::shrink(const PolySelection& s) const {
    // What touches something that is not selected goes.
    PolySelection out;
    out.mode = s.mode;
    std::set<int> outside;
    if (s.mode == PolySelection::Faces) {
        const std::set<int> mine(s.faces.begin(), s.faces.end());
        for (std::size_t f = 0; f < faces.size(); ++f) {
            if (mine.count(static_cast<int>(f)) == 0) outside.insert(faces[f].points.begin(), faces[f].points.end());
        }
        for (const int f : s.faces) {
            const std::vector<int>& p = faces[static_cast<std::size_t>(f)].points;
            if (std::none_of(p.begin(), p.end(), [&](int i) { return outside.count(i) != 0; })) out.faces.push_back(f);
        }
        return out;
    }
    const std::vector<int> used = pointsOf(s);
    const std::set<int> there(used.begin(), used.end());
    const std::set<PolyEdge> mine(s.edges.begin(), s.edges.end());
    for (const auto& [e, f] : edges()) {
        if (s.mode == PolySelection::Edges ? mine.count(e) == 0 : there.count(e.first) == 0 || there.count(e.second) == 0) {
            outside.insert(e.first);
            outside.insert(e.second);
        }
    }
    for (const int p : s.points) {
        if (outside.count(p) == 0) out.points.push_back(p);
    }
    for (const PolyEdge& e : s.edges) {
        if (outside.count(e.first) == 0 || outside.count(e.second) == 0) out.edges.push_back(e);
    }
    return out;
}

std::vector<int> PolyMesh::connected(int face) const {
    std::map<int, std::vector<int>> at;
    for (std::size_t f = 0; f < faces.size(); ++f) {
        for (const int p : faces[f].points) at[p].push_back(static_cast<int>(f));
    }
    std::set<int> seen{face};
    std::vector<int> stack{face};
    while (!stack.empty()) {
        const int f = stack.back();
        stack.pop_back();
        for (const int p : faces[static_cast<std::size_t>(f)].points) {
            for (const int other : at[p]) {
                if (seen.insert(other).second) stack.push_back(other);
            }
        }
    }
    return {seen.begin(), seen.end()};
}

std::vector<std::vector<int>> PolyMesh::islands(const std::vector<int>& which) const {
    std::map<PolyEdge, std::vector<int>> at;
    for (const int f : which) {
        const std::vector<int>& p = faces[static_cast<std::size_t>(f)].points;
        for (std::size_t i = 0; i < p.size(); ++i) at[edge(p[i], p[(i + 1) % p.size()])].push_back(f);
    }
    std::vector<std::vector<int>> out;
    std::set<int> seen;
    for (const int start : which) {
        if (!seen.insert(start).second) continue;
        std::vector<int> island{start};
        for (std::size_t k = 0; k < island.size(); ++k) {
            const std::vector<int>& p = faces[static_cast<std::size_t>(island[k])].points;
            for (std::size_t i = 0; i < p.size(); ++i) {
                for (const int f : at[edge(p[i], p[(i + 1) % p.size()])]) {
                    if (seen.insert(f).second) island.push_back(f);
                }
            }
        }
        out.push_back(std::move(island));
    }
    return out;
}

std::vector<int> PolyMesh::coplanar(int face, float degrees) const {
    const auto all = edges();
    const Vec3 n = normal(face);
    const float least = calc::cos(radians(degrees));
    std::set<int> seen{face};
    std::vector<int> stack{face};
    while (!stack.empty()) {
        const std::vector<int>& p = faces[static_cast<std::size_t>(stack.back())].points;
        stack.pop_back();
        for (std::size_t i = 0; i < p.size(); ++i) {
            for (const int other : all.at(edge(p[i], p[(i + 1) % p.size()]))) {
                if (seen.count(other) == 0 && dot(normal(other), n) >= least) {
                    seen.insert(other);
                    stack.push_back(other);
                }
            }
        }
    }
    return {seen.begin(), seen.end()};
}

// ---- Small steps ----------------------------------------------------------------------------------------

void PolyMesh::tidy() {
    std::vector<PolyFace> kept;
    for (PolyFace& f : faces) {
        const bool own = f.uv.size() == f.points.size();
        PolyFace g = f;
        g.points.clear();
        g.uv.clear();
        for (std::size_t i = 0; i < f.points.size(); ++i) {
            if (f.points[i] == f.points[(i + 1) % f.points.size()] && f.points.size() > 1) continue;
            g.points.push_back(f.points[i]);
            if (own) g.uv.push_back(f.uv[i]);
        }
        // There and back again over the same edge.
        for (bool again = true; again && g.points.size() > 2;) {
            again = false;
            const std::size_t n = g.points.size();
            for (std::size_t i = 0; i < n; ++i) {
                if (g.points[i] != g.points[(i + 2) % n]) continue;
                for (const std::size_t gone : {std::max((i + 1) % n, (i + 2) % n), std::min((i + 1) % n, (i + 2) % n)}) {
                    g.points.erase(g.points.begin() + static_cast<std::ptrdiff_t>(gone));
                    if (own) g.uv.erase(g.uv.begin() + static_cast<std::ptrdiff_t>(gone));
                }
                again = true;
                break;
            }
        }
        if (g.points.size() >= 3) kept.push_back(std::move(g));
    }
    faces = std::move(kept);
    map_.assign(points.size(), -1);
    std::vector<Vec3> left;
    for (PolyFace& f : faces) {
        for (const int p : f.points) map_[static_cast<std::size_t>(p)] = 0;
    }
    for (std::size_t i = 0; i < points.size(); ++i) {
        if (map_[i] < 0) continue;
        map_[i] = static_cast<int>(left.size());
        left.push_back(points[i]);
    }
    for (PolyFace& f : faces) {
        for (int& p : f.points) p = map_[static_cast<std::size_t>(p)];
    }
    points = std::move(left);
}

// Into the face, away from the edge before or after a corner.
Vec3 PolyMesh::inward(int face, int corner, bool before) const {
    const std::vector<int>& p = faces[static_cast<std::size_t>(face)].points;
    const int n = static_cast<int>(p.size());
    const int a = before ? (corner + n - 1) % n : corner;
    const Vec3 along = points[static_cast<std::size_t>(p[static_cast<std::size_t>((a + 1) % n)])] - points[static_cast<std::size_t>(p[static_cast<std::size_t>(a)])];
    return normalizedOrZero(cross(normal(face), along));
}

void PolyMesh::insertPoint(int a, int b, int middle, float t) {
    for (PolyFace& f : faces) {
        for (std::size_t i = 0; i < f.points.size(); ++i) {
            const std::size_t j = (i + 1) % f.points.size();
            const bool forward = f.points[i] == a && f.points[j] == b;
            if (!forward && !(f.points[i] == b && f.points[j] == a)) continue;
            const float s = forward ? t : 1 - t;
            if (f.uv.size() == f.points.size()) f.uv.insert(f.uv.begin() + static_cast<std::ptrdiff_t>(i) + 1, f.uv[i] * (1 - s) + f.uv[j] * s);
            f.points.insert(f.points.begin() + static_cast<std::ptrdiff_t>(i) + 1, middle);
            break;
        }
    }
}

int PolyMesh::splitFace(int face, int a, int b) {
    PolyFace& f = faces[static_cast<std::size_t>(face)];
    const int n = static_cast<int>(f.points.size());
    const int i = static_cast<int>(std::find(f.points.begin(), f.points.end(), a) - f.points.begin());
    const int j = static_cast<int>(std::find(f.points.begin(), f.points.end(), b) - f.points.begin());
    if (i == n || j == n || i == j || (i + 1) % n == j || (j + 1) % n == i) return -1;
    const bool own = f.uv.size() == f.points.size();
    PolyFace one = f, two = f;
    const auto take = [&](PolyFace& to, int from, int until) {
        to.points.clear();
        to.uv.clear();
        for (int k = from;; k = (k + 1) % n) {
            to.points.push_back(f.points[static_cast<std::size_t>(k)]);
            if (own) to.uv.push_back(f.uv[static_cast<std::size_t>(k)]);
            if (k == until) break;
        }
    };
    take(one, i, j);
    take(two, j, i);
    f = std::move(one);
    faces.push_back(std::move(two));
    return static_cast<int>(faces.size()) - 1;
}

// ---- Tools ----------------------------------------------------------------------------------------------

bool PolyMesh::move(const PolySelection& s, const Mat4& by) {
    const std::vector<int> used = pointsOf(s);
    for (const int p : used) points[static_cast<std::size_t>(p)] = transformPoint(by, points[static_cast<std::size_t>(p)]);
    return !used.empty();
}

bool PolyMesh::extrude(PolySelection& s, float distance, bool separate) {
    if (s.empty() || s.mode == PolySelection::Points) return false;
    if (s.mode == PolySelection::Edges) {
        const auto all = edges();
        std::map<int, int> made;
        std::map<int, std::pair<Vec3, int>> push;
        std::vector<std::array<int, 3>> sides;  // Along the face, and which one.
        for (const PolyEdge& e : s.edges) {
            const auto it = all.find(e);
            if (it == all.end() || it->second.size() != 1) continue;
            const int f = it->second[0];
            const std::vector<int>& p = faces[static_cast<std::size_t>(f)].points;
            for (std::size_t i = 0; i < p.size(); ++i) {
                const int a = p[i], b = p[(i + 1) % p.size()];
                if (edge(a, b) != e) continue;
                sides.push_back({a, b, f});
                const Vec3 out = -inward(f, static_cast<int>(i), false);
                for (const int q : {a, b}) {
                    push[q].first += out;
                    ++push[q].second;
                }
            }
        }
        if (sides.empty()) return false;
        for (const auto& [p, sum] : push) {
            const Vec3 way = normalizedOrZero(sum.first);
            const float even = std::max(length(sum.first) / static_cast<float>(sum.second), 0.3f);
            made[p] = static_cast<int>(points.size());
            points.push_back(points[static_cast<std::size_t>(p)] + way * (distance / even));
        }
        s.edges.clear();
        for (const auto& [a, b, f] : sides) {
            PolyFace g = faces[static_cast<std::size_t>(f)];
            const FaceMap map(*this, f);
            g.points = {b, a, made[a], made[b]};
            map.give(g, *this);
            faces.push_back(std::move(g));
            s.edges.push_back(edge(made[a], made[b]));
        }
        return true;
    }

    const auto all = edges();
    std::vector<std::vector<int>> regions;
    if (separate) {
        for (const int f : s.faces) regions.push_back({f});
    } else {
        regions = islands(s.faces);
    }
    for (const std::vector<int>& region : regions) {
        const std::set<int> mine(region.begin(), region.end());
        using Corner = std::pair<int, int>;
        Corners corners(*this, region);
        std::map<Corner, Vec3> sum;
        std::map<Corner, int> made;
        std::vector<std::array<int, 3>> rim;
        bool alone = true;
        for (const int f : region) {
            const std::vector<int>& p = faces[static_cast<std::size_t>(f)].points;
            const Vec3 n = normal(f);
            for (std::size_t i = 0; i < p.size(); ++i) {
                sum[corners.root({f, p[i]})] += n;
                const std::vector<int>& there = all.at(edge(p[i], p[(i + 1) % p.size()]));
                if (std::count_if(there.begin(), there.end(), [&](int x) { return mine.count(x) != 0; }) > 1) continue;
                rim.push_back({p[i], p[(i + 1) % p.size()], f});
                if (there.size() > 1) alone = false;
            }
        }
        std::map<Corner, std::pair<float, int>> lean;
        for (const int f : region) {
            const Vec3 n = normal(f);
            for (const int p : faces[static_cast<std::size_t>(f)].points) {
                const Corner c = corners.root({f, p});
                lean[c].first += dot(normalizedOrZero(sum[c]), n);
                ++lean[c].second;
            }
        }
        // A lone sheet becomes a closed box.
        std::vector<PolyFace> under;
        if (alone && !rim.empty()) {
            for (const int f : region) {
                PolyFace g = faces[static_cast<std::size_t>(f)];
                std::reverse(g.points.begin(), g.points.end());
                std::reverse(g.uv.begin(), g.uv.end());
                under.push_back(std::move(g));
            }
        }
        for (const auto& [c, n] : sum) {
            made[c] = static_cast<int>(points.size());
            const float even = std::max(lean[c].first / static_cast<float>(lean[c].second), 0.3f);
            points.push_back(points[static_cast<std::size_t>(c.second)] + normalizedOrZero(n) * (distance / even));
        }
        for (const auto& [a, b, f] : rim) {
            PolyFace g = faces[static_cast<std::size_t>(f)];
            g.uv.clear();
            g.points = {a, b, made[corners.root({f, b})], made[corners.root({f, a})]};
            faces.push_back(std::move(g));
        }
        for (const int f : region) {
            for (int& p : faces[static_cast<std::size_t>(f)].points) p = made[corners.root({f, p})];
        }
        faces.insert(faces.end(), under.begin(), under.end());
    }
    const std::vector<int> kept = s.faces;
    tidy();
    s.faces = kept;
    return true;
}

bool PolyMesh::inset(PolySelection& s, float width, float depth, bool separate) {
    if (s.mode != PolySelection::Faces || s.faces.empty()) return false;
    // Which rim edges meet at a corner has to be known before the faces get their own corners.
    const auto all = edges();
    const std::set<int> mine(s.faces.begin(), s.faces.end());
    struct Push {
        Vec3 in{};
        Vec3 first{};
        Vec3 up{};
        int edges = 0;
    };
    std::vector<std::vector<int>> regions;
    if (separate) {
        for (const int f : s.faces) regions.push_back({f});
    } else {
        regions = islands(s.faces);
    }
    std::vector<Corners> corners;
    std::map<int, std::size_t> groups;
    for (const std::vector<int>& region : regions) {
        for (const int f : region) groups[f] = corners.size();
        corners.emplace_back(*this, region);
    }
    std::map<std::pair<int, int>, Push> push;
    for (const int f : s.faces) {
        const std::vector<int>& p = faces[static_cast<std::size_t>(f)].points;
        Corners& mineOf = corners[groups[f]];
        for (std::size_t i = 0; i < p.size(); ++i) {
            push[mineOf.root({f, p[i]})].up += normal(f);
            const std::vector<int>& there = all.at(edge(p[i], p[(i + 1) % p.size()]));
            if (!separate && std::count_if(there.begin(), there.end(), [&](int x) { return mine.count(x) != 0; }) > 1) continue;
            const Vec3 in = inward(f, static_cast<int>(i), false);
            for (const int q : {p[i], p[(i + 1) % p.size()]}) {
                Push& to = push[mineOf.root({f, q})];
                if (to.edges == 1) to.in = (to.first + in) * (1 / std::max(1 + dot(to.first, in), 0.15f));
                else if (to.edges == 0) to.in = to.first = in;
                ++to.edges;
            }
        }
    }
    std::vector<FaceMap> maps;
    for (const int f : s.faces) maps.emplace_back(*this, f);
    const std::vector<Vec3> old = points;
    {
        for (const std::vector<int>& region : regions) {
            const std::set<int> inside(region.begin(), region.end());
            std::map<std::pair<int, int>, int> made;
            Corners& mineOf = corners[groups[region[0]]];
            for (const int f : region) {
                const FaceMap map(*this, f);
                const std::vector<int> p = faces[static_cast<std::size_t>(f)].points;
                for (const int q : p) {
                    const std::pair<int, int> c = mineOf.root({f, q});
                    if (made.count(c) != 0) continue;
                    const Push& by = push[c];
                    made[c] = static_cast<int>(points.size());
                    points.push_back(old[static_cast<std::size_t>(q)] + (by.edges > 0 ? by.in * width : Vec3{}) + normalizedOrZero(by.up) * depth);
                }
                for (std::size_t i = 0; i < p.size(); ++i) {
                    const int a = p[i], b = p[(i + 1) % p.size()];
                    const std::vector<int>& there = all.at(edge(a, b));
                    if (std::count_if(there.begin(), there.end(), [&](int x) { return inside.count(x) != 0; }) > 1) continue;
                    PolyFace g = faces[static_cast<std::size_t>(f)];
                    g.points = {a, b, made[mineOf.root({f, b})], made[mineOf.root({f, a})]};
                    map.give(g, *this);
                    faces.push_back(std::move(g));
                }
            }
            for (const int f : region) {
                const FaceMap& map = maps[static_cast<std::size_t>(std::find(s.faces.begin(), s.faces.end(), f) - s.faces.begin())];
                PolyFace& g = faces[static_cast<std::size_t>(f)];
                for (int& p : g.points) p = made[mineOf.root({f, p})];
                map.give(g, *this);
            }
        }
    }
    tidy();
    return true;
}

bool PolyMesh::bevel(PolySelection& s, float width, int steps) {
    if (s.empty() || s.mode == PolySelection::Points || width <= 0) return false;
    steps = std::clamp(steps, 1, 32);
    const auto all = edges();
    std::set<PolyEdge> chosen;
    for (const PolyEdge& e : as(s, PolySelection::Edges).edges) {
        if (const auto it = all.find(e); it != all.end() && it->second.size() == 2) chosen.insert(e);
    }
    if (chosen.empty()) return false;
    std::set<int> touched;
    for (const PolyEdge& e : chosen) {
        touched.insert(e.first);
        touched.insert(e.second);
    }
    const std::vector<PolyFace> old = faces;
    std::vector<FaceMap> maps;
    for (std::size_t f = 0; f < faces.size(); ++f) maps.emplace_back(*this, static_cast<int>(f));

    // Where unselected edges are cut off, so that the new faces are as wide as asked.
    struct Slide {
        float distance = 0;
        int votes = 0;
        int point = -1;
    };
    std::map<std::pair<PolyEdge, int>, Slide> slides;
    std::map<std::pair<int, int>, int> insides;  // By face and point, where both edges are selected.
    const auto at = [&](int p) { return points[static_cast<std::size_t>(p)]; };
    for (std::size_t f = 0; f < old.size(); ++f) {
        const std::vector<int>& p = old[f].points;
        const std::size_t n = p.size();
        for (std::size_t i = 0; i < n; ++i) {
            if (touched.count(p[i]) == 0) continue;
            const PolyEdge prev = edge(p[(i + n - 1) % n], p[i]), next = edge(p[i], p[(i + 1) % n]);
            const bool sp = chosen.count(prev) != 0, sn = chosen.count(next) != 0;
            if (sp && sn) {
                const Vec3 a = inward(static_cast<int>(f), static_cast<int>(i), true), b = inward(static_cast<int>(f), static_cast<int>(i), false);
                insides[{static_cast<int>(f), p[i]}] = static_cast<int>(points.size());
                points.push_back(at(p[i]) + (a + b) * (width / std::max(1 + dot(a, b), 0.15f)));
            } else if (sp != sn) {
                const int away = sp ? p[(i + 1) % n] : p[(i + n - 1) % n], along = sp ? p[(i + n - 1) % n] : p[(i + 1) % n];
                const Vec3 u = normalizedOrZero(at(away) - at(p[i])), v = normalizedOrZero(at(along) - at(p[i]));
                Slide& to = slides[{sp ? next : prev, p[i]}];
                to.distance += width / std::max(length(cross(u, v)), 0.15f);
                ++to.votes;
            }
        }
    }
    for (auto& [where, slide] : slides) {
        const auto& [e, p] = where;
        const int far = e.first == p ? e.second : e.first;
        const float whole = length(at(far) - at(p));
        const float most = slides.count({e, far}) != 0 ? 0.499f : 0.999f;
        slide.point = static_cast<int>(points.size());
        points.push_back(at(p) + (at(far) - at(p)) * std::min(slide.distance / static_cast<float>(slide.votes) / std::max(whole, 1e-9f), most));
    }

    const auto cornerAt = [&](int f, int p, const PolyEdge& e) {
        // Next to the selected edge e, on this face.
        if (const auto it = insides.find({f, p}); it != insides.end()) return it->second;
        const std::vector<int>& q = old[static_cast<std::size_t>(f)].points;
        const std::size_t n = q.size();
        const std::size_t i = static_cast<std::size_t>(std::find(q.begin(), q.end(), p) - q.begin());
        const PolyEdge prev = edge(q[(i + n - 1) % n], p), next = edge(p, q[(i + 1) % n]);
        return slides[{prev == e ? next : prev, p}].point;
    };
    const auto bow = [&](int p, const PolyEdge& e, int from, int to) {
        std::vector<int> out{from};
        const Vec3 a = at(from), b = at(to), o = at(p);
        const Vec3 along = normalizedOrZero(at(e.second) - at(e.first));
        const Vec3 tip = o + along * dot((a + b) * 0.5f - o, along);
        for (int k = 1; k < steps; ++k) {
            const float t = static_cast<float>(k) / static_cast<float>(steps);
            out.push_back(static_cast<int>(points.size()));
            points.push_back(a * ((1 - t) * (1 - t)) + tip * (2 * t * (1 - t)) + b * (t * t));
        }
        out.push_back(to);
        return out;
    };
    std::map<std::pair<int, int>, std::vector<int>> bows;  // By their ends.
    std::map<int, std::set<int>> around;                   // The new points that stand for an old one.
    std::vector<PolyFace> strips;
    for (const PolyEdge& e : chosen) {
        const std::vector<int>& both = all.at(e);
        // The face that runs from the first to the second point is on the left.
        const auto runs = [&](int f) {
            const std::vector<int>& q = old[static_cast<std::size_t>(f)].points;
            const std::size_t i = static_cast<std::size_t>(std::find(q.begin(), q.end(), e.first) - q.begin());
            return q[(i + 1) % q.size()] == e.second;
        };
        const int left = runs(both[0]) ? both[0] : both[1];
        const int right = left == both[0] ? both[1] : both[0];
        const std::vector<int> a = bow(e.first, e, cornerAt(left, e.first, e), cornerAt(right, e.first, e));
        const std::vector<int> b = bow(e.second, e, cornerAt(left, e.second, e), cornerAt(right, e.second, e));
        bows[{a.front(), a.back()}] = a;
        bows[{b.front(), b.back()}] = b;
        around[e.first].insert(a.begin(), a.end());
        around[e.second].insert(b.begin(), b.end());
        for (std::size_t k = 0; k + 1 < a.size(); ++k) {
            PolyFace g = old[static_cast<std::size_t>(left)];
            g.uv.clear();
            g.points = {b[k], a[k], a[k + 1], b[k + 1]};
            strips.push_back(std::move(g));
        }
    }
    for (std::size_t f = 0; f < old.size(); ++f) {
        const std::vector<int>& p = old[f].points;
        const std::size_t n = p.size();
        std::vector<int> now;
        for (std::size_t i = 0; i < n; ++i) {
            if (touched.count(p[i]) == 0) {
                now.push_back(p[i]);
                continue;
            }
            if (const auto it = insides.find({static_cast<int>(f), p[i]}); it != insides.end()) {
                now.push_back(it->second);
                continue;
            }
            const auto before = slides.find({edge(p[(i + n - 1) % n], p[i]), p[i]}), after = slides.find({edge(p[i], p[(i + 1) % n]), p[i]});
            const bool sp = chosen.count(edge(p[(i + n - 1) % n], p[i])) != 0, sn = chosen.count(edge(p[i], p[(i + 1) % n])) != 0;
            if (sp) now.push_back(after->second.point);
            else if (sn) now.push_back(before->second.point);
            else if (before != slides.end() && after != slides.end()) {
                // The end of a rounded edge shows on the face that it runs into.
                const int x = before->second.point, y = after->second.point;
                if (const auto b = bows.find({x, y}); b != bows.end()) now.insert(now.end(), b->second.begin(), b->second.end());
                else if (const auto c = bows.find({y, x}); c != bows.end()) now.insert(now.end(), c->second.rbegin(), c->second.rend());
                else now.insert(now.end(), {x, y});
            } else {
                if (before != slides.end()) now.push_back(before->second.point);
                now.push_back(p[i]);
                around[p[i]].insert(p[i]);
                if (after != slides.end()) now.push_back(after->second.point);
            }
        }
        if (now != p) {
            faces[f].points = now;
            maps[f].give(faces[f], *this);
        }
    }
    const std::size_t first = faces.size();
    faces.insert(faces.end(), strips.begin(), strips.end());

    // What is left open where several edges met.
    std::set<std::pair<int, int>> walked;
    for (const PolyFace& f : faces) {
        for (std::size_t i = 0; i < f.points.size(); ++i) walked.emplace(f.points[i], f.points[(i + 1) % f.points.size()]);
    }
    for (const auto& [p, mine] : around) {
        std::vector<std::pair<int, int>> open;
        for (const int a : mine) {
            for (auto it = walked.lower_bound({a, -1}); it != walked.end() && it->first == a; ++it) {
                if (mine.count(it->second) != 0 && walked.count({it->second, a}) == 0) open.emplace_back(it->second, a);
            }
        }
        for (const std::vector<int>& hole : trace(open)) {
            PolyFace g;
            g.slot = strips.empty() ? 0 : strips[0].slot;
            std::vector<Vec3> there;
            for (const int q : hole) there.push_back(at(q));
            const Vec3 up = normalizedOrZero(loopNormal(there));
            float bent = 0;
            Vec3 middle{};
            for (const Vec3& q : there) {
                bent = std::max(bent, std::fabs(dot(q - there[0], up)));
                middle += q * (1.0f / static_cast<float>(there.size()));
            }
            if (hole.size() > 4 && steps > 1 && bent > width * 0.01f) {
                // A rounded corner.
                const int c = static_cast<int>(points.size());
                points.push_back(middle + (at(p) - middle) * 0.28f);
                for (std::size_t i = 0; i < hole.size(); ++i) {
                    g.points = {hole[i], hole[(i + 1) % hole.size()], c};
                    faces.push_back(g);
                }
            } else {
                g.points = hole;
                faces.push_back(std::move(g));
            }
        }
    }
    s.clear();
    s.mode = PolySelection::Faces;
    // Count what tidy() drops before the new faces.
    std::vector<int> mark(faces.size());
    const std::size_t total = faces.size();
    for (std::size_t f = 0; f < total; ++f) {
        std::set<int> distinct(faces[f].points.begin(), faces[f].points.end());
        mark[f] = distinct.size() >= 3 ? 1 : 0;
    }
    tidy();
    int k = 0;
    for (std::size_t f = 0; f < total; ++f) {
        if (mark[f] == 0) continue;
        if (f >= first && k < static_cast<int>(faces.size())) s.faces.push_back(k);
        ++k;
    }
    return true;
}

bool PolyMesh::loopCut(PolySelection& s, int cuts, float slide) {
    if (s.mode != PolySelection::Edges || s.edges.empty()) return false;
    cuts = std::clamp(cuts, 1, 64);
    std::vector<PolyEdge> made;
    std::set<PolyEdge> done;
    for (const PolyEdge& start : s.edges) {
        if (done.count(start) != 0) continue;
        const std::vector<PolyEdge> way = ring(start);
        if (way.size() < 2) continue;
        const std::set<PolyEdge> onWay(way.begin(), way.end());
        done.insert(way.begin(), way.end());
        // Every edge of the ring, all running the same way.
        std::map<PolyEdge, std::vector<int>> between;  // From the near end to the far one.
        std::map<PolyEdge, int> near;
        near[start] = start.first;
        std::vector<int> crossed;
        const auto all = edges();
        for (bool again = true; again;) {
            again = false;
            for (const PolyEdge& e : way) {
                if (near.count(e) == 0) continue;
                for (const int f : all.at(e)) {
                    const std::vector<int>& p = faces[static_cast<std::size_t>(f)].points;
                    if (p.size() != 4) continue;
                    std::size_t i = 0;
                    while (edge(p[i], p[(i + 1) % 4]) != e) ++i;
                    const PolyEdge o = edge(p[(i + 2) % 4], p[(i + 3) % 4]);
                    if (onWay.count(o) == 0 || near.count(o) != 0) continue;
                    near[o] = near[e] == p[i] ? p[(i + 3) % 4] : p[(i + 2) % 4];
                    again = true;
                }
            }
        }
        for (const PolyEdge& e : way) {
            const int a = near.count(e) != 0 ? near[e] : e.first;
            const int b = a == e.first ? e.second : e.first;
            for (int k = 1; k <= cuts; ++k) {
                float t = static_cast<float>(k) / static_cast<float>(cuts + 1);
                t += (slide > 0 ? 1 - t : t) * slide * 0.98f;
                between[e].push_back(static_cast<int>(points.size()));
                points.push_back(points[static_cast<std::size_t>(a)] * (1 - t) + points[static_cast<std::size_t>(b)] * t);
            }
        }
        const std::size_t count = faces.size();
        for (std::size_t f = 0; f < count; ++f) {
            const std::vector<int> p = faces[f].points;
            const FaceMap map(*this, static_cast<int>(f));
            std::size_t cutEdges = 0;
            for (std::size_t i = 0; i < p.size(); ++i) cutEdges += between.count(edge(p[i], p[(i + 1) % p.size()]));
            if (cutEdges == 0) continue;
            const auto along = [&](int a, int b) {
                std::vector<int> m = between[edge(a, b)];
                const PolyEdge e = edge(a, b);
                if ((near.count(e) != 0 ? near[e] : e.first) != a) std::reverse(m.begin(), m.end());
                return m;
            };
            std::size_t i = 0;
            while (between.count(edge(p[i], p[(i + 1) % p.size()])) == 0) ++i;
            if (p.size() == 4 && cutEdges == 2 && between.count(edge(p[(i + 2) % 4], p[(i + 3) % 4])) != 0) {
                std::vector<int> one = along(p[i], p[(i + 1) % 4]), two = along(p[(i + 3) % 4], p[(i + 2) % 4]);
                one.insert(one.begin(), p[i]);
                one.push_back(p[(i + 1) % 4]);
                two.insert(two.begin(), p[(i + 3) % 4]);
                two.push_back(p[(i + 2) % 4]);
                for (std::size_t k = 0; k + 1 < one.size(); ++k) {
                    PolyFace g = faces[f];
                    g.points = {one[k], one[k + 1], two[k + 1], two[k]};
                    map.give(g, *this);
                    if (k + 2 < one.size()) made.push_back(edge(one[k + 1], two[k + 1]));
                    if (k == 0) faces[f] = std::move(g);
                    else faces.push_back(std::move(g));
                }
                continue;
            }
            // Where the cut ends, the next face only gets more corners.
            std::vector<int> now;
            for (std::size_t k = 0; k < p.size(); ++k) {
                now.push_back(p[k]);
                if (between.count(edge(p[k], p[(k + 1) % p.size()])) == 0) continue;
                const std::vector<int> m = along(p[k], p[(k + 1) % p.size()]);
                now.insert(now.end(), m.begin(), m.end());
            }
            faces[f].points = std::move(now);
            map.give(faces[f], *this);
        }
    }
    if (made.empty()) return false;
    unique(made);
    s.edges = std::move(made);
    return true;
}

bool PolyMesh::subdivide(PolySelection& s, int times) {
    if (s.empty() || s.mode == PolySelection::Points) return false;
    times = std::clamp(times, 1, 6);
    for (int round = 0; round < times; ++round) {
        std::map<PolyEdge, int> middle;
        for (const PolyEdge& e : as(s, PolySelection::Edges).edges) {
            middle[e] = static_cast<int>(points.size());
            points.push_back((points[static_cast<std::size_t>(e.first)] + points[static_cast<std::size_t>(e.second)]) * 0.5f);
        }
        const std::set<int> mine(s.faces.begin(), s.faces.end());
        std::vector<int> made;
        const std::size_t count = faces.size();
        for (std::size_t f = 0; f < count; ++f) {
            const std::vector<int> p = faces[f].points;
            const std::size_t n = p.size();
            const FaceMap map(*this, static_cast<int>(f));
            if (s.mode == PolySelection::Faces && mine.count(static_cast<int>(f)) != 0) {
                const int c = static_cast<int>(points.size());
                points.push_back(center(static_cast<int>(f)));
                for (std::size_t i = 0; i < n; ++i) {
                    PolyFace g = faces[f];
                    g.points = {p[i], middle[edge(p[i], p[(i + 1) % n])], c, middle[edge(p[(i + n - 1) % n], p[i])]};
                    map.give(g, *this);
                    if (i + 1 < n) {
                        made.push_back(static_cast<int>(faces.size()));
                        faces.push_back(std::move(g));
                    } else {
                        made.push_back(static_cast<int>(f));
                        faces[f] = std::move(g);
                    }
                }
                continue;
            }
            std::vector<int> now;
            for (std::size_t i = 0; i < n; ++i) {
                now.push_back(p[i]);
                if (const auto it = middle.find(edge(p[i], p[(i + 1) % n])); it != middle.end()) now.push_back(it->second);
            }
            if (now.size() == n) continue;
            faces[f].points = std::move(now);
            map.give(faces[f], *this);
        }
        if (s.mode == PolySelection::Edges) {
            std::vector<PolyEdge> halves;
            for (const auto& [e, m] : middle) {
                halves.push_back(edge(e.first, m));
                halves.push_back(edge(m, e.second));
            }
            unique(halves);
            s.edges = std::move(halves);
        } else {
            unique(made);
            s.faces = std::move(made);
        }
    }
    return true;
}

bool PolyMesh::bridge(PolySelection& s, int steps, float twist) {
    steps = std::clamp(steps, 1, 64);
    // Both rims, running as the new faces have to.
    std::vector<std::vector<int>> rims;
    bool round = true;
    PolyFace look;
    if (s.mode == PolySelection::Faces) {
        if (s.faces.size() != 2) return false;
        for (const int f : s.faces) rims.push_back(faces[static_cast<std::size_t>(f)].points);
        look = faces[static_cast<std::size_t>(s.faces[0])];
        std::vector<int> gone = s.faces;
        std::sort(gone.rbegin(), gone.rend());
        for (const int a : rims[0]) {
            if (std::find(rims[1].begin(), rims[1].end(), a) != rims[1].end()) return false;
        }
        for (const int f : gone) faces.erase(faces.begin() + f);
    } else if (s.mode == PolySelection::Edges) {
        const std::set<PolyEdge> mine(s.edges.begin(), s.edges.end());
        std::vector<std::pair<int, int>> open;
        const auto all = edges();
        for (const PolyEdge& e : s.edges) {
            const auto it = all.find(e);
            if (it == all.end() || it->second.size() != 1) continue;
            const std::vector<int>& p = faces[static_cast<std::size_t>(it->second[0])].points;
            look = faces[static_cast<std::size_t>(it->second[0])];
            for (std::size_t i = 0; i < p.size(); ++i) {
                if (edge(p[i], p[(i + 1) % p.size()]) == e) open.emplace_back(p[(i + 1) % p.size()], p[i]);
            }
        }
        rims = trace(open, true);
        if (rims.size() != 2) return false;
        const auto closes = [&](const std::vector<int>& r) { return r.size() > 2 && mine.count(edge(r.back(), r.front())) != 0; };
        if (closes(rims[0]) != closes(rims[1])) return false;
        round = closes(rims[0]);
    } else {
        return false;
    }
    look.uv.clear();
    look.shift = {};
    std::vector<int> a = rims[0];
    std::vector<int> b(rims[1].rbegin(), rims[1].rend());  // Now both run the same way.
    const auto at = [&](int p) { return points[static_cast<std::size_t>(p)]; };
    const auto pick = [](const std::vector<int>& v, std::size_t i) { return v[i % v.size()]; };
    if (round) {
        // Start where the way across is shortest. Measured from the middle of each, so that distance does not matter.
        Vec3 ca{}, cb{};
        for (const int p : a) ca += at(p) * (1.0f / static_cast<float>(a.size()));
        for (const int p : b) cb += at(p) * (1.0f / static_cast<float>(b.size()));
        float best = 1e30f;
        std::size_t shift = 0;
        for (std::size_t k = 0; k < b.size(); ++k) {
            float sum = 0;
            for (std::size_t i = 0; i < a.size(); ++i) sum += lengthSquared((at(a[i]) - ca) - (at(pick(b, k + i * b.size() / a.size())) - cb));
            if (sum < best * 0.9999f) {
                best = sum;
                shift = k;
            }
        }
        const int extra = static_cast<int>(std::lround(twist * static_cast<float>(b.size())));
        shift = static_cast<std::size_t>(((static_cast<int>(shift) + extra) % static_cast<int>(b.size()) + static_cast<int>(b.size())) % static_cast<int>(b.size()));
        std::rotate(b.begin(), b.begin() + static_cast<std::ptrdiff_t>(shift), b.end());
    }
    const std::size_t first = faces.size();
    if (a.size() == b.size()) {
        std::vector<std::vector<int>> rows{a};
        for (int k = 1; k < steps; ++k) {
            std::vector<int> row;
            const float t = static_cast<float>(k) / static_cast<float>(steps);
            for (std::size_t i = 0; i < a.size(); ++i) {
                row.push_back(static_cast<int>(points.size()));
                points.push_back(at(a[i]) * (1 - t) + at(b[i]) * t);
            }
            rows.push_back(std::move(row));
        }
        rows.push_back(b);
        for (std::size_t k = 0; k + 1 < rows.size(); ++k) {
            for (std::size_t i = 0; i < a.size() - (round ? 0 : 1); ++i) {
                look.points = {rows[k][i], pick(rows[k], i + 1), pick(rows[k + 1], i + 1), rows[k + 1][i]};
                faces.push_back(look);
            }
        }
    } else {
        // Triangles, always the shorter way across.
        std::size_t i = 0, j = 0;
        const std::size_t ni = a.size() - (round ? 0 : 1), nj = b.size() - (round ? 0 : 1);
        while (i < ni || j < nj) {
            const bool stepA = j >= nj || (i < ni && lengthSquared(at(pick(a, i + 1)) - at(pick(b, j))) <= lengthSquared(at(pick(b, j + 1)) - at(pick(a, i))));
            if (stepA) look.points = {pick(a, i), pick(a, i + 1), pick(b, j)};
            else look.points = {pick(a, i), pick(b, j + 1), pick(b, j)};
            (stepA ? i : j) += 1;
            faces.push_back(look);
        }
    }
    s.clear();
    s.mode = PolySelection::Faces;
    for (std::size_t f = first; f < faces.size(); ++f) s.faces.push_back(static_cast<int>(f));
    return true;
}

bool PolyMesh::fill(PolySelection& s) {
    std::vector<std::vector<int>> rims;
    PolyFace look;
    std::vector<std::pair<int, int>> open;
    for (const auto& [e, there] : edges()) {
        if (there.size() != 1) continue;
        const std::vector<int>& p = faces[static_cast<std::size_t>(there[0])].points;
        for (std::size_t i = 0; i < p.size(); ++i) {
            if (edge(p[i], p[(i + 1) % p.size()]) == e) open.emplace_back(p[(i + 1) % p.size()], p[i]);
        }
    }
    if (s.mode == PolySelection::Edges) {
        // Every hole that one of the edges belongs to.
        for (std::vector<int>& r : trace(open)) {
            bool wanted = false;
            for (std::size_t i = 0; i < r.size(); ++i) wanted = wanted || std::find(s.edges.begin(), s.edges.end(), edge(r[i], r[(i + 1) % r.size()])) != s.edges.end();
            if (wanted) rims.push_back(std::move(r));
        }
    } else if (s.mode == PolySelection::Points && s.points.size() >= 3) {
        // Around their middle, in the plane that they are about in.
        Vec3 c{};
        for (const int p : s.points) c += points[static_cast<std::size_t>(p)] * (1.0f / static_cast<float>(s.points.size()));
        Vec3 n{};
        for (std::size_t i = 0; i < s.points.size(); ++i) {
            for (std::size_t k = i + 1; k < s.points.size(); ++k) {
                const Vec3 m = cross(points[static_cast<std::size_t>(s.points[i])] - c, points[static_cast<std::size_t>(s.points[k])] - c);
                n += m * (dot(m, n) < 0 ? -1.0f : 1.0f);
            }
        }
        n = normalizedOrZero(n);
        if (lengthSquared(n) < 0.5f) return false;
        const Vec3 x = normalizedOrZero(points[static_cast<std::size_t>(s.points[0])] - c);
        const Vec3 y = cross(n, x);
        std::vector<std::pair<float, int>> order;
        for (const int p : s.points) {
            const Vec3 d = points[static_cast<std::size_t>(p)] - c;
            order.emplace_back(calc::atan2(dot(d, y), dot(d, x)), p);
        }
        std::sort(order.begin(), order.end());
        std::vector<int> r;
        for (const auto& [angle, p] : order) r.push_back(p);
        // The way that the faces around it ask for, else upwards.
        int votes = 0;
        for (std::size_t i = 0; i < r.size(); ++i) {
            const int a = r[i], b = r[(i + 1) % r.size()];
            if (std::find(open.begin(), open.end(), std::pair{a, b}) != open.end()) ++votes;
            if (std::find(open.begin(), open.end(), std::pair{b, a}) != open.end()) --votes;
        }
        if (votes < 0 || (votes == 0 && n.y < 0)) std::reverse(r.begin(), r.end());
        rims.push_back(std::move(r));
    }
    if (rims.empty()) return false;
    PolySelection out;
    for (std::vector<int>& r : rims) {
        out.faces.push_back(static_cast<int>(faces.size()));
        look.points = std::move(r);
        faces.push_back(look);
    }
    s = out;
    return true;
}

bool PolyMesh::remove(PolySelection& s) {
    if (s.empty()) return false;
    const std::set<int> gonePoints(s.points.begin(), s.points.end());
    const std::set<PolyEdge> goneEdges(s.edges.begin(), s.edges.end());
    const std::set<int> goneFaces(s.faces.begin(), s.faces.end());
    std::vector<PolyFace> kept;
    for (std::size_t f = 0; f < faces.size(); ++f) {
        const std::vector<int>& p = faces[f].points;
        bool gone = s.mode == PolySelection::Faces && goneFaces.count(static_cast<int>(f)) != 0;
        for (std::size_t i = 0; i < p.size() && !gone; ++i) {
            if (s.mode == PolySelection::Points) gone = gonePoints.count(p[i]) != 0;
            if (s.mode == PolySelection::Edges) gone = goneEdges.count(edge(p[i], p[(i + 1) % p.size()])) != 0;
        }
        if (!gone) kept.push_back(std::move(faces[f]));
    }
    if (kept.size() == faces.size()) return false;
    faces = std::move(kept);
    s.clear();
    tidy();
    return true;
}

bool PolyMesh::dissolve(PolySelection& s) {
    if (s.empty()) return false;
    bool any = false;
    std::set<int> loose;
    if (s.mode == PolySelection::Faces) {
        // All of them become one.
        std::vector<int> left = s.faces;
        for (bool again = true; again && left.size() > 1;) {
            again = false;
            for (std::size_t i = 1; i < left.size() && !again; ++i) {
                std::vector<int> both;
                PolyFace& f = faces[static_cast<std::size_t>(left[0])];
                if (!unite(f.points, faces[static_cast<std::size_t>(left[i])].points, both)) continue;
                const FaceMap map(*this, left[0]);
                f.points = both;
                map.give(f, *this);
                faces[static_cast<std::size_t>(left[i])].points.clear();
                left.erase(left.begin() + static_cast<std::ptrdiff_t>(i));
                again = any = true;
            }
        }
    } else if (s.mode == PolySelection::Edges) {
        for (const PolyEdge& e : s.edges) {
            std::vector<int> there;
            for (std::size_t f = 0; f < faces.size(); ++f) {
                const std::vector<int>& p = faces[f].points;
                for (std::size_t i = 0; i < p.size(); ++i) {
                    if (edge(p[i], p[(i + 1) % p.size()]) == e) there.push_back(static_cast<int>(f));
                }
            }
            std::vector<int> both;
            if (there.size() != 2 || there[0] == there[1] || !unite(faces[static_cast<std::size_t>(there[0])].points, faces[static_cast<std::size_t>(there[1])].points, both)) continue;
            const FaceMap map(*this, there[0]);
            faces[static_cast<std::size_t>(there[0])].points = both;
            map.give(faces[static_cast<std::size_t>(there[0])], *this);
            faces[static_cast<std::size_t>(there[1])].points.clear();
            loose.insert(e.first);
            loose.insert(e.second);
            any = true;
        }
    } else {
        for (const int p : s.points) {
            std::vector<int> there;
            for (std::size_t f = 0; f < faces.size(); ++f) {
                if (std::find(faces[f].points.begin(), faces[f].points.end(), p) != faces[f].points.end()) there.push_back(static_cast<int>(f));
            }
            // One after the other, for as long as they touch along an edge.
            while (there.size() > 1) {
                bool merged = false;
                for (std::size_t i = 1; i < there.size() && !merged; ++i) {
                    std::vector<int> both;
                    PolyFace& f = faces[static_cast<std::size_t>(there[0])];
                    if (!unite(f.points, faces[static_cast<std::size_t>(there[i])].points, both)) continue;
                    const FaceMap map(*this, there[0]);
                    f.points = both;
                    map.give(f, *this);
                    faces[static_cast<std::size_t>(there[i])].points.clear();
                    there.erase(there.begin() + static_cast<std::ptrdiff_t>(i));
                    merged = any = true;
                }
                if (!merged) break;
            }
            for (const int f : there) {
                PolyFace& g = faces[static_cast<std::size_t>(f)];
                const auto it = std::find(g.points.begin(), g.points.end(), p);
                if (it == g.points.end() || g.points.size() <= 3) continue;
                const FaceMap map(*this, f);
                g.points.erase(it);
                map.give(g, *this);
                any = true;
            }
        }
    }
    straighten({loose.begin(), loose.end()});
    if (!any) return false;
    s.clear();
    tidy();
    return true;
}

void PolyMesh::straighten(const std::vector<int>& which) {
    std::map<int, std::vector<int>> at;
    for (const int p : which) at[p];
    for (std::size_t f = 0; f < faces.size(); ++f) {
        for (const int p : faces[f].points) {
            if (const auto it = at.find(p); it != at.end()) it->second.push_back(static_cast<int>(f));
        }
    }
    for (const auto& [p, there] : at) {
        std::set<int> next;
        bool small = false;
        for (const int f : there) {
            const std::vector<int>& q = faces[static_cast<std::size_t>(f)].points;
            const std::size_t i = static_cast<std::size_t>(std::find(q.begin(), q.end(), p) - q.begin());
            next.insert({q[(i + 1) % q.size()], q[(i + q.size() - 1) % q.size()]});
            small = small || q.size() <= 3;
        }
        if (next.size() != 2 || small) continue;
        const Vec3 o = points[static_cast<std::size_t>(p)];
        const Vec3 u = normalizedOrZero(points[static_cast<std::size_t>(*next.begin())] - o), v = normalizedOrZero(points[static_cast<std::size_t>(*next.rbegin())] - o);
        if (dot(u, v) > -0.99999f) continue;
        for (const int f : there) {
            PolyFace& g = faces[static_cast<std::size_t>(f)];
            const FaceMap map(*this, f);
            std::erase(g.points, p);
            map.give(g, *this);
        }
    }
}

void PolyMesh::uniteAll(const std::vector<int>& which) {
    for (std::size_t i = 0; i < which.size(); ++i) {
        PolyFace& f = faces[static_cast<std::size_t>(which[i])];
        if (f.points.empty()) continue;
        const Vec3 up = normal(which[i]);
        const FaceMap map(*this, which[i]);
        bool grown = false;
        for (bool again = true; again;) {
            again = false;
            for (std::size_t k = i + 1; k < which.size(); ++k) {
                PolyFace& g = faces[static_cast<std::size_t>(which[k])];
                std::vector<int> both;
                if (g.points.empty() || dot(normal(which[k]), up) < 0.9999f || !unite(f.points, g.points, both)) continue;
                f.points = std::move(both);
                g.points.clear();
                g.uv.clear();
                again = grown = true;
            }
        }
        if (grown) map.give(f, *this);
    }
}

bool PolyMesh::mergePoints(PolySelection& s, const Vec3* where) {
    const std::vector<int> used = pointsOf(s);
    if (used.size() < 2) return false;
    Vec3 c{};
    for (const int p : used) c += points[static_cast<std::size_t>(p)] * (1.0f / static_cast<float>(used.size()));
    const std::set<int> mine(used.begin(), used.end());
    points[static_cast<std::size_t>(used[0])] = where != nullptr ? *where : c;
    for (PolyFace& f : faces) {
        for (int& p : f.points) p = mine.count(p) != 0 ? used[0] : p;
    }
    tidy();
    s.clear();
    s.mode = PolySelection::Points;
    if (map_[static_cast<std::size_t>(used[0])] >= 0) s.points = {map_[static_cast<std::size_t>(used[0])]};
    return true;
}

bool PolyMesh::connect(PolySelection& s) {
    if (s.mode != PolySelection::Points || s.points.size() < 2) return false;
    const std::set<int> mine(s.points.begin(), s.points.end());
    PolySelection out;
    out.mode = PolySelection::Edges;
    for (std::size_t f = 0; f < faces.size(); ++f) {
        std::vector<int> here;
        for (const int p : faces[f].points) {
            if (mine.count(p) != 0) here.push_back(p);
        }
        for (std::size_t i = 0; i < here.size(); ++i) {
            bool split = false;
            for (std::size_t k = i + 1; k < here.size() && !split; ++k) split = splitFace(static_cast<int>(f), here[i], here[k]) >= 0 && (out.edges.push_back(edge(here[i], here[k])), true);
            if (split) break;
        }
    }
    if (out.edges.empty()) return false;
    unique(out.edges);
    s = out;
    return true;
}

bool PolyMesh::flip(PolySelection& s) {
    if (s.mode != PolySelection::Faces || s.faces.empty()) return false;
    for (const int f : s.faces) {
        PolyFace& g = faces[static_cast<std::size_t>(f)];
        std::reverse(g.points.begin(), g.points.end());
        std::reverse(g.uv.begin(), g.uv.end());
    }
    return true;
}

bool PolyMesh::duplicate(PolySelection& s) {
    if (s.mode != PolySelection::Faces || s.faces.empty()) return false;
    const PolyMesh copy = part(s.faces);
    s.clear();
    for (std::size_t i = 0; i < copy.faces.size(); ++i) s.faces.push_back(static_cast<int>(faces.size() + i));
    append(copy, composeTransform({}, {}, {1, 1, 1}));
    return true;
}

bool PolyMesh::setSlot(const PolySelection& s, int slot) {
    bool any = false;
    for (const int f : as(s, PolySelection::Faces).faces) {
        any = any || faces[static_cast<std::size_t>(f)].slot != slot;
        faces[static_cast<std::size_t>(f)].slot = slot;
    }
    return any;
}

bool PolyMesh::flatten(const PolySelection& s) {
    const std::vector<int> used = pointsOf(s);
    if (used.size() < 4) return false;
    Vec3 c{}, n{};
    for (const int p : used) c += points[static_cast<std::size_t>(p)] * (1.0f / static_cast<float>(used.size()));
    for (const int f : as(s, PolySelection::Faces).faces) n += normal(f) * area(f);
    if (lengthSquared(n) < 1e-12f) {
        for (std::size_t i = 0; i + 1 < used.size(); ++i) {
            const Vec3 m = cross(points[static_cast<std::size_t>(used[i])] - c, points[static_cast<std::size_t>(used[i + 1])] - c);
            n += m * (dot(m, n) < 0 ? -1.0f : 1.0f);
        }
    }
    n = normalizedOrZero(n);
    if (lengthSquared(n) < 0.5f) return false;
    for (const int p : used) points[static_cast<std::size_t>(p)] -= n * dot(points[static_cast<std::size_t>(p)] - c, n);
    return true;
}

bool PolyMesh::cut(PolySelection& s, const Vec3& on, const Vec3& across_, int keep, bool onlySelected) {
    const Vec3 up = normalizedOrZero(across_);
    if (lengthSquared(up) < 0.5f || faces.empty()) return false;
    float size = 0;
    for (const Vec3& p : points) size = std::max(size, length(p - on));
    const float eps = std::max(size * 1e-5f, 1e-6f);
    std::set<int> mine;
    if (onlySelected) {
        const std::vector<int> f = as(s, PolySelection::Faces).faces;
        mine.insert(f.begin(), f.end());
        if (mine.empty()) return false;
    }
    std::vector<float> away;
    for (const Vec3& p : points) {
        const float d = dot(p - on, up);
        away.push_back(std::fabs(d) < eps ? 0.0f : d);
    }
    // New points where edges pass through the plane. Every face at such an edge gets them, so nothing tears.
    for (const auto& [e, there] : edges()) {
        if (onlySelected && std::none_of(there.begin(), there.end(), [&](int f) { return mine.count(f) != 0; })) continue;
        const float a = away[static_cast<std::size_t>(e.first)], b = away[static_cast<std::size_t>(e.second)];
        if (a * b >= 0) continue;
        const float t = a / (a - b);
        const int m = static_cast<int>(points.size());
        points.push_back(points[static_cast<std::size_t>(e.first)] * (1 - t) + points[static_cast<std::size_t>(e.second)] * t);
        away.push_back(0);
        for (const int f : there) {
            PolyFace& g = faces[static_cast<std::size_t>(f)];
            for (std::size_t i = 0; i < g.points.size(); ++i) {
                const std::size_t j = (i + 1) % g.points.size();
                if (edge(g.points[i], g.points[j]) != e) continue;
                const float w = g.points[i] == e.first ? t : 1 - t;
                if (g.uv.size() == g.points.size()) g.uv.insert(g.uv.begin() + static_cast<std::ptrdiff_t>(i) + 1, g.uv[i] * (1 - w) + g.uv[j] * w);
                g.points.insert(g.points.begin() + static_cast<std::ptrdiff_t>(i) + 1, m);
                break;
            }
        }
    }
    PolySelection made;
    made.mode = PolySelection::Edges;
    bool any = false;
    const std::size_t count = faces.size();
    for (std::size_t f = 0; f < count; ++f) {
        if (onlySelected && mine.count(static_cast<int>(f)) == 0) continue;
        const Vec3 n = normal(static_cast<int>(f));
        const Vec3 way = cross(n, up);
        std::vector<std::pair<float, int>> there;
        bool front = false, back = false;
        for (const int p : faces[f].points) {
            if (away[static_cast<std::size_t>(p)] == 0) there.emplace_back(dot(points[static_cast<std::size_t>(p)], way), p);
            front = front || away[static_cast<std::size_t>(p)] > 0;
            back = back || away[static_cast<std::size_t>(p)] < 0;
        }
        if (there.size() < 2 || !front || !back) continue;
        std::sort(there.begin(), there.end());
        std::vector<int> pieces{static_cast<int>(f)};
        for (std::size_t i = 0; i + 1 < there.size(); ++i) {
            const Vec3 m = (points[static_cast<std::size_t>(there[i].second)] + points[static_cast<std::size_t>(there[i + 1].second)]) * 0.5f;
            for (std::size_t k = 0; k < pieces.size(); ++k) {
                const std::vector<int>& p = faces[static_cast<std::size_t>(pieces[k])].points;
                if (std::find(p.begin(), p.end(), there[i].second) == p.end() || std::find(p.begin(), p.end(), there[i + 1].second) == p.end()) continue;
                // A face that bends back on itself is left and entered again. Only cut where it is.
                bool inside = false;
                Vec3 right, down;
                across(n, right, down);
                for (std::size_t a = 0, b = p.size() - 1; a < p.size(); b = a++) {
                    const Vec3 u = points[static_cast<std::size_t>(p[a])] - m, v = points[static_cast<std::size_t>(p[b])] - m;
                    const float uy = dot(u, down), vy = dot(v, down);
                    if ((uy > 0) != (vy > 0) && 0 < dot(u, right) + (dot(v, right) - dot(u, right)) * (0 - uy) / (vy - uy)) inside = !inside;
                }
                if (!inside && p.size() > 4) continue;
                if (const int other = splitFace(pieces[k], there[i].second, there[i + 1].second); other >= 0) {
                    made.edges.push_back(edge(there[i].second, there[i + 1].second));
                    pieces.push_back(other);
                    any = true;
                }
                break;
            }
        }
    }
    if (keep != 0 && !onlySelected) {
        std::vector<PolyFace> kept;
        for (std::size_t f = 0; f < faces.size(); ++f) {
            float side = 0;
            for (const int p : faces[f].points) {
                if (std::fabs(away[static_cast<std::size_t>(p)]) > std::fabs(side)) side = away[static_cast<std::size_t>(p)];
            }
            if (side * static_cast<float>(keep) > 0) kept.push_back(std::move(faces[f]));
        }
        if (kept.size() == faces.size()) return false;
        faces = std::move(kept);
        any = true;
        // Close it again.
        std::vector<std::pair<int, int>> open;
        std::set<std::pair<int, int>> steps;
        for (const PolyFace& f : faces) {
            for (std::size_t i = 0; i < f.points.size(); ++i) steps.emplace(f.points[i], f.points[(i + 1) % f.points.size()]);
        }
        for (const auto& [a, b] : steps) {
            if (away[static_cast<std::size_t>(a)] == 0 && away[static_cast<std::size_t>(b)] == 0 && steps.count({b, a}) == 0) open.emplace_back(b, a);
        }
        made.clear();
        made.mode = PolySelection::Faces;
        std::vector<std::vector<int>> rims = trace(open);
        const Vec3 out = up * static_cast<float>(-keep);
        const auto sizeOf = [&](const std::vector<int>& r) {
            std::vector<Vec3> p;
            for (const int i : r) p.push_back(points[static_cast<std::size_t>(i)]);
            return dot(loopNormal(p), out);
        };
        for (const std::vector<int>& r : rims) {
            if (sizeOf(r) <= 0) continue;  // The rim of a hole, like inside of a pipe.
            PolyFace g;
            g.slot = faces.empty() ? 0 : faces[0].slot;
            // Holes are joined to the rim around them by a cut from corner to corner.
            g.points = r;
            made.faces.push_back(static_cast<int>(faces.size()));
            faces.push_back(std::move(g));
        }
        for (const std::vector<int>& r : rims) {
            if (sizeOf(r) > 0) continue;
            for (const int f : made.faces) {
                // Two rims, one in the other: a ring of faces between them.
                PolyFace lid;
                lid.slot = faces[static_cast<std::size_t>(f)].slot;
                lid.points = r;
                faces.push_back(lid);
                PolySelection both;
                both.faces = {f, static_cast<int>(faces.size()) - 1};
                if (bridge(both, 1, 0)) {
                    std::erase(made.faces, f);
                    for (int& k : made.faces) k = k > f ? k - 1 : k;
                    made.faces.insert(made.faces.end(), both.faces.begin(), both.faces.end());
                } else {
                    faces.pop_back();
                }
                break;
            }
        }
        std::sort(made.faces.begin(), made.faces.end());
    }
    if (!any) {
        tidy();
        return false;
    }
    const std::vector<int> keptFaces = made.faces;
    tidy();
    for (PolyEdge& e : made.edges) e = edge(map_[static_cast<std::size_t>(e.first)], map_[static_cast<std::size_t>(e.second)]);
    unique(made.edges);
    s = made;
    return true;
}

void PolyMesh::mirror(int axis, bool join) {
    float size = 0;
    for (const Vec3& p : points) size = std::max(size, length(p));
    const float eps = std::max(size * 1e-4f, 1e-5f);
    const auto of = [&](Vec3& p) -> float& { return axis == 0 ? p.x : (axis == 1 ? p.y : p.z); };
    std::vector<int> other;
    const std::size_t count = points.size();
    for (std::size_t i = 0; i < count; ++i) {
        if (join && std::fabs(of(points[i])) < eps) {
            of(points[i]) = 0;
            other.push_back(static_cast<int>(i));
            continue;
        }
        Vec3 p = points[i];
        of(p) = -of(p);
        other.push_back(static_cast<int>(points.size()));
        points.push_back(p);
    }
    // Faces in the middle would end up inside.
    if (join) std::erase_if(faces, [&](const PolyFace& f) { return std::all_of(f.points.begin(), f.points.end(), [&](int p) { return other[static_cast<std::size_t>(p)] == p; }); });
    const std::size_t had = faces.size();
    for (std::size_t f = 0; f < had; ++f) {
        PolyFace g = faces[f];
        std::reverse(g.points.begin(), g.points.end());
        std::reverse(g.uv.begin(), g.uv.end());
        for (int& p : g.points) p = other[static_cast<std::size_t>(p)];
        faces.push_back(std::move(g));
    }
    tidy();
}

void PolyMesh::rounder(int times) {
    // After Catmull and Clark.
    for (int round = 0; round < std::clamp(times, 0, 4); ++round) {
        const auto all = edges();
        std::vector<Vec3> middles;
        for (std::size_t f = 0; f < faces.size(); ++f) middles.push_back(center(static_cast<int>(f)));
        std::vector<Vec3> faceSum(points.size()), edgeSum(points.size()), rimSum(points.size());
        std::vector<int> faceCount(points.size()), edgeCount(points.size()), rimCount(points.size());
        for (std::size_t f = 0; f < faces.size(); ++f) {
            for (const int p : faces[f].points) {
                faceSum[static_cast<std::size_t>(p)] += middles[f];
                ++faceCount[static_cast<std::size_t>(p)];
            }
        }
        std::map<PolyEdge, int> middle;
        const std::vector<Vec3> old = points;
        for (const auto& [e, there] : all) {
            const Vec3 a = old[static_cast<std::size_t>(e.first)], b = old[static_cast<std::size_t>(e.second)];
            const Vec3 half = (a + b) * 0.5f;
            middle[e] = static_cast<int>(points.size());
            points.push_back(there.size() == 2 ? (a + b + middles[static_cast<std::size_t>(there[0])] + middles[static_cast<std::size_t>(there[1])]) * 0.25f : half);
            for (const int p : {e.first, e.second}) {
                edgeSum[static_cast<std::size_t>(p)] += half;
                ++edgeCount[static_cast<std::size_t>(p)];
                if (there.size() == 2) continue;
                rimSum[static_cast<std::size_t>(p)] += half;
                ++rimCount[static_cast<std::size_t>(p)];
            }
        }
        for (std::size_t i = 0; i < old.size(); ++i) {
            if (faceCount[i] == 0) continue;
            if (rimCount[i] > 0) {
                points[i] = rimCount[i] == 2 ? old[i] * 0.5f + rimSum[i] * 0.25f : old[i];
                continue;
            }
            const float n = static_cast<float>(faceCount[i]);
            points[i] = (faceSum[i] * (1 / n) + edgeSum[i] * (2 / static_cast<float>(edgeCount[i])) + old[i] * (n - 3)) * (1 / n);
        }
        std::vector<PolyFace> next;
        for (std::size_t f = 0; f < faces.size(); ++f) {
            const std::vector<int>& p = faces[f].points;
            const std::size_t n = p.size();
            const bool own = faces[f].uv.size() == n;
            Vec2 mid{};
            for (std::size_t i = 0; own && i < n; ++i) mid = mid + faces[f].uv[i] * (1.0f / static_cast<float>(n));
            const int c = static_cast<int>(points.size());
            points.push_back(middles[f]);
            for (std::size_t i = 0; i < n; ++i) {
                PolyFace g = faces[f];
                g.points = {p[i], middle[edge(p[i], p[(i + 1) % n])], c, middle[edge(p[(i + n - 1) % n], p[i])]};
                if (own) g.uv = {faces[f].uv[i], (faces[f].uv[i] + faces[f].uv[(i + 1) % n]) * 0.5f, mid, (faces[f].uv[i] + faces[f].uv[(i + n - 1) % n]) * 0.5f};
                next.push_back(std::move(g));
            }
        }
        faces = std::move(next);
    }
}

int PolyMesh::weld(float distance) {
    std::vector<int> order(points.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](int a, int b) { return points[static_cast<std::size_t>(a)].x < points[static_cast<std::size_t>(b)].x; });
    std::vector<int> to(points.size(), -1);
    int gone = 0;
    for (std::size_t i = 0; i < order.size(); ++i) {
        const int a = order[i];
        if (to[static_cast<std::size_t>(a)] >= 0) continue;
        to[static_cast<std::size_t>(a)] = a;
        for (std::size_t k = i + 1; k < order.size() && points[static_cast<std::size_t>(order[k])].x - points[static_cast<std::size_t>(a)].x <= distance; ++k) {
            const int b = order[k];
            if (to[static_cast<std::size_t>(b)] >= 0 || lengthSquared(points[static_cast<std::size_t>(b)] - points[static_cast<std::size_t>(a)]) > distance * distance) continue;
            to[static_cast<std::size_t>(b)] = a;
            ++gone;
        }
    }
    if (gone == 0) return 0;
    for (PolyFace& f : faces) {
        for (int& p : f.points) p = to[static_cast<std::size_t>(p)];
    }
    tidy();
    return gone;
}

PolyMesh PolyMesh::part(const std::vector<int>& which) const {
    PolyMesh out;
    out.smooth = smooth;
    out.points = points;
    for (const int f : which) out.faces.push_back(faces[static_cast<std::size_t>(f)]);
    out.tidy();
    return out;
}

void PolyMesh::append(const PolyMesh& other, const Mat4& place) {
    const int first = static_cast<int>(points.size());
    for (const Vec3& p : other.points) points.push_back(transformPoint(place, p));
    const bool mirrored = dot(cross(transformDirection(place, {1, 0, 0}), transformDirection(place, {0, 1, 0})), transformDirection(place, {0, 0, 1})) < 0;
    for (PolyFace f : other.faces) {
        for (int& p : f.points) p += first;
        if (mirrored) {
            std::reverse(f.points.begin(), f.points.end());
            std::reverse(f.uv.begin(), f.uv.end());
        }
        faces.push_back(std::move(f));
    }
}

// ---- In and out -----------------------------------------------------------------------------------------

void PolyMesh::build(int slot, std::vector<SourceVertex>& vertices, std::vector<std::uint32_t>& indices) const {
    std::vector<Vec3> normals;
    std::vector<std::vector<int>> at(points.size());
    for (std::size_t f = 0; f < faces.size(); ++f) {
        normals.push_back(normal(static_cast<int>(f)));
        for (const int p : faces[f].points) at[static_cast<std::size_t>(p)].push_back(static_cast<int>(f));
    }
    const float least = calc::cos(radians(std::clamp(smooth, 0.0f, 180.0f)) + 1e-4f);
    for (std::size_t f = 0; f < faces.size(); ++f) {
        const PolyFace& g = faces[f];
        if (slot >= 0 && g.slot != slot) continue;
        const auto first = static_cast<std::uint32_t>(vertices.size());
        for (std::size_t i = 0; i < g.points.size(); ++i) {
            SourceVertex v;
            v.position = points[static_cast<std::size_t>(g.points[i])];
            v.uv = uvAt(static_cast<int>(f), static_cast<int>(i));
            if (weights.size() == points.size()) {
                const PolyWeights& w = weights[static_cast<std::size_t>(g.points[i])];
                for (std::size_t k = 0; k < 4; ++k) {
                    v.joints[k] = w.bone[k];
                    v.weights[k] = w.share[k];
                }
            }
            if (v.weights[0] + v.weights[1] + v.weights[2] + v.weights[3] < 1e-4f) {
                for (std::size_t k = 0; k < 4; ++k) v.joints[k] = 0, v.weights[k] = k == 0 ? 1.0f : 0.0f;
            }
            Vec3 n = normals[f];
            if (smooth > 0) {
                n = {};
                for (const int other : at[static_cast<std::size_t>(g.points[i])]) {
                    const Vec3& m = normals[static_cast<std::size_t>(other)];
                    if (other != static_cast<int>(f) && dot(m, normals[f]) < least) continue;
                    // By the angle that it takes up here, so that more corners do not count for more.
                    const std::vector<int>& q = faces[static_cast<std::size_t>(other)].points;
                    const std::size_t k = static_cast<std::size_t>(std::find(q.begin(), q.end(), g.points[i]) - q.begin());
                    const Vec3 u = normalizedOrZero(points[static_cast<std::size_t>(q[(k + 1) % q.size()])] - v.position);
                    const Vec3 w = normalizedOrZero(points[static_cast<std::size_t>(q[(k + q.size() - 1) % q.size()])] - v.position);
                    n += m * calc::acos(std::clamp(dot(u, w), -1.0f, 1.0f));
                }
                n = normalizedOrZero(n);
                if (lengthSquared(n) < 0.5f) n = normals[f];
            }
            v.normal = lengthSquared(n) > 0.5f ? n : Vec3{0, 1, 0};
            vertices.push_back(v);
        }
        for (const int c : triangles(static_cast<int>(f))) indices.push_back(first + static_cast<std::uint32_t>(c));
    }
}

PolyMesh PolyMesh::fromTriangles(const std::vector<Vec3>& positions, const std::vector<Vec2>& uvs, const std::vector<std::uint32_t>& indices) {
    PolyMesh out;
    out.points = positions;
    const bool own = uvs.size() == positions.size();
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        PolyFace f;
        for (std::size_t k = 0; k < 3; ++k) {
            f.points.push_back(static_cast<int>(indices[i + k]));
            if (own) f.uv.push_back(uvs[indices[i + k]]);
        }
        out.faces.push_back(std::move(f));
    }
    Vec3 lo{1e30f, 1e30f, 1e30f}, hi = -lo;
    for (const Vec3& p : positions) {
        lo = minVec(lo, p);
        hi = maxVec(hi, p);
    }
    out.weld(positions.empty() ? 0 : std::max(length(hi - lo) * 1e-5f, 1e-7f));
    // Pairs of triangles that were one rectangle, the longest shared edges first.
    std::vector<std::pair<float, PolyEdge>> shared;
    const auto all = out.edges();
    for (const auto& [e, there] : all) {
        if (there.size() == 2) shared.emplace_back(-lengthSquared(out.points[static_cast<std::size_t>(e.first)] - out.points[static_cast<std::size_t>(e.second)]), e);
    }
    std::sort(shared.begin(), shared.end());
    for (const auto& [size, e] : shared) {
        PolyFace& f = out.faces[static_cast<std::size_t>(all.at(e)[0])];
        PolyFace& g = out.faces[static_cast<std::size_t>(all.at(e)[1])];
        if (f.points.size() != 3 || g.points.size() != 3) continue;
        const Vec3 n = out.normal(all.at(e)[0]);
        if (dot(n, out.normal(all.at(e)[1])) < 0.99995f) continue;
        std::vector<int> both;
        if (!unite(f.points, g.points, both) || both.size() != 4) continue;
        bool good = true;
        for (std::size_t i = 0; i < 4; ++i) {
            const Vec3 p = out.points[static_cast<std::size_t>(both[i])];
            good = good && dot(cross(out.points[static_cast<std::size_t>(both[(i + 1) % 4])] - p, out.points[static_cast<std::size_t>(both[(i + 2) % 4])] - p), n) > 0;
        }
        const FaceMap map(out, all.at(e)[0]);
        for (std::size_t i = 0; own && good && i < 3; ++i) {
            const Vec2 d = map.at(out.points[static_cast<std::size_t>(g.points[i])]) - g.uv[i];
            good = std::fabs(d.x) + std::fabs(d.y) < 0.002f;
        }
        if (!good) continue;
        f.points = both;
        map.give(f, out);
        g.points.clear();
    }
    out.tidy();
    return out;
}

Json PolyMesh::save() const {
    Json j{{"version", 1}, {"smooth", smooth}, {"points", Json::array()}, {"faces", Json::array()}};
    for (const Vec3& p : points) j["points"].push_back({p.x, p.y, p.z});
    for (const PolyFace& f : faces) {
        Json g{{"points", f.points}};
        if (f.slot != 0) g["slot"] = f.slot;
        if (f.angle != 0) g["angle"] = f.angle;
        if (f.shift.x != 0 || f.shift.y != 0) g["shift"] = {f.shift.x, f.shift.y};
        if (f.repeat.x != 1 || f.repeat.y != 1) g["repeat"] = {f.repeat.x, f.repeat.y};
        if (!f.uv.empty()) {
            g["uv"] = Json::array();
            for (const Vec2& t : f.uv) g["uv"].push_back({t.x, t.y});
        }
        j["faces"].push_back(std::move(g));
    }
    if (!weights.empty() && weights.size() == points.size()) {
        j["weights"] = Json::array();
        for (const PolyWeights& w : weights) {
            Json one = Json::array();  // Bone, share, bone, share, ...
            for (std::size_t k = 0; k < 4; ++k) {
                if (w.share[k] <= 0) continue;
                one.push_back(w.bone[k]);
                one.push_back(w.share[k]);
            }
            j["weights"].push_back(std::move(one));
        }
    }
    return j;
}

bool PolyMesh::load(const Json& j) {
    PolyMesh out;
    const auto number = [](const Json& v, float& to) {
        if (!v.is_number()) return false;
        to = v.get<float>();
        return std::isfinite(to);
    };
    const auto pair = [&](const Json& v, Vec2& to) { return v.is_array() && v.size() == 2 && number(v[0], to.x) && number(v[1], to.y); };
    if (!j.is_object() || !j.contains("points") || !j["points"].is_array() || !j.contains("faces") || !j["faces"].is_array()) return false;
    if (j.contains("smooth") && !number(j["smooth"], out.smooth)) return false;
    for (const Json& p : j["points"]) {
        Vec3 v;
        if (!p.is_array() || p.size() != 3 || !number(p[0], v.x) || !number(p[1], v.y) || !number(p[2], v.z)) return false;
        out.points.push_back(v);
    }
    for (const Json& g : j["faces"]) {
        PolyFace f;
        if (!g.is_object() || !g.contains("points") || !g["points"].is_array()) return false;
        for (const Json& p : g["points"]) {
            if (!p.is_number_integer()) return false;
            const std::int64_t i = p.get<std::int64_t>();
            if (i < 0 || i >= static_cast<std::int64_t>(out.points.size())) return false;
            f.points.push_back(static_cast<int>(i));
        }
        if (g.contains("slot")) {
            if (!g["slot"].is_number_integer()) return false;
            f.slot = static_cast<int>(std::clamp<std::int64_t>(g["slot"].get<std::int64_t>(), 0, 63));
        }
        if (g.contains("angle") && !number(g["angle"], f.angle)) return false;
        if (g.contains("shift") && !pair(g["shift"], f.shift)) return false;
        if (g.contains("repeat") && !pair(g["repeat"], f.repeat)) return false;
        if (g.contains("uv")) {
            if (!g["uv"].is_array() || g["uv"].size() != f.points.size()) return false;
            for (const Json& t : g["uv"]) {
                Vec2 v;
                if (!pair(t, v)) return false;
                f.uv.push_back(v);
            }
        }
        out.faces.push_back(std::move(f));
    }
    if (j.contains("weights")) {
        if (!j["weights"].is_array() || j["weights"].size() != out.points.size()) return false;
        for (const Json& one : j["weights"]) {
            if (!one.is_array() || one.size() > 8 || one.size() % 2 != 0) return false;
            PolyWeights w;
            for (std::size_t k = 0; k < one.size() / 2; ++k) {
                if (!one[k * 2].is_number_integer() || !number(one[k * 2 + 1], w.share[k])) return false;
                const std::int64_t b = one[k * 2].get<std::int64_t>();
                if (b < 0 || b >= ShapeBones::kMost || w.share[k] < 0 || w.share[k] > 1000) return false;
                w.bone[k] = static_cast<std::uint16_t>(b);
            }
            out.weights.push_back(w);
        }
    }
    if (!out.check().empty()) return false;
    *this = std::move(out);
    return true;
}

Json ShapeAsset::save() const {
    Json j = mesh.save();
    j["materials"] = materials;
    if (!bones.empty()) bones.save(j);
    return j;
}

bool ShapeAsset::load(const Json& j) {
    std::vector<std::string> names;
    if (j.is_object() && j.contains("materials")) {
        if (!j["materials"].is_array()) return false;
        for (const Json& m : j["materials"]) {
            if (!m.is_string()) return false;
            names.push_back(m.get<std::string>());
        }
    }
    ShapeBones own;
    PolyMesh all;
    if (!all.load(j) || !own.load(j)) return false;
    for (PolyWeights& w : all.weights) {
        for (std::size_t k = 0; k < 4; ++k) {
            if (w.bone[k] >= own.bones.size()) w.bone[k] = 0, w.share[k] = 0;
        }
    }
    if (own.empty()) all.weights.clear();
    mesh = std::move(all);
    bones = std::move(own);
    materials = std::move(names);
    return true;
}

bool ShapeAsset::read(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    return in && load(Json::parse(in, nullptr, false));
}

bool ShapeAsset::write(const std::filesystem::path& file) const {
    const std::filesystem::path temp = file.string() + ".tmp";
    std::error_code ec;
    {
        std::ofstream out(temp, std::ios::binary);
        out << save().dump() << '\n';
        if (!out.flush()) {
            std::filesystem::remove(temp, ec);
            return false;
        }
    }
    replaceFile(temp, file, ec);
    return !ec;
}

}  // namespace orange
