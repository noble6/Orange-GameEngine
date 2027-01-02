#include "engine/assets/MaterialGraph.h"
#include "engine/core/Calc.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <map>

namespace orange {
namespace {

// The numbers are the same in graph.glsl.
enum Op : std::uint32_t {
    Add, Sub, Mul, Div, Pow, Min, Max, Mix, Smooth, Sin, Fract, Floor, Abs, Dot, Length, Normalize, Join, Channel, Noise, Cells, Cell, Sample, Bumps, Bump, Project, Turn, Local, Clamp,
    OutColor, OutMetallic, OutRoughness, OutGlow, OutAlpha, OutNormal, OutShade,
    Const, SeedUv, SeedWorld, SeedNormal, SeedMisc,  // These never reach the GPU.
};
constexpr std::uint32_t kRegisters = 16;
constexpr std::uint32_t kSeeds = 4;
constexpr std::size_t kMaxSteps = 96;
constexpr std::size_t kMaxNumbers = 200;

float linear(float c) { return c <= 0.04045f ? c / 12.92f : calc::pow((c + 0.055f) / 1.055f, 2.4f); }

float get(const Vec4& v, int i) { return i == 0 ? v.x : i == 1 ? v.y : i == 2 ? v.z : v.w; }
Vec4 all(float f) { return {f, f, f, f}; }
Vec3 xyz(const Vec4& v) { return {v.x, v.y, v.z}; }
template <class F>
Vec4 each(const Vec4& a, const Vec4& b, F f) {
    return {f(a.x, b.x), f(a.y, b.y), f(a.z, b.z), f(a.w, b.w)};
}

std::uint32_t hash(std::int32_t x, std::int32_t y, std::int32_t z) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 0x8da6b343u ^ static_cast<std::uint32_t>(y) * 0xd8163841u ^ static_cast<std::uint32_t>(z) * 0xcb1ab31fu;
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    return h ^ h >> 15;
}
float unit(std::uint32_t h) { return static_cast<float>(h & 0xFFFFFFu) / 16777215.0f; }
std::int32_t whole(float f) { return static_cast<std::int32_t>(std::clamp(std::floor(f), -1e9f, 1e9f)); }

float noise(const Vec3& p) {
    const std::int32_t x = whole(p.x), y = whole(p.y), z = whole(p.z);
    const auto ease = [](float f) { return f * f * f * (f * (f * 6 - 15) + 10); };
    const float fx = ease(p.x - std::floor(p.x)), fy = ease(p.y - std::floor(p.y)), fz = ease(p.z - std::floor(p.z));
    const auto row = [&](int j, int k) { return mathLerp(unit(hash(x, y + j, z + k)), unit(hash(x + 1, y + j, z + k)), fx); };
    return mathLerp(mathLerp(row(0, 0), row(1, 0), fy), mathLerp(row(0, 1), row(1, 1), fy), fz);
}

// Distance to the nearest of many scattered points, and a number that belongs to that point.
Vec2 cells(const Vec3& p) {
    const std::int32_t x = whole(p.x), y = whole(p.y), z = whole(p.z);
    const Vec3 f{p.x - std::floor(p.x), p.y - std::floor(p.y), p.z - std::floor(p.z)};
    float best = 9;
    float id = 0;
    for (int k = -1; k <= 1; ++k) {
        for (int j = -1; j <= 1; ++j) {
            for (int i = -1; i <= 1; ++i) {
                const std::uint32_t h = hash(x + i, y + j, z + k);
                const Vec3 to = Vec3{static_cast<float>(i) + static_cast<float>(h & 1023u) / 1023, static_cast<float>(j) + static_cast<float>(h >> 10 & 1023u) / 1023, static_cast<float>(k) + static_cast<float>(h >> 20 & 1023u) / 1023} - f;
                const float d = dot(to, to);
                if (d < best) {
                    best = d;
                    id = unit(h * 0x9E3779B1u >> 4);
                }
            }
        }
    }
    return {std::sqrt(best), id};
}

// One step that depends on nothing but its operands.
Vec4 pure(std::uint32_t op, const Vec4& a, const Vec4& b, const Vec4& c, std::uint32_t z) {
    switch (op) {
        case Add: return each(a, b, [](float x, float y) { return x + y; });
        case Sub: return each(a, b, [](float x, float y) { return x - y; });
        case Mul: return each(a, b, [](float x, float y) { return x * y; });
        case Div: return each(a, b, [](float x, float y) { return std::fabs(y) < 1e-6f ? 0.0f : x / y; });
        case Pow: return each(a, b, [](float x, float y) { return calc::pow(std::max(x, 1e-6f), y); });
        case Min: return each(a, b, [](float x, float y) { return std::min(x, y); });
        case Max: return each(a, b, [](float x, float y) { return std::max(x, y); });
        case Mix: return {mathLerp(a.x, b.x, c.x), mathLerp(a.y, b.y, c.y), mathLerp(a.z, b.z, c.z), mathLerp(a.w, b.w, c.w)};
        case Smooth: {
            const auto one = [](float x, float lo, float hi) {
                const float d = hi - lo;
                const float t = std::clamp((x - lo) / (std::fabs(d) < 1e-5f ? 1e-5f : d), 0.0f, 1.0f);
                return t * t * (3 - 2 * t);
            };
            return {one(a.x, b.x, c.x), one(a.y, b.y, c.y), one(a.z, b.z, c.z), one(a.w, b.w, c.w)};
        }
        case Sin: return each(a, a, [](float x, float) { return calc::sin(x); });
        case Fract: return each(a, a, [](float x, float) { return x - std::floor(x); });
        case Floor: return each(a, a, [](float x, float) { return std::floor(x); });
        case Abs: return each(a, a, [](float x, float) { return std::fabs(x); });
        case Clamp: return each(a, a, [](float x, float) { return std::clamp(x, 0.0f, 1.0f); });
        case Dot: return all(dot(xyz(a), xyz(b)));
        case Length: return all(length(xyz(a)));
        case Normalize: {
            const Vec3 n = normalizedOrZero(xyz(a));
            return {n.x, n.y, n.z, 0};
        }
        case Join: return {a.x, b.x, c.x, 0};
        case Channel: return all(get(a, static_cast<int>(z & 3)));
        case Noise: {
            Vec3 p = xyz(a);
            float sum = 0, share = 0.5f, whole_ = 0;
            for (std::uint32_t i = 0; i < z; ++i) {
                sum += noise(p) * share;
                whole_ += share;
                share *= 0.5f;
                p = p * 2.0f + Vec3{17.3f, 9.1f, 31.7f};
            }
            return all(sum / std::max(whole_, 1e-6f));
        }
        case Cells: {
            const Vec2 v = cells(xyz(a));
            return {v.x, v.y, 0, 0};
        }
        case Cell: return all(unit(hash(whole(a.x), whole(a.y), whole(a.z))));
        case Turn: {  // Around the middle of a repeat.
            const float s = calc::sin(b.x), k = calc::cos(b.x);
            const float x = a.x - 0.5f, y = a.y - 0.5f;
            return {x * k - y * s + 0.5f, x * s + y * k + 0.5f, 0, 0};
        }
        default: return {};
    }
}

Vec4 projected(const Vec3& p, const Vec3& n) {
    const Vec3 a{std::fabs(n.x), std::fabs(n.y), std::fabs(n.z)};
    if (a.y > std::max(a.x, a.z)) return {p.x, p.z, 0, 0};
    if (a.x > a.z) return {n.x > 0 ? -p.z : p.z, -p.y, 0, 0};
    return {n.z > 0 ? p.x : -p.x, -p.y, 0, 0};
}

class Compiler {
public:
    explicit Compiler(const MaterialGraph& graph) : graph_(graph) {}

