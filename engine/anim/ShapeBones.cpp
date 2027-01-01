// Bones of shapes that are modeled in the editor: where they are, which skin they hold, and how they move.
#include "engine/anim/ShapeBones.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <map>
#include <numeric>
#include <set>

#include "engine/anim/Animation.h"
#include "engine/core/Jobs.h"
#include "engine/geometry/PolyMesh.h"

namespace orange {
namespace {

constexpr float kLongest = 600;  // Seconds of a clip.
constexpr float kSameTime = 1e-3f;

std::size_t at(int i) { return static_cast<std::size_t>(i); }
bool same(const Vec3& a, const Vec3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
bool same(const BonePose& a, const BonePose& b) { return std::memcmp(&a, &b, sizeof a) == 0; }
float& part(Vec3& v, int axis) { return axis == 0 ? v.x : (axis == 1 ? v.y : v.z); }

Vec3 flip(Vec3 v, int axis) {
    part(v, axis) = -part(v, axis);
    return v;
}

// The turn that looks like this one in a mirror.
Quat flip(const Quat& q, int axis) { return Quat{axis == 0 ? q.x : -q.x, axis == 1 ? q.y : -q.y, axis == 2 ? q.z : -q.z, q.w}; }

// y along the bone. The other two axes do not jump when it swings forward and back or to the side.
Quat turnOf(const ShapeBones::Bone& b) {
    const Vec3 y = normalizedOrZero(b.to - b.from);
    if (lengthSquared(y) < 0.5f) return {};
    const Vec3 x = normalizedOrZero(cross(y, std::fabs(y.z) > 0.7f ? Vec3{0, 1, 0} : Vec3{0, 0, 1}));
    const Vec3 z = cross(x, y);
    Mat4 m = composeTransform({}, {}, {1, 1, 1});
    for (int i = 0; i < 3; ++i) {
        m.m[0][i] = (&x.x)[i];
        m.m[1][i] = (&y.x)[i];
        m.m[2][i] = (&z.x)[i];
    }
    Vec3 p, s;
    Quat q;
    decomposeTransform(m, p, q, s);
    return normalized(q * axisAngle({0, 1, 0}, radians(b.roll)));
}

Vec3 nearestOnBone(const ShapeBones::Bone& b, const Vec3& p) {
    const Vec3 d = b.to - b.from;
    return b.from + d * std::clamp(dot(p - b.from, d) / std::max(lengthSquared(d), 1e-20f), 0.0f, 1.0f);
}

// Triangles in boxes in boxes.
class Tree {
public:
    explicit Tree(const PolyMesh& mesh) : points_(mesh.points) {
        for (int f = 0; f < static_cast<int>(mesh.faces.size()); ++f) {
            const std::vector<int> t = mesh.triangles(f);
            const std::vector<int>& p = mesh.faces[at(f)].points;
            for (std::size_t i = 0; i + 2 < t.size(); i += 3) triangles_.push_back({p[at(t[i])], p[at(t[i + 1])], p[at(t[i + 2])]});
        }
        if (!triangles_.empty()) split(0, triangles_.size());
    }
    bool empty() const { return triangles_.empty(); }

    // Something between the two, other than what has this point.
    bool blocked(const Vec3& a, const Vec3& b, int except) const {
        if (empty()) return false;
        const Vec3 way = b - a;
        std::vector<int> stack{0};
        while (!stack.empty()) {
            const Box& box = boxes_[at(stack.back())];
            stack.pop_back();
            float from = 0, to = 1;
            for (int k = 0; k < 3; ++k) {
                const float o = (&a.x)[k], d = (&way.x)[k], lo = (&box.lo.x)[k], hi = (&box.hi.x)[k];
                if (std::fabs(d) < 1e-12f) {
                    if (o < lo || o > hi) from = 2;
                    continue;
                }
                const float x = (lo - o) / d, y = (hi - o) / d;
                from = std::max(from, std::min(x, y));
                to = std::min(to, std::max(x, y));
            }
            if (from > to) continue;
            if (box.count == 0) {
                stack.push_back(box.first);
                stack.push_back(box.other);
                continue;
            }
            for (int i = box.first; i < box.first + box.count; ++i) {
                const std::array<int, 3>& t = triangles_[at(i)];
                if (t[0] == except || t[1] == except || t[2] == except) continue;
                const Vec3 &p = points_[at(t[0])], e1 = points_[at(t[1])] - p, e2 = points_[at(t[2])] - p;
                const Vec3 h = cross(way, e2);
                const float det = dot(e1, h);
                if (std::fabs(det) < 1e-20f) continue;
                const Vec3 s = a - p;
                const float u = dot(s, h) / det;
                const Vec3 q = cross(s, e1);
                const float v = dot(way, q) / det, w = dot(e2, q) / det;
                if (u >= 0 && v >= 0 && u + v <= 1 && w > 1e-4f && w < 0.9999f) return true;
            }
        }
        return false;
    }

    // The nearest place on the surface: a triangle and the shares of its corners. Returns the distance.
    float nearest(const Vec3& p, std::array<int, 3>& corners, std::array<float, 3>& shares) const {
        float best = FLT_MAX;
        if (empty()) return best;
        const auto away = [&](const Box& b) { return lengthSquared(maxVec(maxVec(b.lo - p, p - b.hi), Vec3{})); };
        std::vector<std::pair<float, int>> stack{{away(boxes_[0]), 0}};
        while (!stack.empty()) {
            const auto [far, id] = stack.back();
            stack.pop_back();
            if (far >= best) continue;
            const Box& box = boxes_[at(id)];
            if (box.count == 0) {
                const std::pair<float, int> a{away(boxes_[at(box.first)]), box.first}, b{away(boxes_[at(box.other)]), box.other};
                stack.push_back(a.first < b.first ? b : a);
                stack.push_back(a.first < b.first ? a : b);
                continue;
            }
            for (int i = box.first; i < box.first + box.count; ++i) {
                std::array<float, 3> s{};
                const float d = onTriangle(p, triangles_[at(i)], s);
                if (d >= best) continue;
                best = d;
                corners = triangles_[at(i)];
                shares = s;
            }
        }
        return std::sqrt(best);
    }

private:
    struct Box {
        Vec3 lo, hi;
        int first = 0, count = 0, other = 0;  // Triangles, or without a count two boxes.
    };

    float onTriangle(const Vec3& p, const std::array<int, 3>& t, std::array<float, 3>& s) const {
        const Vec3 &a = points_[at(t[0])], &b = points_[at(t[1])], &c = points_[at(t[2])];
        const Vec3 u = b - a, v = c - a, w = p - a;
        const float uu = dot(u, u), uv = dot(u, v), vv = dot(v, v), wu = dot(w, u), wv = dot(w, v);
        const float det = uu * vv - uv * uv;
        if (det > 1e-20f) {
            const float y = (wu * vv - wv * uv) / det, z = (wv * uu - wu * uv) / det;
            if (y >= 0 && z >= 0 && y + z <= 1) {
                s = {1 - y - z, y, z};
                return lengthSquared(w - u * y - v * z);
            }
        }
        float best = FLT_MAX;
        for (std::size_t i = 0; i < 3; ++i) {
            const std::size_t j = (i + 1) % 3;
            const Vec3 &m = points_[at(t[i])], d = points_[at(t[j])] - m;
            const float k = std::clamp(dot(p - m, d) / std::max(lengthSquared(d), 1e-20f), 0.0f, 1.0f);
            const float far = lengthSquared(p - m - d * k);
            if (far >= best) continue;
            best = far;
            s = {};
            s[i] = 1 - k;
            s[j] = k;
        }
        return best;
    }

    int split(std::size_t from, std::size_t to) {
        const int id = static_cast<int>(boxes_.size());
        Box box{{FLT_MAX, FLT_MAX, FLT_MAX}, {-FLT_MAX, -FLT_MAX, -FLT_MAX}};
        for (std::size_t i = from; i < to; ++i) {
            for (const int p : triangles_[i]) {
                box.lo = minVec(box.lo, points_[at(p)]);
                box.hi = maxVec(box.hi, points_[at(p)]);
            }
        }
        boxes_.push_back(box);
        if (to - from <= 4) {
            boxes_[at(id)].first = static_cast<int>(from);
            boxes_[at(id)].count = static_cast<int>(to - from);
            return id;
        }
        const Vec3 size = box.hi - box.lo;
        const int axis = size.x > size.y ? (size.x > size.z ? 0 : 2) : (size.y > size.z ? 1 : 2);
        const auto middle = [&](const std::array<int, 3>& t) { return (&points_[at(t[0])].x)[axis] + (&points_[at(t[1])].x)[axis] + (&points_[at(t[2])].x)[axis]; };
        const std::size_t half = (from + to) / 2;
        std::nth_element(triangles_.begin() + static_cast<std::ptrdiff_t>(from), triangles_.begin() + static_cast<std::ptrdiff_t>(half), triangles_.begin() + static_cast<std::ptrdiff_t>(to),
                         [&](const auto& a, const auto& b) { return middle(a) < middle(b); });
        const int first = split(from, half);
        const int other = split(half, to);
        boxes_[at(id)].first = first;
        boxes_[at(id)].other = other;
        return id;
    }

    const std::vector<Vec3>& points_;
    std::vector<std::array<int, 3>> triangles_;
    std::vector<Box> boxes_;
};

// Adds up shares of any number of bones, and keeps the four largest.
struct Mix {
    std::vector<std::pair<int, float>> all;
    void add(int bone, float share) {
        if (share <= 0) return;
        for (auto& [b, s] : all) {
            if (b != bone) continue;
            s += share;
            return;
        }
        all.emplace_back(bone, share);
    }
    void add(const PolyWeights& w, float much) {
        for (std::size_t k = 0; k < 4; ++k) add(w.bone[k], w.share[k] * much);
    }
    PolyWeights done(float least = 0.01f) {
        std::stable_sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        float sum = 0;
        for (const auto& [b, s] : all) sum += s;
        PolyWeights out;
        float kept = 0;
        for (std::size_t k = 0; k < std::min<std::size_t>(all.size(), 4); ++k) {
            if (all[k].second < sum * least) break;
            out.bone[k] = static_cast<std::uint16_t>(all[k].first);
            out.share[k] = all[k].second;
            kept += all[k].second;
        }
        for (float& s : out.share) s = kept > 0 ? s / kept : 0;
        return out;
    }
};

}  // namespace

float PolyWeights::of(int which) const {
    for (std::size_t k = 0; k < 4; ++k) {
        if (bone[k] == which && share[k] > 0) return share[k];
    }
    return 0;
}

bool ShapeBones::Bone::operator==(const Bone& o) const { return name == o.name && parent == o.parent && same(from, o.from) && same(to, o.to) && roll == o.roll && holds == o.holds; }

ShapeBones::Track* ShapeBones::Clip::track(int bone) {
    const auto it = std::find_if(tracks.begin(), tracks.end(), [&](const Track& t) { return t.bone == bone; });
    return it != tracks.end() ? &*it : nullptr;
}

const ShapeBones::Track* ShapeBones::Clip::track(int bone) const { return const_cast<Clip*>(this)->track(bone); }

bool ShapeBones::sameAs(const ShapeBones& o) const {
    const auto keys = [](const Key& a, const Key& b) { return a.time == b.time && same(a.pose, b.pose); };
    const auto tracks = [&](const Track& a, const Track& b) { return a.bone == b.bone && std::equal(a.keys.begin(), a.keys.end(), b.keys.begin(), b.keys.end(), keys); };
    const auto clip = [&](const Clip& a, const Clip& b) {
        return a.name == b.name && a.length == b.length && a.loop == b.loop && a.smooth == b.smooth && std::equal(a.tracks.begin(), a.tracks.end(), b.tracks.begin(), b.tracks.end(), tracks);
    };
    return bones == o.bones && std::equal(clips.begin(), clips.end(), o.clips.begin(), o.clips.end(), clip);
}

// ---- Where bones are ------------------------------------------------------------------------------------

int ShapeBones::find(const std::string& name) const {
    for (std::size_t i = 0; i < bones.size(); ++i) {
        if (bones[i].name == name) return static_cast<int>(i);
    }
    return -1;
}

std::string ShapeBones::freeName(const std::string& wish) const {
    std::string name = wish.empty() ? "Bone" : wish;
    const std::size_t end = name.find_last_not_of("0123456789");
    const std::string stem = end == std::string::npos ? "Bone" : name.substr(0, end + 1);
    for (int i = 2; find(name) >= 0; ++i) name = stem + std::to_string(i);
    return name;
}

Mat4 ShapeBones::rest(int bone) const { return composeTransform(bones[at(bone)].from, turnOf(bones[at(bone)]), {1, 1, 1}); }

void ShapeBones::place(const Pose& pose, std::vector<Mat4>& out) const {
    out.resize(bones.size());
    std::vector<Mat4> still(bones.size());
    for (std::size_t i = 0; i < bones.size(); ++i) {
        still[i] = rest(static_cast<int>(i));
        const int p = bones[i].parent;
        Mat4 m = p >= 0 ? out[at(p)] * (inverse(still[at(p)]) * still[i]) : still[i];
        if (i < pose.size()) m = m * composeTransform(pose[i].position, pose[i].rotation, pose[i].scale);
        out[i] = m;
    }
}

bool ShapeBones::below(int bone, int top) const {
    while (bone >= 0 && bone != top) bone = bones[at(bone)].parent;
    return bone >= 0;
}

std::vector<int> ShapeBones::childrenOf(int bone) const {
    std::vector<int> out;
    for (std::size_t i = 0; i < bones.size(); ++i) {
        if (bones[i].parent == bone) out.push_back(static_cast<int>(i));
    }
    return out;
}

std::string ShapeBones::otherSide(const std::string& name) {
    static const std::pair<const char*, const char*> words[] = {{"Left", "Right"}, {"left", "right"}, {"LEFT", "RIGHT"}};
    for (const auto& [l, r] : words) {
        if (const std::size_t i = name.find(l); i != std::string::npos) return name.substr(0, i) + r + name.substr(i + std::strlen(l));
        if (const std::size_t i = name.find(r); i != std::string::npos) return name.substr(0, i) + l + name.substr(i + std::strlen(r));
    }
    // .L, _l, -R, also with a number behind it.
    for (std::size_t i = 1; i < name.size(); ++i) {
        const char before = name[i - 1], c = name[i];
        if ((before != '.' && before != '_' && before != '-') || (c != 'L' && c != 'l' && c != 'R' && c != 'r')) continue;
        if (i + 1 < name.size() && name[i + 1] != '.' && name[i + 1] != '_' && name[i + 1] != '-') continue;
        std::string out = name;
        out[i] = c == 'L' ? 'R' : (c == 'l' ? 'r' : (c == 'R' ? 'L' : 'l'));
        return out;
    }
    return {};
}

int ShapeBones::mirrorOf(int bone) const {
    const std::string other = otherSide(bones[at(bone)].name);
    return other.empty() ? bone : find(other);
}

// ---- Changing them --------------------------------------------------------------------------------------

int ShapeBones::add(const std::string& name, int parent, const Vec3& from, const Vec3& to) {
    if (static_cast<int>(bones.size()) >= kMost || lengthSquared(to - from) < 1e-12f) return -1;
    Bone b;
    b.name = freeName(name);
    b.parent = parent;
    b.from = from;
    b.to = to;
    bones.push_back(std::move(b));
    return static_cast<int>(bones.size()) - 1;
}

void ShapeBones::moveEnd(int bone, bool end, const Vec3& to) {
    const Vec3 was = end ? bones[at(bone)].to : bones[at(bone)].from;
    const int joint = end ? bone : bones[at(bone)].parent;  // The bone whose end it is.
    const auto there = [&](const Vec3& p) { return lengthSquared(p - was) < 1e-10f; };
    std::vector<Bone> now = bones;
    for (std::size_t i = 0; i < now.size(); ++i) {
        const bool me = static_cast<int>(i) == bone;
        if (me) (end ? now[i].to : now[i].from) = to;
        else if (static_cast<int>(i) == joint && there(now[i].to)) now[i].to = to;
        else if (joint >= 0 && now[i].parent == joint && there(now[i].from)) now[i].from = to;
    }
    // None may end up without a length.
    for (const Bone& b : now) {
        if (lengthSquared(b.to - b.from) < 1e-12f) return;
    }
    bones = std::move(now);
}

void ShapeBones::tidy(PolyMesh* mesh) {
    std::vector<int> order;
    const auto visit = [&](auto&& self, int b) -> void {
        order.push_back(b);
        for (const int c : childrenOf(b)) self(self, c);
    };
    for (const int top : childrenOf(-1)) visit(visit, top);
    std::vector<int> to(bones.size(), 0);
    std::vector<Bone> sorted;
    for (const int b : order) {
        to[at(b)] = static_cast<int>(sorted.size());
        sorted.push_back(bones[at(b)]);
        if (sorted.back().parent >= 0) sorted.back().parent = to[at(sorted.back().parent)];
    }
    bones = std::move(sorted);
    for (Clip& c : clips) {
        for (Track& t : c.tracks) t.bone = to[at(t.bone)];
    }
    if (mesh == nullptr) return;
    for (PolyWeights& w : mesh->weights) {
        for (std::size_t k = 0; k < 4; ++k) w.bone[k] = w.share[k] > 0 ? static_cast<std::uint16_t>(to[w.bone[k]]) : 0;
    }
}

bool ShapeBones::remove(int bone, PolyMesh& mesh) {
    if (bone < 0 || bone >= static_cast<int>(bones.size())) return false;
    const int parent = bones[at(bone)].parent;
    const std::vector<int> children = childrenOf(bone);
    const int heir = parent >= 0 ? parent : (!children.empty() ? children[0] : (bones.size() > 1 ? (bone == 0 ? 1 : 0) : -1));
    const auto after = [&](int b) { return b > bone ? b - 1 : b; };
    for (PolyWeights& w : mesh.weights) {
        Mix mix;
        for (std::size_t k = 0; k < 4; ++k) {
            const int to = w.bone[k] == bone ? heir : w.bone[k];
            if (w.share[k] > 0 && to >= 0) mix.add(after(to), w.share[k]);
        }
        w = mix.done(0);
    }
    for (Clip& c : clips) {
        std::erase_if(c.tracks, [&](const Track& t) { return t.bone == bone; });
        for (Track& t : c.tracks) t.bone = after(t.bone);
    }
    for (Bone& b : bones) {
        if (b.parent == bone) b.parent = parent;
        if (b.parent > bone) --b.parent;
    }
    bones.erase(bones.begin() + bone);
    if (bones.empty()) {
        clips.clear();
        mesh.weights.clear();
    } else {
        tidy(&mesh);
    }
    return true;
}

bool ShapeBones::split(int bone, int parts, PolyMesh& mesh) {
    if (bone < 0 || bone >= static_cast<int>(bones.size()) || parts < 2 || static_cast<int>(bones.size()) + parts > kMost) return false;
    const Bone whole = bones[at(bone)];
    const auto along = [&](int i) { return i == parts ? whole.to : whole.from + (whole.to - whole.from) * (static_cast<float>(i) / static_cast<float>(parts)); };
    std::vector<int> chain{bone};
    bones[at(bone)].to = along(1);
    for (int i = 1; i < parts; ++i) {
        const int id = add(whole.name, chain.back(), along(i), along(i + 1));
        if (id < 0) return false;
        bones[at(id)].roll = whole.roll;
        bones[at(id)].holds = whole.holds;
        chain.push_back(id);
    }
    for (std::size_t i = 0; i < bones.size(); ++i) {
        if (bones[i].parent == bone && static_cast<int>(i) != chain[1]) bones[i].parent = chain.back();
    }
    // The skin goes over from one to the next around the middle of each.
    if (mesh.weights.size() == mesh.points.size()) {
        const Vec3 d = whole.to - whole.from;
        for (std::size_t p = 0; p < mesh.points.size(); ++p) {
            const float had = mesh.weights[p].of(bone);
            if (had <= 0) continue;
            const float t = std::clamp(dot(mesh.points[p] - whole.from, d) / lengthSquared(d) * static_cast<float>(parts) - 0.5f, 0.0f, static_cast<float>(parts - 1));
            const std::size_t i = std::min(static_cast<std::size_t>(t), chain.size() - 2);
            const float k = t - static_cast<float>(i);
            Mix mix;
            for (std::size_t n = 0; n < 4; ++n) {
                if (mesh.weights[p].bone[n] != bone) mix.add(mesh.weights[p].bone[n], mesh.weights[p].share[n]);
            }
            mix.add(chain[i], had * (1 - k));
            mix.add(chain[i + 1], had * k);
            mesh.weights[p] = mix.done();
        }
    }
    tidy(&mesh);
    return true;
}

bool ShapeBones::setParent(int bone, int parent, PolyMesh& mesh) {
    if (bone < 0 || bones[at(bone)].parent == parent || (parent >= 0 && below(parent, bone))) return false;
    bones[at(bone)].parent = parent;
    tidy(&mesh);
    return true;
}

int ShapeBones::mirror(int axis) {
    float size = 0;
    for (const Bone& b : bones) size = std::max({size, length(b.from), length(b.to)});
    int made = 0;
    const std::size_t count = bones.size();
    std::vector<int> other(count, -1);
    for (std::size_t i = 0; i < count; ++i) {
        Vec3 middle = (bones[i].from + bones[i].to) * 0.5f;
        if (std::fabs(part(middle, axis)) < size * 1e-3f) {
            other[i] = static_cast<int>(i);  // In the middle: one for both sides.
            continue;
        }
        if (otherSide(bones[i].name).empty()) bones[i].name = freeName(bones[i].name + (part(middle, axis) < 0 ? ".L" : ".R"));
        const int there = find(otherSide(bones[i].name));
        if (there >= 0 && there < static_cast<int>(i)) {
            other[i] = there;  // Done already, from the other one.
            continue;
        }
        Bone b = bones[i];
        b.name = otherSide(b.name);
        b.from = flip(b.from, axis);
        b.to = flip(b.to, axis);
        b.roll = -b.roll;
        b.parent = b.parent >= 0 && other[at(b.parent)] >= 0 ? other[at(b.parent)] : b.parent;
        if (there >= 0) {
            b.parent = bones[at(there)].parent;
            bones[at(there)] = b;
            other[i] = there;
        } else {
            if (static_cast<int>(bones.size()) >= kMost) break;
            other[i] = static_cast<int>(bones.size());
            bones.push_back(b);
        }
        ++made;
    }
    return made;
}

void ShapeBones::transform(const Mat4& by) {
    for (Bone& b : bones) {
        b.from = transformPoint(by, b.from);
        b.to = transformPoint(by, b.to);
    }
}

ShapeBones ShapeBones::human(const Vec3& lo, const Vec3& hi) {
    ShapeBones s;
    const float h = std::max(hi.y - lo.y, 1e-3f), half = std::max((hi.x - lo.x) * 0.5f, h * 0.05f);
    const Vec3 c{(lo.x + hi.x) * 0.5f, lo.y, (lo.z + hi.z) * 0.5f};
    const auto p = [&](float x, float y, float z = 0) { return Vec3{c.x + x * h, c.y + y * h, c.z + z * h}; };
    const int hips = s.add("Hips", -1, p(0, 0.53f), p(0, 0.59f));
    const int spine = s.add("Spine", hips, p(0, 0.59f), p(0, 0.68f, 0.005f));
    const int chest = s.add("Chest", spine, p(0, 0.68f, 0.005f), p(0, 0.82f));
    const int neck = s.add("Neck", chest, p(0, 0.82f), p(0, 0.87f));
    s.add("Head", neck, p(0, 0.87f), p(0, 1.0f));
    const float wide = half / h;
    const bool stretched = wide > 0.3f;  // Arms to the sides, or hanging.
    for (const float side : {-1.0f, 1.0f}) {
        const std::string name = side < 0 ? "Left" : "Right";
        const float x = std::min(0.1f, wide * 0.6f);
        const int shoulder = s.add(name + "Shoulder", chest, p(side * 0.02f, 0.8f), p(side * x, 0.8f));
        Vec3 elbow, wrist, tip;
        const float end = wide * 0.98f;
        if (stretched) {
            elbow = p(side * (x + (end - x) * 0.42f), 0.8f, 0.008f);  // Bent a little, so that it is known which way it bends.
            wrist = p(side * (x + (end - x) * 0.8f), 0.8f);
            tip = p(side * end, 0.8f);
        } else {
            const float out = std::max(end - 0.03f, x);
            elbow = p(side * (x + (out - x) * 0.5f), 0.63f, 0.008f);
            wrist = p(side * out, 0.48f);
            tip = p(side * out, 0.39f);
        }
        const int upper = s.add(name + "UpperArm", shoulder, p(side * x, 0.8f), elbow);
        const int lower = s.add(name + "LowerArm", upper, elbow, wrist);
        s.add(name + "Hand", lower, wrist, tip);
    }
    for (const float side : {-1.0f, 1.0f}) {
        const std::string name = side < 0 ? "Left" : "Right";
        const float x = std::min(0.055f, wide * 0.45f);
        const int upper = s.add(name + "UpperLeg", hips, p(side * x, 0.52f), p(side * x, 0.28f, -0.01f));
        const int lower = s.add(name + "LowerLeg", upper, p(side * x, 0.28f, -0.01f), p(side * x, 0.045f));
        const int foot = s.add(name + "Foot", lower, p(side * x, 0.045f), p(side * x, 0.015f, -0.07f));
        s.add(name + "Toes", foot, p(side * x, 0.015f, -0.07f), p(side * x, 0.012f, -0.105f));
    }
    s.tidy(nullptr);
    return s;
}

// ---- Skin -----------------------------------------------------------------------------------------------

bool ShapeBones::share(PolyMesh& mesh) const {
    const std::size_t n = mesh.points.size();
    std::vector<int> holding;
    for (std::size_t i = 0; i < bones.size(); ++i) {
        if (bones[i].holds) holding.push_back(static_cast<int>(i));
    }
    if (holding.empty() || n == 0) return false;
    const Tree tree(mesh);
    // How well warmth goes along each edge, and how much skin belongs to each point.
    std::map<PolyEdge, double> links;
    std::vector<double> room(n, 0);
    std::vector<Vec3> out(n);
    for (int f = 0; f < static_cast<int>(mesh.faces.size()); ++f) {
        const std::vector<int> t = mesh.triangles(f);
        const std::vector<int>& p = mesh.faces[at(f)].points;
        const Vec3 normal = mesh.normal(f);
        for (std::size_t i = 0; i + 2 < t.size(); i += 3) {
            const int v[3] = {p[at(t[i])], p[at(t[i + 1])], p[at(t[i + 2])]};
            const double area = 0.5 * static_cast<double>(length(cross(mesh.points[at(v[1])] - mesh.points[at(v[0])], mesh.points[at(v[2])] - mesh.points[at(v[0])])));
            for (int k = 0; k < 3; ++k) {
                const Vec3 a = mesh.points[at(v[(k + 1) % 3])] - mesh.points[at(v[k])], b = mesh.points[at(v[(k + 2) % 3])] - mesh.points[at(v[k])];
                const double sine = static_cast<double>(length(cross(a, b)));
                links[PolyMesh::edge(v[(k + 1) % 3], v[(k + 2) % 3])] += sine > 1e-20 ? 0.5 * static_cast<double>(dot(a, b)) / sine : 0.0;
                room[at(v[k])] += area / 3;
                out[at(v[k])] += normal * static_cast<float>(area);
            }
        }
    }
    struct Link {
        int to;
        double much;
    };
    std::vector<std::vector<Link>> beside(n);
    for (const auto& [e, w] : links) {
        const double much = std::max(w, 1e-3);  // Flat triangles would otherwise carry warmth backwards.
        beside[at(e.first)].push_back({e.second, much});
        beside[at(e.second)].push_back({e.first, much});
    }
    // Each point is warmed by the nearest bone that it sees from inside, the more so the nearer it is.
    std::vector<int> source(n, -1);
    std::vector<double> heat(n, 0);
    const auto warm = [&](std::size_t i, bool sight) {
        float best = FLT_MAX;
        const Vec3 normal = normalizedOrZero(out[i]);
        std::vector<std::pair<float, int>> order;
        for (const int b : holding) order.emplace_back(length(nearestOnBone(bones[at(b)], mesh.points[i]) - mesh.points[i]), b);
        std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (const auto& [d, b] : order) {
            const Vec3 q = nearestOnBone(bones[at(b)], mesh.points[i]);
            if (sight && (dot(q - mesh.points[i], normal) > d * 0.3f || tree.blocked(mesh.points[i], q, static_cast<int>(i)))) continue;
            best = d;
            source[i] = b;
            break;
        }
        if (source[i] >= 0) heat[i] = std::max(room[i], 1e-12) / std::max(static_cast<double>(best) * static_cast<double>(best), 1e-12);
    };
    Jobs::inPieces(n, 64, [&](std::size_t i) { warm(i, true); });
    // Where a whole piece sees no bone, the nearest one has to do.
    std::vector<std::uint8_t> seen(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        if (seen[i] != 0) continue;
        std::vector<std::size_t> piece{i};
        seen[i] = 1;
        bool any = false;
        for (std::size_t k = 0; k < piece.size(); ++k) {
            any = any || source[piece[k]] >= 0;
            for (const Link& l : beside[piece[k]]) {
                if (seen[at(l.to)] == 0) {
                    seen[at(l.to)] = 1;
                    piece.push_back(at(l.to));
                }
            }
        }
        if (any) continue;
        for (const std::size_t k : piece) warm(k, false);
    }
    std::vector<double> whole(heat);
    for (std::size_t i = 0; i < n; ++i) {
        for (const Link& l : beside[i]) whole[i] += l.much;
    }
    // One set of equations for each bone that warms something, solved by conjugate gradients.
    std::set<int> used(source.begin(), source.end());
    used.erase(-1);
    const std::vector<int> list(used.begin(), used.end());
    std::vector<std::vector<float>> found(list.size());
    Jobs::inPieces(list.size(), 1, [&](std::size_t which) {
        std::vector<double> x(n, 0), r(n), z(n), p(n), q(n);
        double goal = 0;
        for (std::size_t i = 0; i < n; ++i) {
            x[i] = source[i] == list[which] ? 1 : 0;
            r[i] = source[i] == list[which] ? heat[i] : 0;
            goal += r[i] * r[i] / std::max(whole[i], 1e-20);
        }
        const auto apply = [&](const std::vector<double>& v, std::vector<double>& to) {
            for (std::size_t i = 0; i < n; ++i) {
                double sum = whole[i] * v[i];
                for (const Link& l : beside[i]) sum -= l.much * v[at(l.to)];
                to[i] = sum;
            }
        };
        apply(x, q);
        double power = 0;
        for (std::size_t i = 0; i < n; ++i) {
            r[i] -= q[i];
            z[i] = whole[i] > 0 ? r[i] / whole[i] : 0;
            p[i] = z[i];
            power += r[i] * z[i];
        }
        for (int round = 0; round < 2000 && power > goal * 1e-10 && power > 1e-30; ++round) {
            apply(p, q);
            const double bend = std::inner_product(p.begin(), p.end(), q.begin(), 0.0);
            if (bend <= 0) break;
            const double k = power / bend;
            double next = 0;
            for (std::size_t i = 0; i < n; ++i) {
                x[i] += p[i] * k;
                r[i] -= q[i] * k;
                z[i] = whole[i] > 0 ? r[i] / whole[i] : 0;
                next += r[i] * z[i];
            }
            for (std::size_t i = 0; i < n; ++i) p[i] = z[i] + p[i] * (next / power);
            power = next;
        }
        found[which].assign(x.begin(), x.end());
    });
    mesh.weights.assign(n, {});
    for (std::size_t i = 0; i < n; ++i) {
        Mix mix;
        for (std::size_t k = 0; k < list.size(); ++k) mix.add(list[k], found[k][i]);
        mesh.weights[i] = mix.done(0.03f);
    }
    return true;
}

void ShapeBones::carry(const PolyMesh& before, PolyMesh& now, int axis) const {
    if (bones.empty() || before.weights.size() != before.points.size() || before.points.empty()) {
        now.weights.clear();
        return;
    }
    if (now.points.size() == before.points.size() && now.faces.size() == before.faces.size() &&
        std::equal(now.faces.begin(), now.faces.end(), before.faces.begin(), [](const PolyFace& a, const PolyFace& b) { return a.points == b.points; })) {
        now.weights = before.weights;  // Only moved.
        return;
    }
    const Tree tree(before);
    Vec3 lo = before.points[0], hi = lo;
    for (const Vec3& p : before.points) {
        lo = minVec(lo, p);
        hi = maxVec(hi, p);
    }
    const float near = std::max(length(hi - lo) * 1e-4f, 1e-7f);
    std::vector<PolyWeights> out(now.points.size());
    Jobs::inPieces(now.points.size(), 64, [&](std::size_t i) {
        // The same place under the same number: nothing happened to it.
        if (i < before.points.size() && same(before.points[i], now.points[i])) {
            out[i] = before.weights[i];
            return;
        }
        std::array<int, 3> corners{};
        std::array<float, 3> shares{};
        bool turned = false;
        const float far = tree.nearest(now.points[i], corners, shares);
        if (axis >= 0 && far > near) {
            std::array<int, 3> c{};
            std::array<float, 3> s{};
            if (tree.nearest(flip(now.points[i], axis), c, s) < near) {
                corners = c;
                shares = s;
                turned = true;
            }
        }
        if (tree.empty()) return;
        Mix mix;
        for (std::size_t k = 0; k < 3; ++k) {
            PolyWeights w = before.weights[at(corners[k])];
            for (std::uint16_t& b : w.bone) {
                const int other = turned && b < bones.size() ? mirrorOf(b) : b;
                if (other >= 0) b = static_cast<std::uint16_t>(other);
            }
            mix.add(w, shares[k]);
        }
        out[i] = mix.done();
    });
    now.weights = std::move(out);
}

void ShapeBones::mirrorSkin(PolyMesh& mesh, int axis, bool fromNegative) const {
    if (mesh.weights.size() != mesh.points.size() || mesh.faces.empty()) return;
    const Tree tree(mesh);
    float size = 0;
    for (const Vec3& p : mesh.points) size = std::max(size, length(p));
    std::vector<PolyWeights> out = mesh.weights;
    Jobs::inPieces(mesh.points.size(), 64, [&](std::size_t i) {
        Vec3 p = mesh.points[i];
        const float side = part(p, axis);
        const bool middle = std::fabs(side) < size * 1e-4f;
        if (!middle && (side < 0) == fromNegative) return;
        std::array<int, 3> c{};
        std::array<float, 3> s{};
        tree.nearest(flip(p, axis), c, s);
        Mix mix;
        if (middle) mix.add(mesh.weights[i], 1);
        for (std::size_t k = 0; k < 3; ++k) {
            PolyWeights w = mesh.weights[at(c[k])];
            for (std::uint16_t& b : w.bone) {
                if (const int other = mirrorOf(b); other >= 0) b = static_cast<std::uint16_t>(other);
            }
            mix.add(w, s[k]);
        }
        out[i] = mix.done();
    });
    mesh.weights = std::move(out);
}

bool ShapeBones::paint(PolyMesh& mesh, int point, int bone, float to, float amount) {
    PolyWeights& w = mesh.weights[at(point)];
    to = std::clamp(to, 0.0f, 1.0f);
    const float had = w.of(bone);
    float now = had + (to - had) * std::clamp(amount, 0.0f, 1.0f);
    if (std::fabs(now - to) < 0.002f) now = to;  // Or it would never quite get there.
    float others = 0;
    for (std::size_t k = 0; k < 4; ++k) others += w.bone[k] != bone ? w.share[k] : 0;
    if (std::fabs(now - had) < 1e-5f || (now < had && others <= 0)) return false;  // Somebody has to hold it.
    Mix mix;
    mix.add(bone, now);
    for (std::size_t k = 0; k < 4 && others > 0; ++k) {
        if (w.bone[k] != bone) mix.add(w.bone[k], w.share[k] / others * (1 - now));
    }
    // A fifth bone is not kept, but not the one that is being painted.
    PolyWeights next = mix.done(0);
    if (now > 0 && next.of(bone) <= 0) {
        next.bone[3] = static_cast<std::uint16_t>(bone);
        next.share[3] = now;
        const float sum = next.share[0] + next.share[1] + next.share[2] + next.share[3];
        for (float& s : next.share) s /= sum;
    }
    w = next;
    return true;
}

void ShapeBones::soften(PolyMesh& mesh, const std::vector<std::vector<int>>& neighbors, const std::vector<std::pair<int, float>>& points) {
    std::vector<PolyWeights> next;
    for (const auto& [p, much] : points) {
        Mix mix;
        const std::vector<int>& around = neighbors[at(p)];
        mix.add(mesh.weights[at(p)], around.empty() ? 1 : 1 - much);
        for (const int q : around) mix.add(mesh.weights[at(q)], much / static_cast<float>(around.size()));
        next.push_back(mix.done(0.002f));
    }
    for (std::size_t i = 0; i < points.size(); ++i) mesh.weights[at(points[i].first)] = next[i];
}

// ---- Clips ----------------------------------------------------------------------------------------------

int ShapeBones::findClip(const std::string& name) const {
    for (std::size_t i = 0; i < clips.size(); ++i) {
        if (clips[i].name == name) return static_cast<int>(i);
    }
    return -1;
}

BonePose ShapeBones::poseAt(const Clip& clip, const Track& track, float time) const {
    const std::vector<Key>& k = track.keys;
    const int n = static_cast<int>(k.size());
    if (n == 0) return {};
    if (n == 1) return k[0].pose;
    // Around the end it goes on with the keys from the beginning, unless one lies at the very end already.
    const bool around = clip.loop && clip.length - k.back().time + k[0].time > kSameTime;
    const auto key = [&](int i) -> const Key& { return k[static_cast<std::size_t>(around ? ((i % n) + n) % n : std::clamp(i, 0, n - 1))]; };
    const auto when = [&](int i) {
        if (!around) return key(i).time;
        const int turn = (i >= 0 ? i : i - n + 1) / n;
        return key(i).time + static_cast<float>(turn) * clip.length;
    };
    int i = static_cast<int>(std::upper_bound(k.begin(), k.end(), time, [](float t, const Key& x) { return t < x.time; }) - k.begin()) - 1;
    if (!around && i < 0) return k[0].pose;
    if (!around && i >= n - 1) return k.back().pose;
    const float from = when(i), span = std::max(when(i + 1) - from, 1e-6f), t = std::clamp((time - from) / span, 0.0f, 1.0f);
    if (!clip.smooth) return blendPose(key(i).pose, key(i + 1).pose, t);
    // A curve through the keys that never goes further than they do.
    BonePose p[4];
    float times[4];
    for (int j = 0; j < 4; ++j) {
        p[j] = key(i - 1 + j).pose;
        times[j] = when(i - 1 + j);
    }
    for (int j : {0, 2, 3}) {  // All on the same side as the second.
        Quat &a = p[j].rotation, &b = p[1].rotation;
        if (a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0) a = Quat{-a.x, -a.y, -a.z, -a.w};
    }
    BonePose out;
    static_assert(sizeof(BonePose) == 10 * sizeof(float));
    const auto value = [&](int j, int c) { return reinterpret_cast<const float*>(&p[j])[c]; };
    for (int c = 0; c < 10; ++c) {
        const float step[3] = {(value(1, c) - value(0, c)) / std::max(times[1] - times[0], 1e-6f), (value(2, c) - value(1, c)) / span, (value(3, c) - value(2, c)) / std::max(times[3] - times[2], 1e-6f)};
        const auto slope = [](float a, float b) { return a * b > 0 ? 2 * a * b / (a + b) : 0.0f; };
        const bool first = !around && i == 0, last = !around && i + 1 == n - 1;
        const float m0 = first ? 0 : slope(step[0], step[1]), m1 = last ? 0 : slope(step[1], step[2]);
        const float t2 = t * t, t3 = t2 * t;
        reinterpret_cast<float*>(&out)[c] = (2 * t3 - 3 * t2 + 1) * value(1, c) + (t3 - 2 * t2 + t) * span * m0 + (3 * t2 - 2 * t3) * value(2, c) + (t3 - t2) * span * m1;
    }
    out.rotation = normalized(out.rotation);
    return out;
}

void ShapeBones::sample(int clip, float time, Pose& out) const {
    out.assign(bones.size(), {});
    if (clip < 0 || clip >= static_cast<int>(clips.size())) return;
    const Clip& c = clips[at(clip)];
    for (const Track& t : c.tracks) out[at(t.bone)] = poseAt(c, t, time);
}

void ShapeBones::setKey(int clip, int bone, float time, const BonePose& pose) {
    Clip& c = clips[at(clip)];
    time = std::clamp(time, 0.0f, c.length);
    Track* t = c.track(bone);
    if (t == nullptr) t = &c.tracks.emplace_back(Track{bone, {}});
    const auto it = std::find_if(t->keys.begin(), t->keys.end(), [&](const Key& k) { return k.time > time - kSameTime; });
    if (it != t->keys.end() && it->time < time + kSameTime) it->pose = pose;
    else t->keys.insert(it, Key{time, pose});
}

bool ShapeBones::removeKeys(int clip, float time, const std::vector<int>& only) {
    bool any = false;
    Clip& c = clips[at(clip)];
    for (Track& t : c.tracks) {
        if (!only.empty() && std::find(only.begin(), only.end(), t.bone) == only.end()) continue;
        any = std::erase_if(t.keys, [&](const Key& k) { return std::fabs(k.time - time) < kSameTime; }) > 0 || any;
    }
    std::erase_if(c.tracks, [](const Track& t) { return t.keys.empty(); });
    return any;
}

bool ShapeBones::moveKeys(int clip, float from, float to, const std::vector<int>& only) {
    Clip& c = clips[at(clip)];
    to = std::clamp(to, 0.0f, c.length);
    if (std::fabs(from - to) < kSameTime) return false;
    std::vector<std::pair<int, BonePose>> taken;
    for (const Track& t : c.tracks) {
        if (!only.empty() && std::find(only.begin(), only.end(), t.bone) == only.end()) continue;
        for (const Key& k : t.keys) {
            if (std::fabs(k.time - from) < kSameTime) taken.emplace_back(t.bone, k.pose);
        }
    }
    if (taken.empty()) return false;
    removeKeys(clip, from, only);
    for (const auto& [b, pose] : taken) setKey(clip, b, to, pose);
    return true;
}

ShapeBones::Pose ShapeBones::mirrored(const Pose& pose, int axis) const {
    Pose out(bones.size());
    for (std::size_t i = 0; i < bones.size() && i < pose.size(); ++i) {
        const int other = mirrorOf(static_cast<int>(i));
        if (other < 0) continue;
        // Through the space of the shape, as the axes of the two bones need not be alike.
        const Quat a = turnOf(bones[i]), b = turnOf(bones[at(other)]);
        out[at(other)].rotation = normalized(conjugate(b) * flip(a * pose[i].rotation * conjugate(a), axis) * b);
        out[at(other)].position = rotate(conjugate(b), flip(rotate(a, pose[i].position), axis));
        out[at(other)].scale = pose[i].scale;
    }
    return out;
}

void ShapeBones::reach(Pose& pose, int bone, const Vec3& target, int chain) const {
    pose.resize(bones.size());
    std::vector<Mat4> now;
    place(pose, now);
    const auto turn = [](const Mat4& m) {
        Vec3 p, s;
        Quat q;
        decomposeTransform(m, p, q, s);
        return q;
    };
    const Quat kept = turn(now[at(bone)]);
    // Turns a bone in the space of the shape.
    const auto set = [&](int b, const Quat& world) {
        const int up = bones[at(b)].parent;
        const Quat base = up >= 0 ? turn(now[at(up)]) * conjugate(turnOf(bones[at(up)])) * turnOf(bones[at(b)]) : turnOf(bones[at(b)]);
        pose[at(b)].rotation = normalized(conjugate(base) * world);
        place(pose, now);
    };
    std::vector<int> above;
    for (int b = bones[at(bone)].parent; b >= 0 && static_cast<int>(above.size()) < chain; b = bones[at(b)].parent) above.push_back(b);
    if (above.empty()) {
        // Nothing above it can turn: it moves itself.
        const int up = bones[at(bone)].parent;
        const Mat4 base = up >= 0 ? now[at(up)] * (inverse(rest(up)) * rest(bone)) : rest(bone);
        pose[at(bone)].position = transformPoint(inverse(base), target);
        return;
    }
    for (int round = 0; round < 40; ++round) {
        if (length(translationOf(now[at(bone)]) - target) < 1e-4f) break;
        for (const int b : above) {
            const Vec3 pivot = translationOf(now[at(b)]);
            const Vec3 a = normalizedOrZero(translationOf(now[at(bone)]) - pivot), c = normalizedOrZero(target - pivot);
            if (lengthSquared(a) < 0.5f || lengthSquared(c) < 0.5f) continue;
            set(b, fromTo(a, c) * turn(now[at(b)]));
        }
    }
    set(bone, kept);
}

// ---- In and out -----------------------------------------------------------------------------------------

void ShapeBones::fill(Rig& rig) const {
    rig.nodes.clear();
    rig.joints.clear();
    rig.clips.clear();
    rig.shapes.clear();
    std::vector<Mat4> still;
    for (std::size_t i = 0; i < bones.size(); ++i) {
        still.push_back(rest(static_cast<int>(i)));
        Rig::Node node;
        node.name = bones[i].name;
        node.parent = bones[i].parent;
        node.moves = true;
        decomposeTransform(node.parent >= 0 ? inverse(still[at(node.parent)]) * still[i] : still[i], node.rest.position, node.rest.rotation, node.rest.scale);
        node.rest.scale = {1, 1, 1};
        rig.nodes.push_back(std::move(node));
        rig.joints.push_back({static_cast<int>(i), inverse(still[i])});
    }
    for (const Clip& c : clips) {
        AnimationClip clip;
        clip.name = c.name;
        clip.duration = c.length;
        const std::size_t keys = static_cast<std::size_t>(std::ceil(c.length * AnimationClip::kRate)) + 1;
        for (const Track& t : c.tracks) {
            if (t.keys.empty()) continue;
            AnimationClip::Track& track = clip.tracks.emplace_back();
            track.node = t.bone;
            const BonePose& base = rig.nodes[at(t.bone)].rest;
            for (std::size_t k = 0; k < (t.keys.size() == 1 ? 1 : keys); ++k) {
                const BonePose p = poseAt(c, t, std::min(static_cast<float>(k) / AnimationClip::kRate, c.length));
                track.keys.push_back({base.position + rotate(base.rotation, p.position), normalized(base.rotation * p.rotation), p.scale});
            }
        }
        rig.clips.push_back(std::move(clip));
    }
}

void ShapeBones::save(Json& j) const {
    const auto vec = [](const Vec3& v) { return Json::array({v.x, v.y, v.z}); };
    j["bones"] = Json::array();
    for (const Bone& b : bones) {
        Json o{{"name", b.name}, {"from", vec(b.from)}, {"to", vec(b.to)}};
        if (b.parent >= 0) o["parent"] = b.parent;
        if (b.roll != 0) o["roll"] = b.roll;
        if (!b.holds) o["holds"] = false;
        j["bones"].push_back(std::move(o));
    }
    if (clips.empty()) return;
    j["clips"] = Json::array();
    for (const Clip& c : clips) {
        Json o{{"name", c.name}, {"length", c.length}, {"loop", c.loop}, {"smooth", c.smooth}, {"tracks", Json::array()}};
        for (const Track& t : c.tracks) {
            Json keys = Json::array();
            for (const Key& k : t.keys) {
                Json one{{"time", k.time}, {"turn", {k.pose.rotation.x, k.pose.rotation.y, k.pose.rotation.z, k.pose.rotation.w}}};
                if (!same(k.pose.position, Vec3{})) one["move"] = vec(k.pose.position);
                if (!same(k.pose.scale, Vec3{1, 1, 1})) one["scale"] = vec(k.pose.scale);
                keys.push_back(std::move(one));
            }
            o["tracks"].push_back({{"bone", t.bone}, {"keys", std::move(keys)}});
        }
        j["clips"].push_back(std::move(o));
    }
}

bool ShapeBones::load(const Json& j) {
    ShapeBones out;
    const auto floats = [](const Json& o, const char* key, float* to, std::size_t count) {
        if (!o.contains(key)) return true;
        const Json& v = o[key];
        if (count == 1) {
            if (!v.is_number()) return false;
            *to = v.get<float>();
            return std::isfinite(*to);
        }
        if (!v.is_array() || v.size() != count) return false;
        for (std::size_t i = 0; i < count; ++i) {
            if (!v[i].is_number()) return false;
            to[i] = v[i].get<float>();
            if (!std::isfinite(to[i])) return false;
        }
        return true;
    };
    const auto flag = [](const Json& o, const char* key, bool& to) {
        if (!o.contains(key)) return true;
        if (!o[key].is_boolean()) return false;
        to = o[key].get<bool>();
        return true;
    };
    const auto text = [](const Json& o, const char* key, std::string& to) {
        if (!o.contains(key) || !o[key].is_string()) return false;
        to = o[key].get<std::string>();
        return !to.empty();
    };
    if (!j.is_object()) return false;
    if (j.contains("bones")) {
        if (!j["bones"].is_array() || j["bones"].size() > static_cast<std::size_t>(kMost)) return false;
        for (const Json& o : j["bones"]) {
            Bone b;
            if (!o.is_object() || !text(o, "name", b.name) || out.find(b.name) >= 0) return false;
            if (!floats(o, "from", &b.from.x, 3) || !floats(o, "to", &b.to.x, 3) || !floats(o, "roll", &b.roll, 1) || !flag(o, "holds", b.holds)) return false;
            if (lengthSquared(b.to - b.from) < 1e-14f || !std::isfinite(lengthSquared(b.to - b.from))) return false;
            if (o.contains("parent")) {
                if (!o["parent"].is_number_integer()) return false;
                const std::int64_t p = o["parent"].get<std::int64_t>();
                if (p < 0 || p >= static_cast<std::int64_t>(out.bones.size())) return false;
                b.parent = static_cast<int>(p);
            }
            out.bones.push_back(std::move(b));
        }
    }
    if (j.contains("clips")) {
        if (!j["clips"].is_array() || j["clips"].size() > 1000) return false;
        for (const Json& o : j["clips"]) {
            Clip c;
            if (!o.is_object() || !text(o, "name", c.name) || out.findClip(c.name) >= 0) return false;
            if (!floats(o, "length", &c.length, 1) || !flag(o, "loop", c.loop) || !flag(o, "smooth", c.smooth) || c.length < 0.01f || c.length > kLongest) return false;
            if (!o.contains("tracks") || !o["tracks"].is_array()) return false;
            for (const Json& u : o["tracks"]) {
                if (!u.is_object() || !u.contains("bone") || !u["bone"].is_number_integer() || !u.contains("keys") || !u["keys"].is_array()) return false;
                const std::int64_t b = u["bone"].get<std::int64_t>();
                if (b < 0 || b >= static_cast<std::int64_t>(out.bones.size()) || c.track(static_cast<int>(b)) != nullptr) return false;
                Track t;
                t.bone = static_cast<int>(b);
                for (const Json& v : u["keys"]) {
                    Key k;
                    if (!v.is_object() || !floats(v, "time", &k.time, 1) || !floats(v, "turn", &k.pose.rotation.x, 4) || !floats(v, "move", &k.pose.position.x, 3) || !floats(v, "scale", &k.pose.scale.x, 3)) return false;
                    if (k.time < 0 || k.time > c.length + kSameTime || (!t.keys.empty() && k.time <= t.keys.back().time)) return false;
                    k.pose.rotation = normalized(k.pose.rotation);
                    t.keys.push_back(k);
                }
                if (!t.keys.empty()) c.tracks.push_back(std::move(t));
            }
            out.clips.push_back(std::move(c));
        }
    }
    *this = std::move(out);
    return true;
}

}  // namespace orange
