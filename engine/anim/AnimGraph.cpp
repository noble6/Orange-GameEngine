#include "engine/anim/AnimGraph.h"

#include <algorithm>

namespace orange {

namespace {

std::string text(const Json& j, const char* key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

float number(const Json& j, const char* key, float fallback) {
    const auto it = j.find(key);
    if (it != j.end() && it->is_boolean()) return it->get<bool>() ? 1.0f : 0.0f;
    return it != j.end() && it->is_number() ? it->get<float>() : fallback;
}

bool flag(const Json& j, const char* key, bool fallback) {
    const auto it = j.find(key);
    return it != j.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

const Json& list(const Json& j, const char* key) {
    static const Json none = Json::array();
    const auto it = j.find(key);
    return it != j.end() && it->is_array() ? *it : none;
}

}  // namespace

int AnimGraph::Layer::find(const std::string& state) const {
    for (std::size_t i = 0; i < states.size(); ++i) {
        if (states[i].name == state) return static_cast<int>(i);
    }
    return -1;
}

int AnimGraph::findParameter(const std::string& parameter) const {
    for (std::size_t i = 0; i < parameters.size(); ++i) {
        if (parameters[i].name == parameter) return static_cast<int>(i);
    }
    return -1;
}

void AnimGraph::read(const Json& json) {
    rig = text(json, "rig");
    parameters.clear();
    layers.clear();
    for (const Json& p : list(json, "parameters")) parameters.push_back({text(p, "name"), number(p, "value", 0), flag(p, "trigger", false)});
    for (const Json& l : list(json, "layers")) {
        Layer layer;
        layer.name = text(l, "name");
        layer.bone = text(l, "bone");
        layer.weight = number(l, "weight", 1);
        layer.start = text(l, "start");
        for (const Json& s : list(l, "states")) {
            State state;
            state.name = text(s, "name");
            if (const std::string clip = text(s, "clip"); !clip.empty()) state.motions.push_back({clip, 0});
            for (const Json& m : list(s, "motions")) state.motions.push_back({text(m, "clip"), number(m, "at", 0)});
            state.blend = text(s, "blend");
            state.speed = number(s, "speed", 1);
            state.speedParameter = text(s, "speedParameter");
            state.loop = flag(s, "loop", true);
            for (const Json& e : list(s, "events")) state.events.push_back({text(e, "name"), number(e, "phase", 0)});
            state.x = number(s, "x", 0);
            state.y = number(s, "y", 0);
            layer.states.push_back(std::move(state));
        }
        for (const Json& t : list(l, "transitions")) {
            Transition transition;
            transition.from = text(t, "from");
            transition.to = text(t, "to");
            transition.fade = std::max(number(t, "fade", 0.2f), 0.0f);
            transition.after = number(t, "after", -1);
            transition.sync = flag(t, "sync", false);
            for (const Json& c : list(t, "when")) {
                Condition condition;
                condition.parameter = text(c, "parameter");
                condition.value = number(c, "value", 0);
                const std::string op = text(c, "is");
                for (int i = 0; i < 4; ++i) {
                    if (op == Condition::kOps[i]) condition.op = i;
                }
                transition.conditions.push_back(std::move(condition));
            }
            layer.transitions.push_back(std::move(transition));
        }
        layers.push_back(std::move(layer));
    }
}

Json AnimGraph::write() const {
    Json json{{"rig", rig}, {"parameters", Json::array()}, {"layers", Json::array()}};
    for (const Parameter& p : parameters) {
        Json j{{"name", p.name}};
        if (p.trigger) j["trigger"] = true;
        else j["value"] = p.value;
        json["parameters"].push_back(std::move(j));
    }
    for (const Layer& l : layers) {
        Json layer{{"name", l.name}, {"start", l.start}, {"states", Json::array()}, {"transitions", Json::array()}};
        if (!l.bone.empty()) layer["bone"] = l.bone;
        if (l.weight != 1) layer["weight"] = l.weight;
        for (const State& s : l.states) {
            Json j{{"name", s.name}, {"x", s.x}, {"y", s.y}};
            if (s.motions.size() == 1 && s.blend.empty()) {
                j["clip"] = s.motions[0].clip;
            } else if (!s.motions.empty()) {
                j["blend"] = s.blend;
                for (const Motion& m : s.motions) j["motions"].push_back({{"clip", m.clip}, {"at", m.at}});
            }
            if (s.speed != 1) j["speed"] = s.speed;
            if (!s.speedParameter.empty()) j["speedParameter"] = s.speedParameter;
            if (!s.loop) j["loop"] = false;
            for (const Event& e : s.events) j["events"].push_back({{"name", e.name}, {"phase", e.phase}});
            layer["states"].push_back(std::move(j));
        }
        for (const Transition& t : l.transitions) {
            Json j{{"to", t.to}, {"fade", t.fade}};
            if (!t.from.empty()) j["from"] = t.from;
            if (t.after >= 0) j["after"] = t.after;
            if (t.sync) j["sync"] = true;
            for (const Condition& c : t.conditions) {
                Json w{{"parameter", c.parameter}, {"is", Condition::kOps[c.op]}};
                if (c.op >= Condition::Above) w["value"] = c.value;
                j["when"].push_back(std::move(w));
            }
            layer["transitions"].push_back(std::move(j));
        }
        json["layers"].push_back(std::move(layer));
    }
    return json;
}

std::vector<std::string> AnimGraph::link() {
    std::vector<std::string> problems;
    const auto parameter = [&](const std::string& name, const std::string& user) {
        const int i = name.empty() ? -1 : findParameter(name);
        if (i < 0 && !name.empty()) problems.push_back(user + " uses the unknown parameter " + name);
        return i;
    };
    for (Layer& l : layers) {
        l.startIndex = std::max(l.find(l.start), 0);
        if (l.states.empty()) problems.push_back("Layer " + l.name + " has no states");
        for (State& s : l.states) {
            std::stable_sort(s.motions.begin(), s.motions.end(), [](const Motion& a, const Motion& b) { return a.at < b.at; });
            s.blendIndex = parameter(s.blend, s.name);
            s.speedIndex = parameter(s.speedParameter, s.name);
            if (s.motions.size() > 1 && s.blend.empty()) problems.push_back(s.name + " has several clips but no parameter to mix them by");
        }
        for (Transition& t : l.transitions) {
            t.fromIndex = l.find(t.from);
            t.toIndex = l.find(t.to);
            const std::string name = (t.from.empty() ? "Any" : t.from) + " to " + t.to;
            if (t.toIndex < 0 || (t.fromIndex < 0 && !t.from.empty())) problems.push_back("The transition " + name + " leads to or from a state that does not exist");
            if (t.conditions.empty() && t.after < 0) problems.push_back("The transition " + name + " has no condition, so it happens at once");
            for (Condition& c : t.conditions) c.index = parameter(c.parameter, name);
        }
    }
    return problems;
}

}  // namespace orange