    MaterialProgram compile(int node, int output) {
        std::vector<std::pair<std::uint32_t, int>> roots;
        if (node != 0) {
            const MaterialGraph::Node* n = graph_.find(node);
            if (n == nullptr || n->kind->out.empty()) return std::move(out_);
            int v = value(node, std::clamp(output, 0, static_cast<int>(n->kind->out.size()) - 1));
            if (n->kind->out[static_cast<std::size_t>(output)].rest == NodePin::Normal) v = emit(Add, emit(Mul, v, number(0.5f)), number(0.5f));
            set(roots, OutColor, v);
        } else {
            const auto end = std::find_if(graph_.nodes.begin(), graph_.nodes.end(), [](const auto& n) { return std::string(n.kind->name) == "surface"; });
            if (end == graph_.nodes.end()) {
                out_.trouble = "There is no Surface node";
                return std::move(out_);
            }
            for (int i = 0; i < 7; ++i) {
                const int v = input(*end, i);
                if (i == 0) out_.colorPicture = firstPicture(v);
                // The one that is always there and changes nothing.
                if (i == 5 && ops_[static_cast<std::size_t>(v)].op == SeedNormal) continue;
                set(roots, OutColor + static_cast<std::uint32_t>(i), v);
            }
        }
        if (!out_.trouble.empty()) return std::move(out_);
        out_.words = assemble(roots, &out_.steps, &out_.weight);
        for (const auto& r : roots) {
            if (r.first == OutAlpha && out_.trouble.empty()) out_.alpha = assemble({r}, nullptr, nullptr);
        }
        if (!out_.trouble.empty()) out_.words.clear(), out_.alpha.clear();
        return std::move(out_);
    }

private:
    struct Step {
        std::uint32_t op;
        int a = -1, b = -1, c = -1;
        std::uint32_t z = 0;
        Vec4 value{};  // Of a constant.
    };

    bool constant(int v) const { return v < 0 || ops_[static_cast<std::size_t>(v)].op == Const; }
    Vec4 known(int v) const { return v < 0 ? Vec4{} : ops_[static_cast<std::size_t>(v)].value; }

    int number(const Vec4& v) {
        for (std::size_t i = 0; i < ops_.size(); ++i) {
            if (ops_[i].op == Const && std::bit_cast<std::array<std::uint32_t, 4>>(ops_[i].value) == std::bit_cast<std::array<std::uint32_t, 4>>(v)) return static_cast<int>(i);
        }
        ops_.push_back({Const, -1, -1, -1, 0, v});
        return static_cast<int>(ops_.size()) - 1;
    }
    int number(float f) { return number(all(f)); }

