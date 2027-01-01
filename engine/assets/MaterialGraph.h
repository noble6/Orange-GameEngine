#pragma once
// Materials made of nodes. A graph becomes a short program that one shader can run, so a change can be seen in the next
// frame. For speed, GraphLinker makes a shader of the same program in the background, and that one takes over.

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "engine/core/Math.h"
#include "engine/scene/Reflect.h"

namespace orange {

struct NodePin {
    enum Rest { Value, Color, Uv, Place, Normal };  // What counts while nothing is connected.
    const char* name;
    int size;  // How many numbers.
    Vec4 value{};
    float lo = 0, hi = 0;  // Both 0: any.
    Rest rest = Value;
};

struct NodeKind {
    const char* name;  // In files.
    const char* label;
    const char* group;
    const char* tip;
    std::vector<NodePin> in;
    std::vector<NodePin> out;
    int picture = 0;  // 1: shows a picture, 2: a normal map.
};

const std::vector<NodeKind>& nodeKinds();
const NodeKind* nodeKind(const std::string& name);

struct MaterialGraph {
    struct Node {
        int id = 0;
        const NodeKind* kind = nullptr;
        Vec2 at{};
        std::vector<Vec4> values;  // One for each input.
        std::string picture;
    };
    struct Link {
        int from = 0, output = 0, to = 0, input = 0;
    };
    static constexpr std::size_t kMaxNodes = 200;

    std::vector<Node> nodes;
    std::vector<Link> links;

    bool empty() const { return nodes.empty(); }
    Node* find(int id);
    const Node* find(int id) const { return const_cast<MaterialGraph*>(this)->find(id); }
    const Link* into(int node, int input) const;
    int add(const std::string& kind, Vec2 at);  // Returns the id, 0 if there is no such kind or no room.
    bool connect(int from, int output, int to, int input);  // Replaces what was connected. Refuses circles.
    void remove(int id);
    bool reaches(int from, int to) const;  // Along the links.
    Json save() const;
    bool load(const Json& json, std::string* trouble = nullptr);  // Takes what it can. False if something was wrong.
};

// What a program knows about the point it is run for, and what it finds out.
struct GraphPoint {
    Vec2 uv{};
    Vec3 world{};
    Vec3 place{};  // In the space of the object.
    Vec3 normal{0, 1, 0};
    float time = 0, random = 0, facing = 1, distance = 5;
};
struct GraphSurface {
    Vec3 color{0.8f, 0.8f, 0.8f};
    float metallic = 0, roughness = 0.6f;
    Vec3 glow{};
    float alpha = 1;
    Vec3 normal{0, 1, 0};
    float shade = 1;
};

struct MaterialProgram {
    using Word = std::array<std::uint32_t, 4>;
    struct Picture {
        std::string name;
        bool normal = false;
    };
    static constexpr std::size_t kMaxPictures = 4;
    static bool readsPicture(const Word& step);
    using Sampler = std::function<Vec4(int picture, Vec2 uv)>;

    std::vector<Word> words;  // How many steps, the steps, and the numbers they use.
    std::vector<Word> alpha;  // The same for nothing but the alpha. Empty if that is always the same.
    std::vector<Picture> pictures;
    GraphSurface rest;        // What the program does not change.
    int steps = 0;
    int weight = 0;           // Steps, but noise counts for what it is made of.
    int colorPicture = -1;    // The first one that colors the surface.
    float repeat = 1;         // Of the picture that is repeated least, for streaming.
    bool byMeter = false;
    std::string trouble;      // Why there is no program.

    GraphSurface run(const GraphPoint& at, const Sampler& sampler) const { return run(words, at, sampler); }
    GraphSurface run(const std::vector<Word>& code, const GraphPoint& at, const Sampler& sampler) const;
    GraphSurface average() const;  // Over some points, as if its pictures were white.
};

// Without a node: the whole surface. With one: its output as the color, to look at.
MaterialProgram compileGraph(const MaterialGraph& graph, int node = 0, int output = 0);

}  // namespace orange
