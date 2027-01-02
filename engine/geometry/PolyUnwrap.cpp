// Lays a shape out flat, so that one picture fits around it: cut into pieces that are nearly flat, flatten each one with
// as little distortion as possible, and put them next to each other.
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <numeric>
#include <set>
#include <unordered_map>

#include "engine/core/Jobs.h"
#include "engine/geometry/PolyMesh.h"
#include "engine/core/Calc.h"

namespace orange {
namespace {

std::size_t at(int i) { return static_cast<std::size_t>(i); }

struct Piece {
    std::vector<int> faces;
    std::vector<std::vector<Vec2>> uv;  // For each face, one for each corner.
    Vec2 size;
    Vec2 place;
};

// What a flat piece needs: corners are the same where faces of this piece hang together.
struct Net {
    std::vector<Vec3> points;
    std::vector<std::vector<int>> corners;    // For each face.
    std::vector<std::array<int, 3>> triangles;
};

// Least squares conformal: angles stay as well as they can. Solved by conjugate gradients, from a guess.
// Every triangle asks for two things that are linear in the flat coordinates, and two points are held.
void conformal(const Net& net, std::vector<Vec2>& flat) {
    const std::size_t n = flat.size();
    struct Row {
        std::array<int, 3> p;
        std::array<double, 3> a, b;  // Real and imaginary part of each weight.
    };
    std::vector<Row> rows;
    for (const std::array<int, 3>& t : net.triangles) {
        const Vec3 &p = net.points[at(t[0])], &q = net.points[at(t[1])], &r = net.points[at(t[2])];
        const Vec3 x = normalizedOrZero(q - p), u = q - p, v = r - p, z = normalizedOrZero(cross(u, v));
        if (lengthSquared(z) < 0.5f) continue;
        const Vec3 y = cross(z, x);
        const double x1 = length(u), x2 = dot(v, x), y2 = dot(v, y);
        const double area = std::sqrt(std::max(x1 * y2, 1e-20));
        Row row;
        row.p = t;
        row.a = {(x2 - x1) / area, -x2 / area, x1 / area};
        row.b = {y2 / area, -y2 / area, 0};
        rows.push_back(row);
    }
    // The two that are furthest apart, more or less.
    std::size_t one = 0, two = 0;
    for (int round = 0; round < 3; ++round) {
        float far = -1;
        for (std::size_t i = 0; i < n; ++i) {
            const float d = (flat[i].x - flat[one].x) * (flat[i].x - flat[one].x) + (flat[i].y - flat[one].y) * (flat[i].y - flat[one].y);
            if (d > far) {
                far = d;
                two = i;
            }
        }
        std::swap(one, two);
    }
    if (one == two || rows.empty()) return;
    const auto held = [&](std::size_t i) { return i / 2 == one || i / 2 == two; };
    std::vector<double> x(n * 2);
    for (std::size_t i = 0; i < n; ++i) {
        x[i * 2] = flat[i].x;
        x[i * 2 + 1] = flat[i].y;
    }
    // (Mt M) v
    std::vector<double> scale(n * 2, 0);
    const auto apply = [&](const std::vector<double>& v, std::vector<double>& out) {
        std::fill(out.begin(), out.end(), 0.0);
        for (const Row& r : rows) {
            double re = 0, im = 0;
            for (std::size_t k = 0; k < 3; ++k) {
                const double a = v[at(r.p[k]) * 2], b = v[at(r.p[k]) * 2 + 1];
                re += r.a[k] * a - r.b[k] * b;
                im += r.b[k] * a + r.a[k] * b;
            }
            for (std::size_t k = 0; k < 3; ++k) {
                out[at(r.p[k]) * 2] += r.a[k] * re + r.b[k] * im;
                out[at(r.p[k]) * 2 + 1] += -r.b[k] * re + r.a[k] * im;
            }
        }
        for (const std::size_t i : {one, two}) out[i * 2] = out[i * 2 + 1] = 0;
    };
    for (const Row& r : rows) {
        for (std::size_t k = 0; k < 3; ++k) {
            const double w = r.a[k] * r.a[k] + r.b[k] * r.b[k];
            scale[at(r.p[k]) * 2] += w;
            scale[at(r.p[k]) * 2 + 1] += w;
        }
    }
    std::vector<double> residual(n * 2), step(n * 2), moved(n * 2), eased(n * 2);
    apply(x, residual);
    for (double& r : residual) r = -r;
    const auto ease = [&] {
        for (std::size_t i = 0; i < n * 2; ++i) eased[i] = held(i) || scale[i] <= 0 ? 0 : residual[i] / scale[i];
    };
    ease();
    step = eased;
    double power = std::inner_product(residual.begin(), residual.end(), eased.begin(), 0.0);
    const double enough = power * 1e-12;
    const std::size_t rounds = std::min<std::size_t>(n * 2 + 20, 4000);
    for (std::size_t round = 0; round < rounds && power > enough && power > 1e-30; ++round) {
        apply(step, moved);
        const double bend = std::inner_product(step.begin(), step.end(), moved.begin(), 0.0);
        if (bend <= 0) break;
        const double k = power / bend;
        for (std::size_t i = 0; i < n * 2; ++i) {
            x[i] += step[i] * k;
            residual[i] -= moved[i] * k;
        }
        ease();
        const double next = std::inner_product(residual.begin(), residual.end(), eased.begin(), 0.0);
        for (std::size_t i = 0; i < n * 2; ++i) step[i] = eased[i] + step[i] * (next / power);
        power = next;
    }
    for (std::size_t i = 0; i < n; ++i) flat[i] = {static_cast<float>(x[i * 2]), static_cast<float>(x[i * 2 + 1])};
}

float turned(const std::vector<Vec2>& flat, const std::array<int, 3>& t) {
    const Vec2 &a = flat[at(t[0])], &b = flat[at(t[1])], &c = flat[at(t[2])];
    return ((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x)) * 0.5f;
}

void layOut(const PolyMesh& mesh, Piece& piece) {
    Net net;
    std::unordered_map<int, int> index;
    Vec3 normal;
    for (const int f : piece.faces) {
        std::vector<int>& mine = net.corners.emplace_back();
        for (const int p : mesh.faces[at(f)].points) {
            const auto [it, fresh] = index.emplace(p, static_cast<int>(net.points.size()));
            if (fresh) net.points.push_back(mesh.points[at(p)]);
            mine.push_back(it->second);
        }
        const std::vector<int> t = mesh.triangles(f);
        for (std::size_t i = 0; i + 2 < t.size(); i += 3) net.triangles.push_back({mine[at(t[i])], mine[at(t[i + 1])], mine[at(t[i + 2])]});
        normal += mesh.normal(f) * mesh.area(f);
    }
    normal = normalizedOrZero(normal);
    if (lengthSquared(normal) < 0.5f) normal = mesh.normal(piece.faces[0]);
    // Seen from the front. Walls stay upright.
    const Vec3 up = std::fabs(normal.y) > 0.9f ? Vec3{0, 0, -1} : Vec3{0, 1, 0};
    const Vec3 right = normalizedOrZero(cross(up, normal)), above = cross(normal, right);
    std::vector<Vec2> seen;
    for (const Vec3& p : net.points) seen.push_back({dot(p, right), dot(p, above)});
    std::vector<Vec2> flat = seen;
    bool even = true;  // Nothing to gain in a plane.
    for (const int f : piece.faces) even = even && dot(mesh.normal(f), normal) > 0.9999f;
    if (!even) {
        conformal(net, flat);
        const bool good = std::all_of(net.triangles.begin(), net.triangles.end(), [&](const std::array<int, 3>& t) { return std::isfinite(turned(flat, t)) && turned(flat, t) > -1e-9f; });
        if (!good) flat = seen;
    }
    // As large as it is, so that a picture has the same grain everywhere.
    double real = 0, laid = 0;
    for (const int f : piece.faces) real += mesh.area(f);
    for (const std::array<int, 3>& t : net.triangles) laid += std::fabs(turned(flat, t));
    const float grow = laid > 1e-20 ? static_cast<float>(std::sqrt(real / laid)) : 1.0f;
    // Turned so that it takes the least room, in steps from its longest side: straight things lie straight.
    float start = 0, longest = 0;
    for (const std::vector<int>& face : net.corners) {
        for (std::size_t i = 0; i < face.size(); ++i) {
            const Vec2 &a = flat[at(face[i])], &b = flat[at(face[(i + 1) % face.size()])];
            const float l = calc::hypot(b.x - a.x, b.y - a.y);
            if (l <= longest * 1.0001f) continue;
            longest = l;
            start = -calc::atan2(b.y - a.y, b.x - a.x);
        }
    }
    float least = FLT_MAX;
    Vec2 lowest;
    float c = 1, s = 0;
    start = std::remainder(start, radians(90));  // Or what is upright would lie on its side.
    for (int k = 0; k < 18; ++k) {
        const float a = start + radians(static_cast<float>(k) * 5);
        Vec2 lo{FLT_MAX, FLT_MAX}, hi{-FLT_MAX, -FLT_MAX};
        for (const Vec2& p : flat) {
            const Vec2 q{p.x * calc::cos(a) - p.y * calc::sin(a), p.x * calc::sin(a) + p.y * calc::cos(a)};
            lo = {std::min(lo.x, q.x), std::min(lo.y, q.y)};
            hi = {std::max(hi.x, q.x), std::max(hi.y, q.y)};
        }
        const float room = (hi.x - lo.x) * (hi.y - lo.y);
        if (room >= least * 0.98f) continue;
        least = room;
        lowest = lo;
        c = calc::cos(a);
        s = calc::sin(a);
        piece.size = {(hi.x - lo.x) * grow, (hi.y - lo.y) * grow};
    }
    for (const std::vector<int>& face : net.corners) {
        std::vector<Vec2>& out = piece.uv.emplace_back();
        for (const int p : face) {
            const Vec2& q = flat[at(p)];
            out.push_back({(q.x * c - q.y * s - lowest.x) * grow, (q.x * s + q.y * c - lowest.y) * grow});
        }
    }
}

// Puts boxes on a strip of this width, each as low as it goes, and returns how high that gets.
float settle(std::vector<Piece>& pieces, const std::vector<std::size_t>& order, float width, float gap) {
    struct Step {
        float x, y;
    };
    std::vector<Step> line{{0, 0}};  // The upper edge of what is there. Each step goes on to the next.
    float height = 0;
    for (const std::size_t i : order) {
        const float w = pieces[i].size.x + gap, h = pieces[i].size.y + gap;
        float best = FLT_MAX, x = 0;
        for (std::size_t k = 0; k < line.size(); ++k) {
            if (line[k].x + w > width * 1.00001f && line[k].x > 0) break;
            float y = 0;
            for (std::size_t j = k; j < line.size() && (j == k || line[j].x < line[k].x + w - 1e-6f); ++j) y = std::max(y, line[j].y);
            if (y < best - 1e-6f) {
                best = y;
                x = line[k].x;
            }
        }
        pieces[i].place = {x + gap * 0.5f, best + gap * 0.5f};
        height = std::max(height, best + h);
        std::vector<Step> next;
        float after = 0;
        for (const Step& s : line) {
            if (s.x <= x + w) after = s.y;
            if (s.x < x) next.push_back(s);
        }
        next.push_back({x, best + h});
        if (x + w < width) next.push_back({x + w, after});
        for (const Step& s : line) {
            if (s.x > x + w) next.push_back(s);
        }
        line = std::move(next);
    }
    return height;
}

// Lays pieces into a square picture, as large as possible.
void pack(std::vector<PolyFace>& faces, std::vector<Piece>& pieces, float margin) {
    std::vector<std::size_t> order(pieces.size());
    std::iota(order.begin(), order.end(), 0u);
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return pieces[a].size.y > pieces[b].size.y; });
    double all = 0;
    float widest = 0;
    for (const Piece& p : pieces) {
        all += static_cast<double>(p.size.x) * p.size.y;
        widest = std::max(widest, p.size.x);
    }
    const float side = std::max(static_cast<float>(std::sqrt(all)), 1e-6f);
    const float gap = side * std::clamp(margin, 0.0f, 0.1f);
    float best = FLT_MAX, width = side;
    for (int k = 0; k < 24; ++k) {
        const float w = std::max(side * (1 + static_cast<float>(k) * 0.04f), widest + gap);
        const float square = std::max(settle(pieces, order, w, gap), w);
        if (square >= best) continue;
        best = square;
        width = w;
    }
    settle(pieces, order, width, gap);
    for (const Piece& p : pieces) {
        for (std::size_t i = 0; i < p.faces.size(); ++i) {
            PolyFace& f = faces[at(p.faces[i])];
            f.uv = p.uv[i];
            for (Vec2& uv : f.uv) uv = {(uv.x + p.place.x) / best, 1 - (uv.y + p.place.y) / best};
            f.shift = {};
            f.angle = 0;
            f.repeat = {1, 1};
        }
    }
}

}  // namespace