    // Adds a step, unless its result is known already.
    int emit(std::uint32_t op, int a = -1, int b = -1, int c = -1, std::uint32_t z = 0) {
        const bool depends = op == Sample || op == Bumps || op == Bump || op == Project || op == Local || op >= SeedUv;
        if (!depends && constant(a) && constant(b) && constant(c)) return number(pure(op, known(a), known(b), known(c), z));
        const auto is = [&](int v, float f) {
            const Vec4 k = known(v);
            return constant(v) && v >= 0 && k.x == f && k.y == f && k.z == f && k.w == f;
        };
        if (op == Mul && (is(a, 0) || is(b, 0))) return number(0.0f);
        if (op == Mul && is(a, 1)) return b;
        if ((op == Mul || op == Div || op == Pow) && is(b, 1)) return a;
        if (op == Add && is(a, 0)) return b;
        if ((op == Add || op == Sub) && is(b, 0)) return a;
        if (op == Mix && is(c, 0)) return a;
        if (op == Mix && is(c, 1)) return b;
        const auto key = std::array<int, 5>{static_cast<int>(op), a, b, c, static_cast<int>(z)};
        if (const auto it = seen_.find(key); it != seen_.end()) return it->second;
        ops_.push_back({op, a, b, c, z, {}});
        return seen_[key] = static_cast<int>(ops_.size()) - 1;
    }

    void set(std::vector<std::pair<std::uint32_t, int>>& roots, std::uint32_t what, int v) {
        if (!constant(v)) {
            roots.emplace_back(what, v);
            return;
        }
        const Vec4 k = known(v);
        switch (what) {
            case OutColor: out_.rest.color = xyz(k); break;
            case OutMetallic: out_.rest.metallic = std::clamp(k.x, 0.0f, 1.0f); break;
            case OutRoughness: out_.rest.roughness = std::clamp(k.x, 0.0f, 1.0f); break;
            case OutGlow: out_.rest.glow = xyz(k); break;
            case OutAlpha: out_.rest.alpha = std::clamp(k.x, 0.0f, 1.0f); break;
            case OutShade: out_.rest.shade = std::clamp(k.x, 0.0f, 1.0f); break;
            default: break;
        }
    }

    int firstPicture(int v) const {
        if (v < 0) return -1;
        const Step& s = ops_[static_cast<std::size_t>(v)];
        if (s.op == Sample) return static_cast<int>(s.z);
        for (const int from : {s.a, s.b, s.c}) {
            if (const int p = firstPicture(from); p >= 0) return p;
        }
        return -1;
    }

    int input(const MaterialGraph::Node& n, int i) {
        if (const MaterialGraph::Link* l = graph_.into(n.id, i); l != nullptr) return value(l->from, l->output);
        const NodePin& pin = n.kind->in[static_cast<std::size_t>(i)];
        switch (pin.rest) {
            case NodePin::Uv: return emit(SeedUv);
            case NodePin::Place: return emit(Local, emit(SeedWorld));
            case NodePin::Normal: return emit(SeedNormal);
            default: break;
        }
        Vec4 v = n.values[static_cast<std::size_t>(i)];
        if (pin.rest == NodePin::Color) v = {linear(std::max(v.x, 0.0f)), linear(std::max(v.y, 0.0f)), linear(std::max(v.z, 0.0f)), 0};
        else if (pin.size == 1) v = all(v.x);
        return number(v);
    }

    int value(int node, int output) {
        if (const auto it = values_.find({node, output}); it != values_.end()) return it->second;
        const int v = build(*graph_.find(node), output);
        values_[{node, output}] = v;
        return v;
    }

    int picture(const MaterialGraph::Node& n, int uv) {
        if (n.picture.empty()) return -1;
        std::size_t slot = 0;
        while (slot < out_.pictures.size() && (out_.pictures[slot].name != n.picture || out_.pictures[slot].normal != (n.kind->picture == 2))) ++slot;
        if (slot == out_.pictures.size()) {
            if (slot == MaterialProgram::kMaxPictures) {
                out_.trouble = "A material can have four pictures";
                return -1;
            }
            out_.pictures.push_back({n.picture, n.kind->picture == 2});
        }
        // How often it is repeated, as far as that can be told.
        float repeat = 1;
        bool meters = false;
        for (const MaterialGraph::Node* at = &n; at != nullptr;) {
            const MaterialGraph::Link* l = graph_.into(at->id, 0);
            at = l != nullptr ? graph_.find(l->from) : nullptr;
            if (at == nullptr) break;
            const std::string kind = at->kind->name;
            if (kind == "tiling" && graph_.into(at->id, 1) == nullptr) repeat *= std::min(std::fabs(at->values[1].x), std::fabs(at->values[1].y));
            if (kind == "project") {
                meters = true;
                if (graph_.into(at->id, 1) == nullptr) repeat *= std::fabs(at->values[1].x);
            }
        }
        if (out_.pictures.size() == 1 && slot == 0) out_.repeat = repeat;
        out_.repeat = std::max(std::min(out_.repeat, repeat), 1e-3f);
        out_.byMeter = out_.byMeter || meters;
        return emit(n.kind->picture == 2 ? Bumps : Sample, uv, n.kind->picture == 2 ? input(n, 1) : -1, -1, static_cast<std::uint32_t>(slot));
    }

