#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <set>

#include "engine/geometry/PolyMesh.h"
#include "engine/core/Calc.h"

namespace orange {
namespace {

// Cutting needs more digits than the result has.
struct Exact {
    double x = 0, y = 0, z = 0;
    friend Exact operator+(const Exact& a, const Exact& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
    friend Exact operator-(const Exact& a, const Exact& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
    friend Exact operator*(const Exact& a, double s) { return {a.x * s, a.y * s, a.z * s}; }
};
double inner(const Exact& a, const Exact& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Exact outer(const Exact& a, const Exact& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double size(const Exact& a) { return std::sqrt(inner(a, a)); }
Exact low(const Exact& a, const Exact& b) { return {std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)}; }
Exact high(const Exact& a, const Exact& b) { return {std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)}; }

struct Corner {
    Exact p;
    double u = 0, v = 0;
};

struct Piece {
    std::vector<Corner> corners;  // Convex.
    Exact normal;
    int face = 0;
};

struct Triangle {
    Exact p[3];
    Exact normal;
    Exact lo, hi;
};

}  // namespace

class Combiner {
public:
    Combiner(const PolyMesh& a, const PolyMesh& b) {
        Exact lo{1e300, 1e300, 1e300}, hi = lo * -1;
        for (const PolyMesh* m : {&a, &b}) {
            for (const Vec3& p : m->points) {
                lo = low(lo, {p.x, p.y, p.z});
                hi = high(hi, {p.x, p.y, p.z});
            }
        }
        const Exact far = high(lo * -1, hi);
        scale_ = std::max({far.x, far.y, far.z, 1e-6});
        eps_ = scale_ * 1e-6;
        cut(a, 0);
        cut(b, 1);
    }

    PolyMesh run(const PolyMesh& a, const PolyMesh& b, Combine how, std::string* trouble) {
        split(0);
        split(1);
        PolyMesh out;
        out.smooth = a.smooth;
        std::vector<std::pair<int, int>> source;
        for (int side = 0; side < 2; ++side) {
            const PolyMesh& from = side == 0 ? a : b;
            for (Piece& piece : pieces_[side]) {
                const int where = classify(piece, 1 - side);  // -1 inside, 1 outside, 2 on it and alike, 3 on it and opposite.
                bool keep = false;
                if (how == Combine::Add) keep = where == 1 || (side == 0 && where == 2);
                if (how == Combine::Subtract) keep = side == 0 ? where == 1 || where == 3 : where == -1;
                if (how == Combine::Intersect) keep = where == -1 || (side == 0 && where == 2);
                if (!keep) continue;
                const PolyFace& origin = from.faces[static_cast<std::size_t>(piece.face)];
                PolyFace f = origin;
                f.points.clear();
                f.uv.clear();
                if (how == Combine::Subtract && side == 1) std::reverse(piece.corners.begin(), piece.corners.end());
                for (const Corner& c : piece.corners) {
                    f.points.push_back(static_cast<int>(out.points.size()));
                    out.points.push_back({static_cast<float>(c.p.x), static_cast<float>(c.p.y), static_cast<float>(c.p.z)});
                    if (!origin.uv.empty()) f.uv.push_back({static_cast<float>(c.u), static_cast<float>(c.v)});
                }
                f.slot = f.slot * 2 + side;  // Marks where it came from, until the pieces are together again.
                out.faces.push_back(std::move(f));
                source.emplace_back(side, piece.face);
            }
        }
        // The source of a face, kept through tidy(): in the shift, which is put back later.
        struct Look {
            Vec2 shift;
            int slot;
        };
        std::vector<Look> looks;
        for (std::size_t i = 0; i < out.faces.size(); ++i) {
            looks.push_back({out.faces[i].shift, out.faces[i].slot / 2});
            out.faces[i].slot = static_cast<int>(i);
        }
        out.weld(static_cast<float>(scale_ * 4e-6));
        close(out);
        merge(out, source);
        for (PolyFace& f : out.faces) {
            const Look& look = looks[static_cast<std::size_t>(f.slot)];
            f.slot = look.slot;
        }
        out.tidy();
        if (trouble != nullptr) trouble->clear();
        if (out.faces.empty()) {
            if (trouble != nullptr) *trouble = "nothing is left";
        } else if (!out.closed() || !out.check().empty()) {
            if (trouble != nullptr) *trouble = "the surfaces meet too closely to cut them cleanly. Move one of them a little";
            return {};
        }
        return out;
    }

private:
    void cut(const PolyMesh& m, int side) {
        for (std::size_t f = 0; f < m.faces.size(); ++f) {
            const PolyFace& face = m.faces[f];
            const std::vector<int> t = m.triangles(static_cast<int>(f));
            for (std::size_t i = 0; i + 2 < t.size(); i += 3) {
                Piece piece;
                piece.face = static_cast<int>(f);
                Triangle flat;
                for (std::size_t k = 0; k < 3; ++k) {
                    const Vec3& p = m.points[static_cast<std::size_t>(face.points[static_cast<std::size_t>(t[i + k])])];
                    Corner c;
                    c.p = flat.p[k] = {p.x, p.y, p.z};
                    if (!face.uv.empty()) {
                        c.u = face.uv[static_cast<std::size_t>(t[i + k])].x;
                        c.v = face.uv[static_cast<std::size_t>(t[i + k])].y;
                    }
                    piece.corners.push_back(c);
                }
                const Exact n = outer(flat.p[1] - flat.p[0], flat.p[2] - flat.p[0]);
                const double l = size(n);
                flat.lo = low(low(flat.p[0], flat.p[1]), flat.p[2]);
                flat.hi = high(high(flat.p[0], flat.p[1]), flat.p[2]);
                // Thinner than the tolerance: it has no direction worth the name, and its neighbors cover it.
                if (l <= eps_ * 2 * std::max({size(flat.p[1] - flat.p[0]), size(flat.p[2] - flat.p[1]), size(flat.p[0] - flat.p[2])})) continue;
                flat.normal = piece.normal = n * (1 / l);
                triangles_[side].push_back(flat);
                pieces_[side].push_back(std::move(piece));
            }
        }
    }