int PolyMesh::unwrap(float degrees, const std::vector<PolyEdge>& seams, float margin) {
    if (faces.empty()) return 0;
    const std::set<PolyEdge> cut(seams.begin(), seams.end());
    std::vector<std::vector<int>> beside(faces.size());
    for (const auto& [e, there] : edges()) {
        if (there.size() != 2 || cut.count(e) != 0) continue;
        beside[at(there[0])].push_back(there[1]);
        beside[at(there[1])].push_back(there[0]);
    }
    // Pieces grow from the largest face that is left, as long as faces look about the same way.
    std::vector<Vec3> normals;
    std::vector<float> areas;
    for (int f = 0; f < static_cast<int>(faces.size()); ++f) {
        normals.push_back(normal(f));
        areas.push_back(area(f));
    }
    std::vector<int> first(faces.size());
    std::iota(first.begin(), first.end(), 0);
    std::stable_sort(first.begin(), first.end(), [&](int a, int b) { return areas[at(a)] > areas[at(b)]; });
    const float least = calc::cos(radians(std::clamp(degrees, 1.0f, 89.0f)));
    std::vector<int> in(faces.size(), -1);
    std::vector<Piece> pieces;
    for (const int seed : first) {
        if (in[at(seed)] >= 0) continue;
        const int id = static_cast<int>(pieces.size());
        Piece& piece = pieces.emplace_back();
        in[at(seed)] = id;
        piece.faces.push_back(seed);
        const Vec3 way = normals[at(seed)];
        for (std::size_t k = 0; k < piece.faces.size(); ++k) {
            for (const int f : beside[at(piece.faces[k])]) {
                if (in[at(f)] >= 0 || (dot(normals[at(f)], way) < least && lengthSquared(normals[at(f)]) > 0.5f)) continue;
                in[at(f)] = id;
                piece.faces.push_back(f);
            }
        }
    }
    // Crumbs join the neighbor that they look most alike.
    if (pieces.size() > 1) {
        for (Piece& p : pieces) {
            if (p.faces.size() > 2) continue;
            for (const int f : p.faces) {
                float best = 0.2f;
                int to = -1;
                for (const int g : beside[at(f)]) {
                    const int other = in[at(g)];
                    if (pieces[at(other)].faces.size() <= 2 || dot(normals[at(f)], normals[at(g)]) < std::max(best, least)) continue;
                    best = dot(normals[at(f)], normals[at(g)]);
                    to = other;
                }
                if (to >= 0) in[at(f)] = to;
            }
        }
        for (Piece& p : pieces) p.faces.clear();
        for (int f = 0; f < static_cast<int>(faces.size()); ++f) pieces[at(in[at(f)])].faces.push_back(f);
        std::erase_if(pieces, [](const Piece& p) { return p.faces.empty(); });
    }
    Jobs::inPieces(pieces.size(), 1, [&](std::size_t i) { layOut(*this, pieces[i]); });

    pack(faces, pieces, margin);
    return static_cast<int>(pieces.size());
}