    int build(const MaterialGraph::Node& n, int output) {
        const std::string k = n.kind->name;
        const auto in = [&](int i) { return input(n, i); };
        static const std::map<std::string, std::uint32_t> two{{"add", Add}, {"subtract", Sub}, {"multiply", Mul}, {"divide", Div}, {"power", Pow}, {"minimum", Min}, {"maximum", Max}, {"dot", Dot}};
        static const std::map<std::string, std::uint32_t> one{{"sine", Sin}, {"fraction", Fract}, {"floor", Floor}, {"absolute", Abs}, {"length", Length}, {"normalize", Normalize}, {"clamp", Clamp}};
        if (const auto it = two.find(k); it != two.end()) {
            const int a = in(0);
            return emit(it->second, a, in(1));
        }
        if (const auto it = one.find(k); it != one.end()) return emit(it->second, in(0));
        if (k == "uv") return emit(SeedUv);
        if (k == "world") return emit(SeedWorld);
        if (k == "place") return emit(Local, emit(SeedWorld));
        if (k == "normal") return emit(SeedNormal);
        if (k == "time") return emit(Mul, emit(Channel, emit(SeedMisc), -1, -1, 0), in(0));
        if (k == "random") return emit(Channel, emit(SeedMisc), -1, -1, 1);
        if (k == "distance") return emit(Channel, emit(SeedMisc), -1, -1, 3);
        if (k == "facing") return emit(Pow, emit(Clamp, emit(Sub, number(1.0f), emit(Channel, emit(SeedMisc), -1, -1, 2))), in(0));
        if (k == "value" || k == "color") return in(0);
        if (k == "mix") {
            const int a = in(0), b = in(1);
            return emit(Mix, a, b, emit(Clamp, in(2)));
        }
        if (k == "range") {
            const int a = in(0), b = in(1);
            return emit(Smooth, a, b, in(2));
        }
        if (k == "remap") {
            const int lo = in(1);
            const int t = emit(Div, emit(Sub, in(0), lo), emit(Sub, in(2), lo));
            const int from = in(3);
            return emit(Add, from, emit(Mul, t, emit(Sub, in(4), from)));
        }
        if (k == "invert") return emit(Sub, number(1.0f), in(0));
        if (k == "ramp") {
            const int t = in(0);
            const int a = in(1), b = in(2);
            const int lower = emit(Mix, a, b, emit(Clamp, emit(Mul, t, number(2.0f))));
            return emit(Mix, lower, in(3), emit(Clamp, emit(Sub, emit(Mul, t, number(2.0f)), number(1.0f))));
        }
        if (k == "saturation") {
            const int c = in(0);
            return emit(Mix, emit(Dot, c, number(Vec4{0.2126f, 0.7152f, 0.0722f, 0})), c, in(1));
        }
        if (k == "split") return emit(Channel, in(0), -1, -1, static_cast<std::uint32_t>(output));
        if (k == "join") {
            const int a = in(0), b = in(1);
            return emit(Join, a, b, in(2));
        }
        if (k == "tiling") {
            const int uv = emit(Add, emit(Mul, in(0), in(1)), in(2));
            const int turn = emit(Mul, in(3), number(kPi / 180));
            return constant(turn) && known(turn).x == 0 ? uv : emit(Turn, uv, turn);
        }
        if (k == "scroll") {
            const int uv = in(0);
            return emit(Add, uv, emit(Mul, emit(Channel, emit(SeedMisc), -1, -1, 0), in(1)));
        }
        if (k == "project") return emit(Mul, emit(Project, in(0), emit(SeedNormal)), in(1));
        if (k == "noise") {
            const float detail = n.values[2].x;
            return emit(Noise, emit(Mul, in(0), in(1)), -1, -1, static_cast<std::uint32_t>(std::clamp(detail, 1.0f, 6.0f)));
        }
        if (k == "cells") return emit(Channel, emit(Cells, emit(Mul, in(0), in(1))), -1, -1, output == 0 ? 0 : 1);
        if (k == "checker") {
            const int p = emit(Floor, emit(Mul, in(0), in(1)));
            const int sum = emit(Add, emit(Channel, p, -1, -1, 0), emit(Channel, p, -1, -1, 1));
            return emit(Mul, emit(Fract, emit(Mul, sum, number(0.5f))), number(2.0f));
        }
        if (k == "bricks") {
            const int p = emit(Mul, in(0), in(1));
            const int y = emit(Channel, p, -1, -1, 1);
            // Every other row is moved by half a brick.
            const int odd = emit(Fract, emit(Mul, emit(Floor, y), number(0.5f)));
            const int q = emit(Join, emit(Add, emit(Channel, p, -1, -1, 0), odd), y, number(0.0f));
            if (output == 1) return emit(Cell, q);
            const int edge = emit(Sub, number(0.5f), emit(Abs, emit(Sub, emit(Fract, q), number(0.5f))));
            // A gap is as wide across as along, whatever the form of a brick.
            const int away = emit(Div, edge, in(1));
            const int near = emit(Min, emit(Channel, away, -1, -1, 0), emit(Channel, away, -1, -1, 1));
            const int gap = emit(Div, in(2), emit(Channel, in(1), -1, -1, 1));
            return emit(Smooth, near, emit(Mul, gap, number(0.4f)), emit(Mul, gap, number(0.6f)));
        }
        if (k == "picture") {
            const int p = picture(n, in(0));
            if (p < 0) return number(1.0f);
            return output == 0 ? p : emit(Channel, p, -1, -1, static_cast<std::uint32_t>(output - 1));
        }
        if (k == "bumps") {
            const int p = picture(n, in(0));
            return p < 0 ? emit(SeedNormal) : p;
        }
        if (k == "height") {
            const int h = in(0);
            return constant(h) ? emit(SeedNormal) : emit(Bump, h, in(1));
        }
        return number(0.0f);
    }

