#pragma once
// Scripts made of nodes. A graph becomes Lua when it is loaded, so it runs like any other script, can be called from
// them, and costs nothing of its own while the game runs.

#include <string>
#include <unordered_map>
#include <vector>

#include "engine/core/Math.h"
#include "engine/scene/Reflect.h"

namespace orange {

struct FlowPin {
    // Math: a number or a vector, whichever is connected. Like: anything, but the same for all of these pins of a node.
    enum Type { Flow, Number, Bool, Text, Vector, Thing, List, Any, Math, Like };
    // What a text stands for, so that the editor can offer a list.
    enum Hint { Plain, Variable, Event, Key, Action, Axis, Component, Field, Sound, Prefab, Scene, Save, Curve, Code, Note };
    const char* name;
    Type type = Flow;
    Json value = nullptr;  // While nothing is connected. "self" for the entity itself.
    Hint hint = Plain;
    bool fixed = false;  // A setting, without a dot.
};

struct FlowKind {
    enum Role { Event, Action, Value, Control, Remark };
    const char* name;  // In files.
    const char* label;
    const char* group;
    const char* tip;
    Role role;
    // Lua. %1 is the first input that is not a flow, and so on. Of an event, the method that it is.
    const char* code;
    std::vector<FlowPin> in;
    std::vector<FlowPin> out;
    const char* helper = "";
};

const std::vector<FlowKind>& flowKinds();
const FlowKind* flowKind(const std::string& name);
const char* flowTypeName(FlowPin::Type type);

struct ScriptGraph {
    struct Node {
        int id = 0;
        const FlowKind* kind = nullptr;
        Vec2 at{};
        std::vector<Json> values;  // One for each input.
    };
    struct Link {
        int from = 0, output = 0, to = 0, input = 0;
    };
    struct Variable {
        std::string name;
        FlowPin::Type type = FlowPin::Number;
        Json value = 0;
        bool shown = true;  // In the inspector, where each object can have its own.
    };
    static constexpr std::size_t kMaxNodes = 1000;
    static constexpr std::size_t kMaxVariables = 200;

    std::vector<Node> nodes;
    std::vector<Link> links;
    std::vector<Variable> variables;

    Node* find(int id);
    const Node* find(int id) const { return const_cast<ScriptGraph*>(this)->find(id); }
    const Link* into(int node, int input) const;   // The first one. A flow can come from several.
    const Link* outOf(int node, int output) const;
    const Variable* variable(const std::string& name) const;
    int add(const std::string& kind, Vec2 at);  // Returns the id, 0 if there is no such kind or no room.
    bool connect(int from, int output, int to, int input);  // Replaces what is in the way. Refuses what does not fit.
    void remove(int id);
    FlowPin::Type type(int node, int pin, bool output) const;  // What it is here.
    bool tidy();  // Takes away wires that do not fit, or not any more. True if there were some.

    Json save() const;
    bool load(const Json& json, std::string* trouble = nullptr);  // Takes what it can. False if something was wrong.

    static bool fits(FlowPin::Type from, FlowPin::Type to);
    static bool isName(const std::string& name);  // For variables and events.
};

// The types of all pins, where some depend on what is connected.
class FlowTypes {
public:
    explicit FlowTypes(const ScriptGraph& graph);
    FlowPin::Type of(const ScriptGraph::Node& node, int pin, bool output);

private:
    FlowPin::Type own(const ScriptGraph::Node& node);
    const ScriptGraph& graph_;
    std::unordered_map<int, const ScriptGraph::Node*> nodes_;
    std::unordered_map<int, std::vector<const ScriptGraph::Link*>> in_;
    std::unordered_map<int, FlowPin::Type> known_;
};

struct FlowCode {
    std::string lua;
    std::vector<int> nodes;  // The node of each line, or 0.
    std::string trouble;     // Why there is no code.
    int troubleNode = 0;
    int idle = 0;            // Nodes that no event leads to.
};

// With marks it reports each step and what came out of it, for the editor.
FlowCode compileFlow(const ScriptGraph& graph, bool marks = false);

}  // namespace orange