    // Along a plane. What lies in front stays in the piece, the rest is returned.
    bool divide(Piece& piece, const Exact& on, const Exact& normal, Piece& back) const {
        std::vector<double> away;
        bool front = false, behind = false;
        for (const Corner& c : piece.corners) {
            const double d = inner(c.p - on, normal);
            away.push_back(std::fabs(d) < eps_ ? 0 : d);
            front = front || away.back() > 0;
            behind = behind || away.back() < 0;
        }
        if (!front || !behind) return false;
        Piece one = piece;
        back = piece;
        one.corners.clear();
        back.corners.clear();
        const std::size_t n = piece.corners.size();
        for (std::size_t i = 0; i < n; ++i) {
            const Corner &c = piece.corners[i], &d = piece.corners[(i + 1) % n];
            const double x = away[i], y = away[(i + 1) % n];
            if (x >= 0) one.corners.push_back(c);
            if (x <= 0) back.corners.push_back(c);
            if (x * y >= 0) continue;
            const double t = x / (x - y);
            const Corner m{c.p * (1 - t) + d.p * t, c.u * (1 - t) + d.u * t, c.v * (1 - t) + d.v * t};
            one.corners.push_back(m);
            back.corners.push_back(m);
        }
        piece = std::move(one);
        return true;
    }

    void bounds(const Piece& piece, Exact& lo, Exact& hi) const {
        lo = hi = piece.corners[0].p;
        for (const Corner& c : piece.corners) {
            lo = low(lo, c.p);
            hi = high(hi, c.p);
        }
    }

    bool apart(const Exact& lo, const Exact& hi, const Triangle& t) const {
        return lo.x > t.hi.x + eps_ || hi.x < t.lo.x - eps_ || lo.y > t.hi.y + eps_ || hi.y < t.lo.y - eps_ || lo.z > t.hi.z + eps_ || hi.z < t.lo.z - eps_;
    }