    std::vector<MaterialProgram::Word> assemble(const std::vector<std::pair<std::uint32_t, int>>& roots, int* steps, int* weight) {
        // Each step right before the first one that needs it, which keeps few results waiting.
        std::vector<int> order;
        std::vector<char> done(ops_.size(), 0);
        std::vector<std::pair<std::uint32_t, int>> outs;  // After which step each output is written.
        const std::function<void(int)> visit = [&](int v) {
            if (v < 0 || done[static_cast<std::size_t>(v)]) return;
            done[static_cast<std::size_t>(v)] = 1;
            const Step& s = ops_[static_cast<std::size_t>(v)];
            if (s.op >= Const) return;
            visit(s.a);
            visit(s.b);
            visit(s.c);
            order.push_back(v);
        };
        for (const auto& [what, v] : roots) {
            visit(v);
            order.push_back(-static_cast<int>(outs.size()) - 1);
            outs.emplace_back(what, v);
        }
        std::vector<int> last(ops_.size(), -1);
        const auto operands = [&](int item) {
            if (item < 0) return std::array<int, 3>{outs[static_cast<std::size_t>(-item - 1)].second, -1, -1};
            const Step& s = ops_[static_cast<std::size_t>(item)];
            return std::array<int, 3>{s.a, s.b, s.c};
        };
        for (std::size_t i = 0; i < order.size(); ++i) {
            for (const int v : operands(order[i])) {
                if (v >= 0) last[static_cast<std::size_t>(v)] = static_cast<int>(i);
            }
        }
        std::vector<MaterialProgram::Word> code{{static_cast<std::uint32_t>(order.size()), 0, 0, 0}};
        std::vector<Vec4> numbers;
        std::vector<int> place(ops_.size(), -1);
        std::array<int, kRegisters> holds;
        holds.fill(-1);
        const auto at = [&](int v) -> std::uint32_t {
            if (v < 0) return 0;
            const Step& s = ops_[static_cast<std::size_t>(v)];
            if (s.op >= SeedUv) return s.op - SeedUv;
            if (s.op != Const) return static_cast<std::uint32_t>(place[static_cast<std::size_t>(v)]);
            std::size_t i = 0;
            while (i < numbers.size() && std::bit_cast<std::array<std::uint32_t, 4>>(numbers[i]) != std::bit_cast<std::array<std::uint32_t, 4>>(s.value)) ++i;
            if (i == numbers.size()) numbers.push_back(s.value);
            return kRegisters + static_cast<std::uint32_t>(i);
        };
        int total = 0;
        for (std::size_t i = 0; i < order.size(); ++i) {
            const std::array<int, 3> v = operands(order[i]);
            const std::uint32_t a = at(v[0]), b = at(v[1]), c = at(v[2]);
            std::uint32_t to = 0;
            std::uint32_t op = 0;
            std::uint32_t z = 0;
            for (std::uint32_t r = kSeeds; r < kRegisters; ++r) {
                if (holds[r] >= 0 && last[static_cast<std::size_t>(holds[r])] <= static_cast<int>(i)) holds[r] = -1;
            }
            if (order[i] < 0) {
                op = outs[static_cast<std::size_t>(-order[i] - 1)].first;
            } else {
                const Step& s = ops_[static_cast<std::size_t>(order[i])];
                op = s.op;
                z = s.z;
                to = kSeeds;
                while (to < kRegisters && holds[to] >= 0) ++to;
                if (to == kRegisters) {
                    out_.trouble = "Too many results are needed at once";
                    return {};
                }
                holds[to] = order[i];
                place[static_cast<std::size_t>(order[i])] = static_cast<int>(to);
                total += op == Noise ? static_cast<int>(z) * 8 : op == Cells ? 30 : 1;
            }
            code.push_back({op | to << 8 | a << 16 | b << 24, c, z, 0});
        }
        if (order.size() > kMaxSteps || numbers.size() > kMaxNumbers) {
            out_.trouble = "More than " + std::to_string(kMaxSteps) + " steps";
            return {};
        }
        for (const Vec4& n : numbers) code.push_back(std::bit_cast<MaterialProgram::Word>(n));
        if (steps != nullptr) *steps = static_cast<int>(order.size());
        if (weight != nullptr) *weight = total;
        return code;
    }

    const MaterialGraph& graph_;
    MaterialProgram out_;
    std::vector<Step> ops_;
    std::map<std::array<int, 5>, int> seen_;
    std::map<std::pair<int, int>, int> values_;
};

}  // namespace