void PolyMesh::fixPicture(const std::vector<int>& which) {
    for (const int f : which) {
        PolyFace& face = faces[at(f)];
        std::vector<Vec2> uv;
        for (int c = 0; c < static_cast<int>(face.points.size()); ++c) uv.push_back(uvAt(f, c));
        face.uv = std::move(uv);
        face.shift = {};
        face.angle = 0;
        face.repeat = {1, 1};
    }
}

std::vector<std::vector<int>> PolyMesh::pieces() const {
    std::vector<int> top(faces.size());
    std::iota(top.begin(), top.end(), 0);
    const auto find = [&](int f) {
        while (top[at(f)] != f) f = top[at(f)] = top[at(top[at(f)])];
        return f;
    };
    const auto lies = [&](int f, int point) {
        const std::vector<int>& p = faces[at(f)].points;
        return uvAt(f, static_cast<int>(std::find(p.begin(), p.end(), point) - p.begin()));
    };
    const auto same = [](const Vec2& a, const Vec2& b) { return std::fabs(a.x - b.x) < 1e-5f && std::fabs(a.y - b.y) < 1e-5f; };
    for (const auto& [e, there] : edges()) {
        for (std::size_t i = 1; i < there.size(); ++i) {
            if (same(lies(there[0], e.first), lies(there[i], e.first)) && same(lies(there[0], e.second), lies(there[i], e.second))) top[at(find(there[i]))] = find(there[0]);
        }
    }
    std::vector<std::vector<int>> out;
    std::unordered_map<int, std::size_t> index;
    for (int f = 0; f < static_cast<int>(faces.size()); ++f) {
        const auto [it, fresh] = index.emplace(find(f), out.size());
        if (fresh) out.emplace_back();
        out[it->second].push_back(f);
    }
    return out;
}