    // Until no piece passes through the surface of the other mesh.
    void split(int side) {
        std::vector<Piece> done;
        std::vector<Piece> todo;
        for (const Piece& whole : pieces_[side]) {
            todo.assign(1, whole);
            Exact lo, hi;
            bounds(whole, lo, hi);
            for (const Triangle& t : triangles_[1 - side]) {
                if (apart(lo, hi, t)) continue;
                const std::size_t count = todo.size();
                for (std::size_t i = 0; i < count; ++i) {
                    Exact l, h;
                    bounds(todo[i], l, h);
                    if (apart(l, h, t)) continue;
                    Piece back;
                    bool flat = true;
                    for (const Corner& c : todo[i].corners) flat = flat && std::fabs(inner(c.p - t.p[0], t.normal)) < eps_;
                    if (!flat) {
                        if (touches(todo[i], t) && divide(todo[i], t.p[0], t.normal, back)) todo.push_back(std::move(back));
                        continue;
                    }
                    // In the same plane: cut out what lies on the triangle.
                    if (!overlaps(todo[i], t)) continue;
                    for (int k = 0; k < 3; ++k) {
                        const Exact along = t.p[(k + 1) % 3] - t.p[k];
                        const Exact in = outer(t.normal, along);
                        if (divide(todo[i], t.p[k], in * (1 / size(in)), back)) todo.push_back(std::move(back));
                    }
                }
            }
            done.insert(done.end(), std::make_move_iterator(todo.begin()), std::make_move_iterator(todo.end()));
        }
        pieces_[side] = std::move(done);
    }

    // Two flat shapes meet only where the line that both planes share runs through both of them.
    bool touches(const Piece& piece, const Triangle& t) const {
        const Exact way = outer(piece.normal, t.normal);
        const double l = size(way);
        if (l < 1e-12) return false;
        const auto range = [&](const auto& points, std::size_t n, const Exact& on, const Exact& normal, double& from, double& to) {
            from = 1e300;
            to = -1e300;
            for (std::size_t i = 0; i < n; ++i) {
                const Exact p = points(i), q = points((i + 1) % n);
                const double a = inner(p - on, normal), b = inner(q - on, normal);
                const auto add = [&](const Exact& x) {
                    from = std::min(from, inner(x, way) / l);
                    to = std::max(to, inner(x, way) / l);
                };
                if (std::fabs(a) < eps_) add(p);
                else if (std::fabs(b) >= eps_ && a * b < 0) add(p + (q - p) * (a / (a - b)));
            }
            return from <= to;
        };
        double a, b, c, d;
        if (!range([&](std::size_t i) { return piece.corners[i].p; }, piece.corners.size(), t.p[0], t.normal, a, b)) return false;
        if (!range([&](std::size_t i) { return t.p[i]; }, 3, piece.corners[0].p, piece.normal, c, d)) return false;
        return std::min(b, d) - std::max(a, c) > eps_;
    }

    bool overlaps(const Piece& piece, const Triangle& t) const {
        // An edge of either one with the other one outside of it keeps them apart.
        for (int k = 0; k < 3; ++k) {
            const Exact in = outer(t.normal, t.p[(k + 1) % 3] - t.p[k]);
            const double l = size(in);
            if (std::all_of(piece.corners.begin(), piece.corners.end(), [&](const Corner& c) { return inner(c.p - t.p[k], in) < eps_ * l; })) return false;
        }
        const std::size_t n = piece.corners.size();
        for (std::size_t k = 0; k < n; ++k) {
            const Exact in = outer(piece.normal, piece.corners[(k + 1) % n].p - piece.corners[k].p);
            const double l = size(in);
            if (l > 0 && std::all_of(std::begin(t.p), std::end(t.p), [&](const Exact& p) { return inner(p - piece.corners[k].p, in) < eps_ * l; })) return false;
        }
        return true;
    }