const std::vector<NodeKind>& nodeKinds() {
    using P = NodePin;
    const auto v = [](const char* name, float value, float lo = 0, float hi = 0) { return P{name, 1, all(value), lo, hi, P::Value}; };
    const auto v2 = [](const char* name, float x, float y) { return P{name, 2, {x, y, 0, 0}, 0, 0, P::Value}; };
    const auto any = [](const char* name, float value) { return P{name, 3, all(value), 0, 0, P::Value}; };
    const auto color = [](const char* name, float r, float g, float b) { return P{name, 3, {r, g, b, 0}, 0, 0, P::Color}; };
    const P uv{"Coordinates", 2, {}, 0, 0, P::Uv};
    const P place{"Position", 3, {}, 0, 0, P::Place};
    const P normal{"Normal", 3, {}, 0, 0, P::Normal};
    static const std::vector<NodeKind> kinds{
        {"surface", "Surface", "", "What the material looks like in the end", {color("Color", 0.8f, 0.8f, 0.8f), v("Metallic", 0, 0, 1), v("Roughness", 0.6f, 0, 1), color("Glow", 0, 0, 0), v("Alpha", 1, 0, 1), normal, v("Shade", 1, 0, 1)}, {}},
        {"value", "Value", "Input", "A number", {v("Value", 0.5f)}, {v("Value", 0)}},
        {"color", "Color", "Input", "", {color("Color", 0.8f, 0.45f, 0.2f)}, {color("Color", 0, 0, 0)}},
        {"uv", "Coordinates", "Input", "Where a point is on the unwrapped mesh", {}, {uv}},
        {"place", "Position on object", "Input", "In meters from the origin of the object. Moves along with it", {}, {place}},
        {"world", "Position in world", "Input", "In meters. Neighbors fit together", {}, {any("Position", 0)}},
        {"normal", "Normal", "Input", "Where the surface faces", {}, {normal}},
        {"facing", "Edge", "Input", "0 where the surface faces the camera, 1 along the outline", {v("Sharpness", 3, 0.1f, 20)}, {v("Value", 0)}},
        {"distance", "Distance", "Input", "From the camera, in meters", {}, {v("Value", 0)}},
        {"time", "Time", "Input", "In seconds", {v("Speed", 1)}, {v("Value", 0)}},
        {"random", "Random", "Input", "From 0 to 1, another one for each object", {}, {v("Value", 0)}},
        {"picture", "Picture", "Pictures", "", {uv}, {color("Color", 0, 0, 0), v("Red", 0), v("Green", 0), v("Blue", 0), v("Alpha", 0)}, 1},
        {"bumps", "Normal map", "Pictures", "", {uv, v("Strength", 1, 0, 4)}, {normal}, 2},
        {"tiling", "Tiling", "Coordinates", "", {uv, v2("Repeat", 2, 2), v2("Move", 0, 0), v("Turn", 0, -360, 360)}, {uv}},
        {"scroll", "Scroll", "Coordinates", "Moves with time, in repeats per second", {uv, v2("Speed", 0.1f, 0)}, {uv}},
        {"project", "Project", "Coordinates", "From the side that the surface faces, one repeat per meter", {place, v("Repeat", 1)}, {uv}},
        {"noise", "Noise", "Patterns", "Soft and random. Detail adds finer layers, and each of them costs", {place, v("Scale", 4), v("Detail", 3, 1, 6)}, {v("Value", 0)}},
        {"cells", "Cells", "Patterns", "Distance to the nearest of many scattered points", {place, v("Scale", 4)}, {v("Distance", 0), v("Random", 0)}},
        {"checker", "Checker", "Patterns", "", {uv, v("Repeat", 4)}, {v("Value", 0)}},
        {"bricks", "Bricks", "Patterns", "1 on a brick, 0 in the gaps", {uv, v2("Repeat", 4, 8), v("Gap", 0.1f, 0, 0.5f)}, {v("Brick", 0), v("Random", 0)}},
        {"mix", "Mix", "Color", "From A to B", {color("A", 0, 0, 0), color("B", 1, 1, 1), v("Amount", 0.5f, 0, 1)}, {color("Result", 0, 0, 0)}},
        {"ramp", "Ramp", "Color", "Three colors from 0 to 1", {v("Value", 0.5f, 0, 1), color("Low", 0.1f, 0.1f, 0.12f), color("Middle", 0.5f, 0.35f, 0.2f), color("High", 1, 0.9f, 0.7f)}, {color("Color", 0, 0, 0)}},
        {"saturation", "Saturation", "Color", "", {color("Color", 1, 1, 1), v("Amount", 1, 0, 3)}, {color("Color", 0, 0, 0)}},
        {"add", "Add", "Math", "", {any("A", 0), any("B", 0)}, {any("Result", 0)}},
        {"subtract", "Subtract", "Math", "", {any("A", 0), any("B", 0)}, {any("Result", 0)}},
        {"multiply", "Multiply", "Math", "", {any("A", 1), any("B", 1)}, {any("Result", 0)}},
        {"divide", "Divide", "Math", "", {any("A", 1), any("B", 1)}, {any("Result", 0)}},
        {"power", "Power", "Math", "", {any("A", 1), any("B", 2)}, {any("Result", 0)}},
        {"minimum", "Minimum", "Math", "", {any("A", 0), any("B", 1)}, {any("Result", 0)}},
        {"maximum", "Maximum", "Math", "", {any("A", 0), any("B", 0)}, {any("Result", 0)}},
        {"range", "Smooth step", "Math", "0 up to From, 1 after To, and soft between them", {any("Value", 0), v("From", 0.4f), v("To", 0.6f)}, {any("Result", 0)}},
        {"remap", "Remap", "Math", "", {any("Value", 0), v("From low", 0), v("From high", 1), v("To low", 0), v("To high", 1)}, {any("Result", 0)}},
        {"invert", "Invert", "Math", "1 minus the value", {any("Value", 0)}, {any("Result", 0)}},
        {"clamp", "Clamp", "Math", "Between 0 and 1", {any("Value", 0)}, {any("Result", 0)}},
        {"sine", "Sine", "Math", "", {any("Value", 0)}, {any("Result", 0)}},
        {"fraction", "Fraction", "Math", "What is behind the point", {any("Value", 0)}, {any("Result", 0)}},
        {"floor", "Round down", "Math", "", {any("Value", 0)}, {any("Result", 0)}},
        {"absolute", "Absolute", "Math", "", {any("Value", 0)}, {any("Result", 0)}},
        {"dot", "Dot product", "Math", "", {any("A", 0), any("B", 0)}, {v("Value", 0)}},
        {"length", "Length", "Math", "", {any("Value", 0)}, {v("Value", 0)}},
        {"normalize", "Normalize", "Math", "", {any("Value", 0)}, {any("Result", 0)}},
        {"split", "Split", "Math", "", {any("Value", 0)}, {v("X", 0), v("Y", 0), v("Z", 0)}},
        {"join", "Join", "Math", "", {v("X", 0), v("Y", 0), v("Z", 0)}, {any("Result", 0)}},
        {"height", "Height to normal", "Surface", "Makes bumps of any pattern. The height is in meters", {v("Height", 0), v("Strength", 0.02f, -1, 1)}, {normal}},
    };
    return kinds;
}