bool PolyMesh::placePicture(const std::vector<int>& which, const Vec2& around, float angle, const Vec2& scale, const Vec2& by) {
    if (which.empty() || !std::isfinite(angle + scale.x + scale.y + by.x + by.y) || scale.x == 0 || scale.y == 0) return false;
    fixPicture(which);
    const float c = calc::cos(radians(angle)), s = calc::sin(radians(angle));
    for (const int f : which) {
        for (Vec2& uv : faces[at(f)].uv) {
            const Vec2 p{(uv.x - around.x) * scale.x, (uv.y - around.y) * scale.y};
            uv = {around.x + p.x * c - p.y * s + by.x, around.y + p.x * s + p.y * c + by.y};
        }
    }
    return true;
}

Vec2 PolyMesh::grain(int face) const {
    // The largest triangle stands for the face.
    const std::vector<int> t = triangles(face);
    const std::vector<int>& p = faces[at(face)].points;
    float most = 0;
    Vec2 out;
    for (std::size_t i = 0; i + 2 < t.size(); i += 3) {
        const Vec3 &a = points[at(p[at(t[i])])], &b = points[at(p[at(t[i + 1])])], &c = points[at(p[at(t[i + 2])])];
        const float area = length(cross(b - a, c - a));
        if (area <= most) continue;
        most = area;
        const Vec3 x = normalizedOrZero(b - a), y = normalizedOrZero(cross(cross(b - a, c - a), x));
        const float bx = length(b - a), cx = dot(c - a, x), cy = dot(c - a, y);
        const Vec2 u = uvAt(face, t[i]), v = uvAt(face, t[i + 1]), w = uvAt(face, t[i + 2]);
        // What one meter along x and along y is in the picture.
        const Vec2 dx{(v.x - u.x) / bx, (v.y - u.y) / bx};
        const Vec2 dy{(w.x - u.x - dx.x * cx) / cy, (w.y - u.y - dx.y * cx) / cy};
        const float e = dx.x * dx.x + dx.y * dx.y, g = dy.x * dy.x + dy.y * dy.y, h = dx.x * dy.x + dx.y * dy.y;
        const float middle = (e + g) * 0.5f, off = std::sqrt((e - g) * (e - g) * 0.25f + h * h);
        out = {std::sqrt(std::max(middle - off, 0.0f)), std::sqrt(middle + off)};
    }
    return out;
}