    int classify(const Piece& piece, int other) const {
        // By area, so that a sliver is judged by a place that is really on it.
        Exact c{};
        double whole = 0;
        for (std::size_t i = 1; i + 1 < piece.corners.size(); ++i) {
            const double a = size(outer(piece.corners[i].p - piece.corners[0].p, piece.corners[i + 1].p - piece.corners[0].p)) + 1e-300;
            c = c + (piece.corners[0].p + piece.corners[i].p + piece.corners[i + 1].p) * (a / 3);
            whole += a;
        }
        c = c * (1 / whole);
        double turns = 0;
        for (const Triangle& t : triangles_[other]) {
            const Exact a = t.p[0] - c, b = t.p[1] - c, d = t.p[2] - c;
            if (std::fabs(inner(a, t.normal)) < eps_ * 2 && std::fabs(inner(t.normal, piece.normal)) > 0.999) {
                bool on = true;
                for (int k = 0; k < 3; ++k) {
                    const Exact in = outer(t.normal, t.p[(k + 1) % 3] - t.p[k]);
                    on = on && inner(c - t.p[k], in) >= -eps_ * size(in);
                }
                if (on) return inner(t.normal, piece.normal) > 0 ? 2 : 3;
            }
            const double la = size(a), lb = size(b), ld = size(d);
            turns += 2 * calc::atan2(inner(a, outer(b, d)), la * lb * ld + inner(a, b) * ld + inner(b, d) * la + inner(d, a) * lb);
        }
        return std::fabs(turns) > 2 * std::numbers::pi ? -1 : 1;
    }

    // Pieces of one side can have a corner on an edge of the other. Both get it.
    void close(PolyMesh& m) const {
        for (int round = 0; round < 8; ++round) {
            std::set<std::pair<int, int>> steps;
            for (const PolyFace& f : m.faces) {
                for (std::size_t i = 0; i < f.points.size(); ++i) steps.emplace(f.points[i], f.points[(i + 1) % f.points.size()]);
            }
            std::set<int> loose;
            for (const auto& [a, b] : steps) {
                if (steps.count({b, a}) == 0) loose.insert({a, b});
            }
            if (loose.empty()) return;
            bool any = false;
            const auto reach = static_cast<float>(scale_ * 5e-6);
            for (PolyFace& f : m.faces) {
                for (std::size_t i = 0; i < f.points.size(); ++i) {
                    const int a = f.points[i], b = f.points[(i + 1) % f.points.size()];
                    if (steps.count({b, a}) != 0) continue;
                    const Vec3 p = m.points[static_cast<std::size_t>(a)], way = m.points[static_cast<std::size_t>(b)] - p;
                    const float long2 = lengthSquared(way);
                    std::vector<std::pair<float, int>> on;
                    for (const int q : loose) {
                        if (std::find(f.points.begin(), f.points.end(), q) != f.points.end()) continue;
                        const Vec3 d = m.points[static_cast<std::size_t>(q)] - p;
                        const float t = dot(d, way) / long2;
                        if (t > 0 && t < 1 && lengthSquared(d - way * t) < reach * reach) on.emplace_back(t, q);
                    }
                    std::sort(on.begin(), on.end());
                    const bool own = f.uv.size() == f.points.size();
                    const Vec2 ua = own ? f.uv[i] : Vec2{}, ub = own ? f.uv[(i + 1) % f.points.size()] : Vec2{};
                    for (const auto& [t, q] : on) {
                        ++i;
                        f.points.insert(f.points.begin() + static_cast<std::ptrdiff_t>(i), q);
                        if (own) f.uv.insert(f.uv.begin() + static_cast<std::ptrdiff_t>(i), Vec2{ua.x + (ub.x - ua.x) * t, ua.y + (ub.y - ua.y) * t});
                        any = true;
                    }
                }
            }
            if (!any) return;
        }
    }

    // Puts the pieces of a face together again, as far as that gives a face without a hole.
    void merge(PolyMesh& m, const std::vector<std::pair<int, int>>& source) const {
        std::map<std::pair<int, int>, std::vector<int>> groups;
        for (std::size_t f = 0; f < m.faces.size(); ++f) groups[source[static_cast<std::size_t>(m.faces[f].slot)]].push_back(static_cast<int>(f));
        for (const auto& [from, group] : groups) m.uniteAll(group);
        std::vector<int> all(m.points.size());
        for (std::size_t i = 0; i < all.size(); ++i) all[i] = static_cast<int>(i);
        m.straighten(all);
    }

    double scale_ = 1;
    double eps_ = 1e-6;
    std::vector<Triangle> triangles_[2];
    std::vector<Piece> pieces_[2];
};

PolyMesh combine(const PolyMesh& a, const PolyMesh& b, Combine how, std::string* trouble) {
    if (!a.closed() || !b.closed()) {
        if (trouble != nullptr) *trouble = "both have to be closed, without holes in their surface";
        return {};
    }
    return Combiner(a, b).run(a, b, how, trouble);
}

}  // namespace orange