const NodeKind* nodeKind(const std::string& name) {
    for (const NodeKind& k : nodeKinds()) {
        if (name == k.name) return &k;
    }
    return nullptr;
}

MaterialGraph::Node* MaterialGraph::find(int id) {
    const auto it = std::find_if(nodes.begin(), nodes.end(), [&](const Node& n) { return n.id == id; });
    return it != nodes.end() ? &*it : nullptr;
}

const MaterialGraph::Link* MaterialGraph::into(int node, int input) const {
    const auto it = std::find_if(links.begin(), links.end(), [&](const Link& l) { return l.to == node && l.input == input; });
    return it != links.end() ? &*it : nullptr;
}

int MaterialGraph::add(const std::string& kind, Vec2 at) {
    const NodeKind* k = nodeKind(kind);
    if (k == nullptr || nodes.size() >= kMaxNodes) return 0;
    Node n;
    for (const Node& o : nodes) n.id = std::max(n.id, o.id);
    ++n.id;
    n.kind = k;
    n.at = at;
    for (const NodePin& p : k->in) n.values.push_back(p.value);
    nodes.push_back(std::move(n));
    return nodes.back().id;
}

bool MaterialGraph::reaches(int from, int to) const {
    std::vector<int> open{from};
    std::vector<int> seen;
    while (!open.empty()) {
        const int n = open.back();
        open.pop_back();
        if (n == to) return true;
        if (std::find(seen.begin(), seen.end(), n) != seen.end()) continue;
        seen.push_back(n);
        for (const Link& l : links) {
            if (l.from == n) open.push_back(l.to);
        }
    }
    return false;
}

bool MaterialGraph::connect(int from, int output, int to, int input) {
    const Node* a = find(from);
    const Node* b = find(to);
    if (a == nullptr || b == nullptr || output < 0 || input < 0 || output >= static_cast<int>(a->kind->out.size()) || input >= static_cast<int>(b->kind->in.size()) || reaches(to, from)) return false;
    std::erase_if(links, [&](const Link& l) { return l.to == to && l.input == input; });
    links.push_back({from, output, to, input});
    return true;
}

void MaterialGraph::remove(int id) {
    std::erase_if(nodes, [&](const Node& n) { return n.id == id; });
    std::erase_if(links, [&](const Link& l) { return l.from == id || l.to == id; });
}

Json MaterialGraph::save() const {
    Json out{{"nodes", Json::array()}, {"links", Json::array()}};
    for (const Node& n : nodes) {
        Json j{{"id", n.id}, {"kind", n.kind->name}, {"at", {n.at.x, n.at.y}}};
        for (std::size_t i = 0; i < n.values.size(); ++i) {
            const NodePin& p = n.kind->in[i];
            if (p.rest > NodePin::Color) continue;
            Json numbers = Json::array();
            for (int k = 0; k < p.size; ++k) numbers.push_back(get(n.values[i], k));
            j["values"][p.name] = std::move(numbers);
        }
        if (n.kind->picture != 0) j["picture"] = n.picture;
        out["nodes"].push_back(std::move(j));
    }
    for (const Link& l : links) {
        const Node* a = find(l.from);
        const Node* b = find(l.to);
        out["links"].push_back({l.from, a->kind->out[static_cast<std::size_t>(l.output)].name, l.to, b->kind->in[static_cast<std::size_t>(l.input)].name});
    }
    return out;
}

bool MaterialGraph::load(const Json& json, std::string* trouble) {
    nodes.clear();
    links.clear();
    std::string wrong;
    const auto number = [](const Json& j, float& v) {
        if (!j.is_number()) return false;
        const double d = j.get<double>();
        if (!std::isfinite(d) || std::fabs(d) > 1e9) return false;
        v = static_cast<float>(d);
        return true;
    };
    const auto pin = [](const std::vector<NodePin>& pins, const Json& name) {
        for (std::size_t i = 0; name.is_string() && i < pins.size(); ++i) {
            if (name.get_ref<const std::string&>() == pins[i].name) return static_cast<int>(i);
        }
        return -1;
    };
    if (const auto list = json.find("nodes"); json.is_object() && list != json.end() && list->is_array()) {
        for (const Json& j : *list) {
            const std::string kind = j.is_object() && j.contains("kind") && j["kind"].is_string() ? j["kind"].get<std::string>() : "";
            const int id = j.is_object() && j.contains("id") && j["id"].is_number_integer() ? static_cast<int>(std::clamp<std::int64_t>(j["id"].get<std::int64_t>(), 0, 1 << 30)) : 0;
            if (nodeKind(kind) == nullptr || id <= 0 || find(id) != nullptr || add(kind, {}) == 0) {
                wrong = "node \"" + kind + "\"";
                continue;
            }
            Node& n = nodes.back();
            n.id = id;
            if (const auto at = j.find("at"); at != j.end() && at->is_array() && at->size() == 2) {
                number((*at)[0], n.at.x);
                number((*at)[1], n.at.y);
            }
            if (const auto p = j.find("picture"); p != j.end() && p->is_string()) n.picture = p->get<std::string>();
            const auto values = j.find("values");
            for (std::size_t i = 0; values != j.end() && values->is_object() && i < n.values.size(); ++i) {
                const auto v = values->find(n.kind->in[i].name);
                if (v == values->end() || !v->is_array() || v->size() != static_cast<std::size_t>(n.kind->in[i].size)) continue;
                float f[4] = {};
                bool good = true;
                for (std::size_t k = 0; k < v->size(); ++k) good = number((*v)[k], f[k]) && good;
                if (good) n.values[i] = {f[0], f[1], f[2], f[3]};
                else wrong = "numbers of \"" + kind + "\"";
            }
        }
    }
    if (const auto list = json.find("links"); json.is_object() && list != json.end() && list->is_array()) {
        for (const Json& j : *list) {
            const bool form = j.is_array() && j.size() == 4 && j[0].is_number_integer() && j[2].is_number_integer();
            const Node* a = form ? find(static_cast<int>(std::clamp<std::int64_t>(j[0].get<std::int64_t>(), 0, 1 << 30))) : nullptr;
            const Node* b = form ? find(static_cast<int>(std::clamp<std::int64_t>(j[2].get<std::int64_t>(), 0, 1 << 30))) : nullptr;
            if (a == nullptr || b == nullptr || !connect(a->id, pin(a->kind->out, j[1]), b->id, pin(b->kind->in, j[3]))) wrong = "a link";
        }
    }
    if (trouble != nullptr) *trouble = wrong;
    return wrong.empty();
}