int PolyMesh::packPicture(float margin, bool even) {
    if (faces.empty()) return 0;
    std::vector<Piece> laid;
    for (std::vector<int>& group : pieces()) {
        Piece& piece = laid.emplace_back();
        piece.faces = std::move(group);
        Vec2 lo{FLT_MAX, FLT_MAX}, hi{-FLT_MAX, -FLT_MAX};
        double real = 0, flat = 0;
        for (const int f : piece.faces) {
            std::vector<Vec2>& uv = piece.uv.emplace_back();
            for (int c = 0; c < static_cast<int>(faces[at(f)].points.size()); ++c) {
                const Vec2 p = uvAt(f, c);
                uv.push_back({p.x, -p.y});
                lo = {std::min(lo.x, p.x), std::min(lo.y, -p.y)};
                hi = {std::max(hi.x, p.x), std::max(hi.y, -p.y)};
            }
            double twice = 0;
            for (std::size_t i = 0; i < uv.size(); ++i) twice += static_cast<double>(uv[i].x) * uv[(i + 1) % uv.size()].y - static_cast<double>(uv[i].y) * uv[(i + 1) % uv.size()].x;
            flat += std::fabs(twice) * 0.5;
            real += area(f);
        }
        const float grow = even && flat > 1e-20 && real > 0 ? static_cast<float>(std::sqrt(real / flat)) : 1.0f;
        piece.size = {(hi.x - lo.x) * grow, (hi.y - lo.y) * grow};
        for (std::vector<Vec2>& uv : piece.uv) {
            for (Vec2& p : uv) p = {(p.x - lo.x) * grow, (p.y - lo.y) * grow};
        }
    }
    pack(faces, laid, margin);
    return static_cast<int>(laid.size());
}

}  // namespace orange