GraphSurface MaterialProgram::run(const std::vector<Word>& code, const GraphPoint& at, const Sampler& sampler) const {
    GraphSurface s = rest;
    s.normal = at.normal;
    if (code.empty()) return s;
    std::array<Vec4, kRegisters> r{};
    r[0] = {at.uv.x, at.uv.y, 0, 0};
    r[1] = {at.world.x, at.world.y, at.world.z, 0};
    r[2] = {at.normal.x, at.normal.y, at.normal.z, 0};
    r[3] = {at.time, at.random, at.facing, at.distance};
    const std::uint32_t count = code[0][0];
    const auto operand = [&](std::uint32_t i) { return i < kRegisters ? r[i] : std::bit_cast<Vec4>(code[count + 1 + i - kRegisters]); };
    for (std::uint32_t i = 1; i <= count; ++i) {
        const Word& w = code[i];
        const std::uint32_t op = w[0] & 255;
        const Vec4 a = operand(w[0] >> 16 & 255);
        const Vec4 b = operand(w[0] >> 24);
        const Vec4 c = operand(w[1] & 255);
        Vec4& to = r[w[0] >> 8 & 255];
        switch (op) {
            case OutColor: s.color = {std::max(a.x, 0.0f), std::max(a.y, 0.0f), std::max(a.z, 0.0f)}; break;
            case OutMetallic: s.metallic = std::clamp(a.x, 0.0f, 1.0f); break;
            case OutRoughness: s.roughness = std::clamp(a.x, 0.0f, 1.0f); break;
            case OutGlow: s.glow = {std::max(a.x, 0.0f), std::max(a.y, 0.0f), std::max(a.z, 0.0f)}; break;
            case OutAlpha: s.alpha = std::clamp(a.x, 0.0f, 1.0f); break;
            case OutNormal: s.normal = normalizedOrZero(xyz(a)); break;
            case OutShade: s.shade = std::clamp(a.x, 0.0f, 1.0f); break;
            case Sample: to = sampler ? sampler(static_cast<int>(w[2]), {a.x, a.y}) : all(1); break;
            case Bumps: case Bump: to = r[2]; break;  // Needs the neighbors.
            case Project: to = projected(xyz(a), xyz(b)); break;
            case Local: to = {at.place.x, at.place.y, at.place.z, 0}; break;
            default: to = pure(op, a, b, c, w[2]); break;
        }
    }
    return s;
}

bool MaterialProgram::readsPicture(const Word& step) { return (step[0] & 255) == Sample || (step[0] & 255) == Bumps; }

GraphSurface MaterialProgram::average() const {
    constexpr int kSide = 8;
    GraphSurface sum;
    sum.color = sum.glow = {};
    sum.metallic = sum.roughness = sum.alpha = sum.shade = 0;
    const auto finite = [](float f) { return std::isfinite(f) ? std::min(f, 1e4f) : 0.0f; };
    for (int i = 0; i < kSide * kSide; ++i) {
        GraphPoint p;
        p.uv = {(static_cast<float>(i % kSide) + 0.37f) / kSide, (static_cast<float>(i / kSide) + 0.61f) / kSide};
        p.world = p.place = Vec3{p.uv.x * 3.1f, static_cast<float>(i % 5) * 0.47f, p.uv.y * 3.1f};
        p.facing = 0.8f;
        p.random = static_cast<float>(i) / (kSide * kSide);
        const GraphSurface s = run(p, {});
        constexpr float k = 1.0f / (kSide * kSide);
        sum.color += Vec3{finite(s.color.x), finite(s.color.y), finite(s.color.z)} * k;
        sum.glow += Vec3{finite(s.glow.x), finite(s.glow.y), finite(s.glow.z)} * k;
        sum.metallic += finite(s.metallic) * k;
        sum.roughness += finite(s.roughness) * k;
        sum.alpha += finite(s.alpha) * k;
        sum.shade += finite(s.shade) * k;
    }
    return sum;
}

MaterialProgram compileGraph(const MaterialGraph& graph, int node, int output) { return Compiler(graph).compile(node, output); }

}  // namespace orange
