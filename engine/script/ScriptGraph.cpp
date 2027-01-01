#include "engine/script/ScriptGraph.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace orange {
namespace {

std::size_t at(int i) { return static_cast<std::size_t>(i); }

bool simple(const Json& j) {
    if (j.is_number()) return std::isfinite(j.get<double>());
    if (j.is_string()) return j.get_ref<const std::string&>().size() <= 10000;
    if (j.is_array()) return j.size() == 3 && std::all_of(j.begin(), j.end(), [](const Json& v) { return v.is_number() && std::isfinite(v.get<double>()); });
    return j.is_null() || j.is_boolean();
}

std::string number(const Json& j) {
    char text[40];
    const double v = j.is_number() ? j.get<double>() : 0;
    std::snprintf(text, sizeof text, "%.9g", std::isfinite(v) ? v : 0.0);
    return text;
}

std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (const char c : text) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') out += '\\';
        if (u < 32 || u == 127) {
            char code[8];
            std::snprintf(code, sizeof code, "\\%03d", u);
            out += code;
        } else {
            out += c;
        }
    }
    return out + "\"";
}

std::string literal(const Json& value, FlowPin::Type type) {
    const auto vector = [&] { return value.is_array() && value.size() == 3 ? "vec3(" + number(value[0]) + ", " + number(value[1]) + ", " + number(value[2]) + ")" : "vec3(" + (value.is_number() ? number(value) : "0") + ")"; };
    switch (type) {
        case FlowPin::Number:
        case FlowPin::Math: return value.is_array() ? vector() : number(value);
        case FlowPin::Bool: return value.is_boolean() && value.get<bool>() ? "true" : "false";
        case FlowPin::Text: return quoted(value.is_string() ? value.get<std::string>() : "");
        case FlowPin::Vector: return value == "self" ? "self.entity.world_position" : vector();
        case FlowPin::Thing: return value == "self" ? "self.entity" : "(nil)";
        case FlowPin::List: return "({})";
        default: break;
    }
    if (value.is_boolean()) return literal(value, FlowPin::Bool);
    if (value.is_number()) return number(value);
    if (value.is_string()) return literal(value, FlowPin::Text);
    return value.is_array() ? vector() : "nil";
}

const char* pinName(const FlowPin& p, bool output) { return p.name[0] != 0 ? p.name : (output ? "then" : "in"); }

const std::unordered_set<std::string>& taken() {
    static const std::unordered_set<std::string> words{
        "and", "break", "do", "else", "elseif", "end", "false", "for", "function", "goto", "if", "in", "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while",
        "entity", "properties", "self", "start", "update", "gui", "pack", "on_collision", "on_trigger_enter", "on_trigger_exit", "on_animation", "on_arrive", "on_sequence", "on_sequence_end", "on_state", "on_pressed", "on_done"};
    return words;
}

// Turns a graph into Lua. What belongs together becomes a function: what an event starts, and every step that several
// wires lead to. Values are worked out right before the step that needs them.
class Compiler {
public:
    Compiler(const ScriptGraph& graph, bool marks) : g_(graph), types_(graph), marks_(marks) {
        for (const ScriptGraph::Link& l : g_.links) {
            in_[l.to].push_back(&l);
            out_[l.from].push_back(&l);
        }
    }

    FlowCode run() {
        check();
        if (code_.trouble.empty()) split();
        if (code_.trouble.empty()) write();
        if (!code_.trouble.empty()) {
            code_.lua.clear();
            code_.nodes.clear();
        }
        return std::move(code_);
    }

private:
    using Node = ScriptGraph::Node;
    using Link = ScriptGraph::Link;

    void fail(int node, const std::string& why) {
        if (!code_.trouble.empty()) return;
        code_.trouble = why;
        code_.troubleNode = node;
    }

    const Link* into(int node, int input) const {
        const auto it = in_.find(node);
        if (it == in_.end()) return nullptr;
        for (const Link* l : it->second) if (l->input == input) return l;
        return nullptr;
    }
    int next(int node, int output) const {
        const auto it = out_.find(node);
        if (it == out_.end()) return 0;
        for (const Link* l : it->second) if (l->output == output) return l->to;
        return 0;
    }
    bool used(int node, int output) const {
        const auto it = out_.find(node);
        return it != out_.end() && std::any_of(it->second.begin(), it->second.end(), [&](const Link* l) { return l->output == output; });
    }
    static bool is(const Node& n, const char* name) { return std::string_view(n.kind->name) == name; }
    static bool steps(const Node& n) { return n.kind->role == FlowKind::Action || n.kind->role == FlowKind::Control; }
    static std::string word(const Node& n, std::size_t input) { return n.values[input].is_string() ? n.values[input].get<std::string>() : ""; }

    void check() {
        std::set<std::string> names;
        for (const ScriptGraph::Variable& v : g_.variables) {
            if (!ScriptGraph::isName(v.name)) fail(0, "\"" + v.name + "\" cannot be the name of a variable");
            if (!names.insert(v.name).second) fail(0, "there are two variables called " + v.name);
        }
        for (const Node& n : g_.nodes) {
            for (std::size_t i = 0; i < n.kind->in.size(); ++i) {
                const FlowPin& p = n.kind->in[i];
                if (p.hint == FlowPin::Variable && g_.variable(word(n, i)) == nullptr) fail(n.id, word(n, i).empty() ? "choose a variable" : "there is no variable " + word(n, i));
                if (p.hint == FlowPin::Event && !ScriptGraph::isName(word(n, i))) fail(n.id, "\"" + word(n, i) + "\" cannot be the name of an event");
                if (p.hint == FlowPin::Event && n.kind->role == FlowKind::Event && !names.insert(word(n, i)).second) fail(n.id, "there are two things called " + word(n, i));
            }
        }
    }

    // Which function each step belongs to.
    void split() {
        for (const Node& n : g_.nodes) {
            if (n.kind->role == FlowKind::Event) roots_.push_back(n.id);
            if (!steps(n)) continue;
            const auto it = in_.find(n.id);
            if (it != in_.end() && std::count_if(it->second.begin(), it->second.end(), [](const Link* l) { return l->input == 0; }) > 1) shared_.insert(n.id);
        }
        for (std::size_t k = 0; k < roots_.size(); ++k) {
            const int root = roots_[k];
            std::vector<int> open{root};
            while (!open.empty()) {
                const int id = open.back();
                open.pop_back();
                if (!unit_.emplace(id, root).second) continue;
                const Node& n = *g_.find(id);
                for (int o = 0; o < static_cast<int>(n.kind->out.size()); ++o) {
                    if (n.kind->out[at(o)].type != FlowPin::Flow) continue;
                    const int to = next(id, o);
                    if (to == 0) continue;
                    if (shared_.count(to) == 0) {
                        open.push_back(to);
                    } else {
                        calls_[root].insert(to);
                        if (std::find(roots_.begin(), roots_.end(), to) == roots_.end()) roots_.push_back(to);
                    }
                }
            }
        }
        for (const Node& n : g_.nodes) code_.idle += steps(n) && unit_.count(n.id) == 0;
        // Something that waits makes everything wait that leads to it.
        for (const auto& [id, root] : unit_) {
            const Node& n = *g_.find(id);
            if (is(n, "wait") || is(n, "wait_until") || is(n, "over")) waits_.insert(root);
        }
        for (bool more = true; more;) {
            more = false;
            for (const auto& [root, called] : calls_) {
                if (waits_.count(root) == 0 && std::any_of(called.begin(), called.end(), [&](int c) { return waits_.count(c) != 0; })) more = waits_.insert(root).second;
            }
        }
        // What one function finds out and another one uses is kept in the object.
        for (const auto& [id, root] : unit_) {
            std::vector<int> open{id};
            std::unordered_set<int> seen{id};
            while (!open.empty()) {
                const Node& n = *g_.find(open.back());
                open.pop_back();
                const auto it = in_.find(n.id);
                if (it == in_.end()) continue;
                for (const Link* l : it->second) {
                    if (n.kind->in[at(l->input)].type == FlowPin::Flow) continue;
                    const Node& from = *g_.find(l->from);
                    if (from.kind->role == FlowKind::Value) {
                        if (seen.insert(from.id).second) open.push_back(from.id);
                    } else if (const auto u = unit_.find(from.id); u == unit_.end()) {
                        fail(id, std::string("needs what comes out of \"") + from.kind->label + "\", and no event leads there");
                    } else if (u->second != root) {
                        kept_.insert({l->from, l->output});
                    }
                }
            }
        }
        // A Lua function has room for 200 locals.
        std::unordered_map<int, int> locals;
        for (const Node& n : g_.nodes) {
            const auto u = unit_.find(n.id);
            if (u == unit_.end()) continue;
            for (int o = 0; o < static_cast<int>(n.kind->out.size()); ++o) {
                if (n.kind->out[at(o)].type != FlowPin::Flow && used(n.id, o) && kept_.count({n.id, o}) == 0 && ++locals[u->second] > 80) kept_.insert({n.id, o});
            }
        }
    }

    static std::string local(int node, int output) { return "n" + std::to_string(node) + static_cast<char>('a' + output); }
    std::string place(int node, int output) const { return (kept_.count({node, output}) != 0 ? "self._" : "") + local(node, output); }

    void line(const std::string& text) {
        code_.lua.append(at(std::min(depth_, 20)) * 2, ' ');
        code_.lua += text;
        code_.lua += '\n';
        code_.nodes.push_back(node_);
    }
    void block(const std::string& text) {
        std::size_t from = 0;
        for (std::size_t to = text.find('\n'); ; to = text.find('\n', from)) {
            line(text.substr(from, to == std::string::npos ? to : to - from));
            if (to == std::string::npos) break;
            from = to + 1;
        }
    }

    std::string converted(const std::string& value, FlowPin::Type from, FlowPin::Type to) {
        if (from == to) return value;
        if (to == FlowPin::Text && from != FlowPin::Any) return from == FlowPin::Thing ? value + ".name" : "text(" + value + ")";
        if (to == FlowPin::Text) return "text(" + value + ")";
        if (to == FlowPin::Vector && from == FlowPin::Number) return "vec3(" + value + ")";
        if (to == FlowPin::Vector && from == FlowPin::Thing) return value + ".world_position";
        if (to == FlowPin::Bool && from == FlowPin::Thing) return "(" + value + " ~= nil and " + value + ".valid)";
        return value;
    }

    // What an input is, after writing down whatever has to be worked out for it first.
    std::string input(const Node& n, int i, std::unordered_set<int>& done) {
        const FlowPin& p = n.kind->in[at(i)];
        if (p.hint == FlowPin::Variable) return word(n, at(i));
        const FlowPin::Type type = types_.of(n, i, false);
        const Link* l = into(n.id, i);
        const bool free = is(n, "multiply");  // A vector times a number is fine as it is.
        if (l == nullptr) return literal(n.values[at(i)], free && n.values[at(i)].is_number() ? FlowPin::Number : type);
        const Node& from = *g_.find(l->from);
        if (from.kind->role == FlowKind::Value) value(from, done);
        const std::string name = from.kind->role == FlowKind::Value ? local(from.id, l->output) : place(from.id, l->output);
        const FlowPin::Type given = types_.of(from, l->output, true);
        return free && given == FlowPin::Number ? name : converted(name, given, type);
    }

    std::string filled(const Node& n, std::unordered_set<int>& done) {
        std::vector<std::string> args;
        for (int i = 0; i < static_cast<int>(n.kind->in.size()); ++i) {
            if (n.kind->in[at(i)].type != FlowPin::Flow) args.push_back(input(n, i, done));
        }
        if (is(n, "formula")) return "formula.f" + std::to_string(n.id) + "(" + args[1] + ", " + args[2] + ", " + args[3] + ")";
        std::string out;
        for (const char* c = n.kind->code; *c != 0; ++c) {
            if (*c == '%' && c[1] >= '1' && c[1] <= '9' && at(c[1] - '1') < args.size()) out += args[at(*++c - '1')];
            else out += *c;
        }
        return out;
    }

    void value(const Node& n, std::unordered_set<int>& done) {
        if (!done.insert(n.id).second) return;
        if (done.size() > 90) fail(node_, "too much is worked out for one step. Keep some of it in variables");
        const std::string code = filled(n, done);
        std::string names;
        for (int o = 0; o < static_cast<int>(n.kind->out.size()); ++o) names += (o == 0 ? "" : ", ") + local(n.id, o);
        const int before = std::exchange(node_, n.id);
        line("local " + names + " = " + code);
        if (marks_) line("mark(" + std::to_string(n.id) + ", " + names + ")");
        node_ = before;
    }

    // Puts values in front of a step: they are gone again afterwards, as a function has little room for names.
    template <class Body>
    void with(Body&& body) {
        const std::size_t text = code_.lua.size(), count = code_.nodes.size();
        ++depth_;
        std::unordered_set<int> done;
        body(done);
        --depth_;
        if (done.empty()) {
            for (std::size_t from = text; depth_ < 20 && from < code_.lua.size();) {
                code_.lua.erase(from, 2);
                from = code_.lua.find('\n', from) + 1;
            }
            return;
        }
        code_.lua.insert(text, std::string(at(std::min(depth_, 20)) * 2, ' ') + "do\n");
        code_.nodes.insert(code_.nodes.begin() + static_cast<std::ptrdiff_t>(count), node_);
        line("end");
    }

    void mark(const Node& n, bool outputs = true) {
        if (!marks_) return;
        std::string text = "mark(" + std::to_string(n.id);
        for (int o = 0; outputs && o < static_cast<int>(n.kind->out.size()); ++o) {
            if (n.kind->out[at(o)].type != FlowPin::Flow) text += ", " + (used(n.id, o) ? place(n.id, o) : std::string("nil"));
        }
        line(text + ")");
    }

    void body(int node, int output, bool last) {
        ++depth_;
        chain(next(node, output), last);
        --depth_;
    }

    // Everything from here on. Last: nothing comes after it in this function.
    void chain(int id, bool last) {
        while (id != 0 && code_.trouble.empty()) {
            const Node& n = *g_.find(id);
            node_ = id;
            if (shared_.count(id) != 0 && id != first_) {
                line((last ? "return self:_u" : "self:_u") + std::to_string(id) + "()");
                return;
            }
            first_ = 0;
            if (depth_ > 90) return fail(id, "too many things inside of each other");
            const std::string tag = std::to_string(id);
            const auto keep = [&](const char* name, int input_) {  // One name that stays, for what is needed later.
                line("local " + std::string(name) + tag);
                with([&](std::unordered_set<int>& done) { line(name + tag + " = " + input(n, input_, done)); });
            };
            const auto results = [&](int from) {  // Of a loop: its own names, or those of the object.
                std::string extra;
                for (int o = from; o < static_cast<int>(n.kind->out.size()); ++o) {
                    if (n.kind->out[at(o)].type != FlowPin::Flow && used(id, o)) extra += (extra.empty() ? "" : ", ") + place(id, o);
                }
                return extra;
            };
            int then = 0;
            if (n.kind->role == FlowKind::Action) {
                mark(n, false);
                with([&](std::unordered_set<int>& done) {
                    const std::string code = filled(n, done), names = results(0);
                    line(names.empty() ? code : names + " = " + code);
                });
                if (marks_ && n.kind->out.size() > 1) mark(n);
                then = next(id, 0);
            } else if (is(n, "if")) {
                mark(n);
                keep("c", 1);
                line("if c" + tag + " then");
                body(id, 0, last);
                node_ = id;
                if (next(id, 1) != 0) {
                    line("else");
                    body(id, 1, last);
                }
                node_ = id;
                line("end");
                return;
            } else if (is(n, "button")) {
                mark(n);
                line("local c" + tag);
                with([&](std::unordered_set<int>& done) {
                    std::string args;
                    for (int i = 1; i < 6; ++i) args += (i == 1 ? "" : ", ") + input(n, i, done);
                    line("c" + tag + " = UI.button(" + args + ")");
                });
                line("if c" + tag + " then");
                body(id, 0, false);
                node_ = id;
                line("end");
                then = next(id, 1);
            } else if (is(n, "sequence")) {
                mark(n);
                int final = 0;
                for (int o = 0; o < 4; ++o) if (next(id, o) != 0) final = o;
                for (int o = 0; o < final; ++o) {
                    if (next(id, o) == 0) continue;
                    line("do");
                    body(id, o, false);
                    node_ = id;
                    line("end");
                }
                then = next(id, final);
            } else if (is(n, "repeat")) {
                mark(n, false);
                keep("c", 1);
                line("for i" + tag + " = 1, math.floor(c" + tag + ") do");
                ++depth_;
                if (used(id, 2)) line(place(id, 2) + " = i" + tag);
                mark(n);
                --depth_;
                body(id, 0, false);
                node_ = id;
                line("end");
                then = next(id, 1);
            } else if (is(n, "each")) {
                mark(n, false);
                keep("c", 1);
                line("for i" + tag + ", e" + tag + " in ipairs(c" + tag + ") do");
                ++depth_;
                if (used(id, 2)) line(place(id, 2) + " = e" + tag);
                if (used(id, 3)) line(place(id, 3) + " = i" + tag);
                mark(n);
                --depth_;
                body(id, 0, false);
                node_ = id;
                line("end");
                then = next(id, 1);
            } else if (is(n, "while") || is(n, "wait_until")) {
                const bool again = is(n, "while");
                mark(n);
                line("while true do");
                ++depth_;
                keep("c", 1);
                line(std::string("if ") + (again ? "not c" : "c") + tag + " then break end");
                if (!again) line("Task.wait()");
                --depth_;
                if (again) body(id, 0, false);
                node_ = id;
                line("end");
                then = next(id, again ? 1 : 0);
            } else if (is(n, "wait")) {
                mark(n);
                with([&](std::unordered_set<int>& done) { line("Task.wait(" + input(n, 1, done) + ")"); });
                then = next(id, 0);
            } else if (is(n, "over")) {
                mark(n, false);
                keep("c", 1);
                line("Task.tween(c" + tag + ", function(t" + tag + ")");
                ++depth_;
                if (used(id, 2)) line(place(id, 2) + " = t" + tag);
                mark(n);
                --depth_;
                body(id, 0, false);
                node_ = id;
                line("end, " + quoted(word(n, 2)) + ")");
                then = next(id, 1);
            } else if (is(n, "once")) {
                line("if not self._d" + tag + " then");
                ++depth_;
                line("self._d" + tag + " = true");
                mark(n);
                --depth_;
                body(id, 0, last);
                node_ = id;
                line("end");
                return;
            } else if (is(n, "cooldown")) {
                mark(n);
                line("if Time.now() >= (self._d" + tag + " or 0) then");
                ++depth_;
                with([&](std::unordered_set<int>& done) { line("self._d" + tag + " = Time.now() + " + input(n, 1, done)); });
                --depth_;
                body(id, 0, last);
                node_ = id;
                if (next(id, 1) != 0) {
                    line("else");
                    body(id, 1, last);
                }
                node_ = id;
                line("end");
                return;
            }
            id = then;
        }
    }

    void unit(int root, const std::string& name) {
        const Node& n = *g_.find(root);
        node_ = root;
        const bool event = n.kind->role == FlowKind::Event;
        const bool waits = waits_.count(root) != 0;
        const bool every = is(n, "every"), ticks = is(n, "update") || is(n, "gui");
        std::string args;
        for (int o = 1; event && o < static_cast<int>(n.kind->out.size()); ++o) args += (o == 1 ? "" : ", ") + local(root, o);
        line("function G:" + name + "(" + (every ? "dt" : args) + ")");
        ++depth_;
        const std::string tag = std::to_string(root);
        if (every) {
            line("self._d" + tag + " = (self._d" + tag + " or 0) + dt");
            line("if self._d" + tag + " < " + number(n.values[0]) + " then return end");
            line("self._d" + tag + " = math.max(0, self._d" + tag + " - " + number(n.values[0]) + ")");
        } else if (is(n, "pressed")) {
            line("if not Input.pressed(" + quoted(word(n, 0)) + ") then return end");
        } else if (is(n, "action")) {
            line("if not Input.action_pressed(" + quoted(word(n, 0)) + ") then return end");
        }
        if (event && ticks && waits) line("if Task.running(self._d" + tag + ") then return end");
        for (int o = 1; event && o < static_cast<int>(n.kind->out.size()); ++o) {
            if (kept_.count({root, o}) != 0) line(place(root, o) + " = " + local(root, o));
        }
        if (event) mark(n);
        std::string names;
        for (const Node& m : g_.nodes) {
            const auto u = unit_.find(m.id);
            if (u == unit_.end() || u->second != root || (event && m.id == root)) continue;
            for (int o = 0; o < static_cast<int>(m.kind->out.size()); ++o) {
                if (m.kind->out[at(o)].type != FlowPin::Flow && used(m.id, o) && kept_.count({m.id, o}) == 0) names += (names.empty() ? "" : ", ") + local(m.id, o);
            }
        }
        if (event && waits) {
            line((ticks ? "self._d" + tag + " = " : std::string()) + "Task.run(function()");
            ++depth_;
        }
        if (!names.empty()) line("local " + names);
        first_ = event ? 0 : root;
        chain(event ? next(root, 0) : root, true);
        node_ = root;
        if (event && waits) {
            --depth_;
            line("end)");
        }
        --depth_;
        line("end");
        line("");
    }

    void write() {
        const auto reached = [&](const Node& n) { return n.kind->role == FlowKind::Value || unit_.count(n.id) != 0; };
        std::string shown;
        for (const ScriptGraph::Variable& v : g_.variables) {
            if (v.shown && v.type != FlowPin::Thing && v.type != FlowPin::List) shown += (shown.empty() ? "" : ", ") + v.name + " = " + literal(v.value, v.type);
        }
        line("local G = {properties = {" + shown + "}}");
        for (const ScriptGraph::Variable& v : g_.variables) {
            if (!v.shown && v.type != FlowPin::Thing && v.type != FlowPin::List) line("G." + v.name + " = " + literal(v.value, v.type));
            if (v.type == FlowPin::List) line("G." + v.name + " = {}");
        }
        if (marks_) line("local mark = _mark");
        block("local function text(v)\n  if math.type(v) == \"float\" then return string.format(\"%.6g\", v) end\n  return tostring(v)\nend");
        std::set<std::string> helpers;
        for (const Node& n : g_.nodes) {
            if (!reached(n)) continue;
            if (n.kind->helper[0] != 0 && helpers.insert(n.kind->helper).second) block(n.kind->helper);
            if (!is(n, "formula")) continue;
            node_ = n.id;
            std::string formula = word(n, 0);
            if (formula.empty()) fail(n.id, "the formula is empty");
            std::replace_if(formula.begin(), formula.end(), [](char c) { return static_cast<unsigned char>(c) < 32; }, ' ');
            if (helpers.insert("formula").second) line("local formula = {}");
            line("function formula.f" + std::to_string(n.id) + "(a, b, c) return " + formula);
            line("end");
            node_ = 0;
        }
        line("");
        // Events of one kind are run in the order in which they were made.
        std::map<std::string, std::vector<int>> methods;
        for (const int root : roots_) {
            const Node& n = *g_.find(root);
            if (n.kind->role != FlowKind::Event) {
                unit(root, "_u" + std::to_string(root));
            } else if (is(n, "event")) {
                unit(root, word(n, 0));
            } else {
                methods[n.kind->code].push_back(root);
            }
            if (!code_.trouble.empty()) return;
        }
        for (const auto& [method, events] : methods) {
            if (events.size() == 1) {
                unit(events[0], method);
                continue;
            }
            for (const int e : events) unit(e, "_u" + std::to_string(e));
            node_ = 0;
            line("function G:" + method + "(v)");
            ++depth_;
            for (const int e : events) line("self:_u" + std::to_string(e) + "(v)");
            --depth_;
            line("end");
            line("");
        }
        node_ = 0;
        line("return G");
    }

    const ScriptGraph& g_;
    FlowTypes types_;
    bool marks_;
    FlowCode code_;
    int node_ = 0, depth_ = 0, first_ = 0;
    std::unordered_map<int, std::vector<const Link*>> in_, out_;
    std::vector<int> roots_;
    std::unordered_set<int> shared_, waits_;
    std::map<int, int> unit_;
    std::map<int, std::set<int>> calls_;
    std::set<std::pair<int, int>> kept_;
};

}  // namespace

ScriptGraph::Node* ScriptGraph::find(int id) {
    const auto it = std::find_if(nodes.begin(), nodes.end(), [&](const Node& n) { return n.id == id; });
    return it == nodes.end() ? nullptr : &*it;
}

const ScriptGraph::Link* ScriptGraph::into(int node, int input) const {
    const auto it = std::find_if(links.begin(), links.end(), [&](const Link& l) { return l.to == node && l.input == input; });
    return it == links.end() ? nullptr : &*it;
}

const ScriptGraph::Link* ScriptGraph::outOf(int node, int output) const {
    const auto it = std::find_if(links.begin(), links.end(), [&](const Link& l) { return l.from == node && l.output == output; });
    return it == links.end() ? nullptr : &*it;
}

const ScriptGraph::Variable* ScriptGraph::variable(const std::string& name) const {
    const auto it = std::find_if(variables.begin(), variables.end(), [&](const Variable& v) { return v.name == name; });
    return it == variables.end() ? nullptr : &*it;
}

int ScriptGraph::add(const std::string& kind, Vec2 where) {
    const FlowKind* k = flowKind(kind);
    if (k == nullptr || nodes.size() >= kMaxNodes) return 0;
    Node n;
    for (const Node& o : nodes) n.id = std::max(n.id, o.id);
    ++n.id;
    n.kind = k;
    n.at = where;
    for (const FlowPin& p : k->in) n.values.push_back(p.value);
    nodes.push_back(std::move(n));
    return nodes.back().id;
}

bool ScriptGraph::fits(FlowPin::Type from, FlowPin::Type to) {
    using P = FlowPin;
    if (from == P::Flow || to == P::Flow) return from == to;
    if (from == to || from == P::Any || to == P::Any || from == P::Like || to == P::Like || to == P::Text) return from != P::List || to != P::Text;
    if (to == P::Math || from == P::Math) return from == P::Number || from == P::Vector || to == P::Number || to == P::Vector;
    return (to == P::Vector && (from == P::Number || from == P::Thing)) || (to == P::Bool && from == P::Thing);
}

FlowTypes::FlowTypes(const ScriptGraph& graph) : graph_(graph) {
    for (const ScriptGraph::Node& n : graph.nodes) nodes_.emplace(n.id, &n);
    for (const ScriptGraph::Link& l : graph.links) in_[l.to].push_back(&l);
}

FlowPin::Type FlowTypes::own(const ScriptGraph::Node& n) {
    if (const auto it = known_.find(n.id); it != known_.end()) return it->second;
    known_[n.id] = FlowPin::Any;
    const auto links = in_.find(n.id);
    FlowPin::Type result = FlowPin::Any;
    bool math = false;
    for (std::size_t i = 0; i < n.kind->in.size(); ++i) {
        const FlowPin& p = n.kind->in[i];
        if (p.hint == FlowPin::Variable) {
            const ScriptGraph::Variable* v = n.values[i].is_string() ? graph_.variable(n.values[i].get<std::string>()) : nullptr;
            return known_[n.id] = v != nullptr ? v->type : FlowPin::Any;
        }
        if (p.type != FlowPin::Math && p.type != FlowPin::Like) continue;
        math = math || p.type == FlowPin::Math;
        if (links == in_.end()) continue;
        for (const ScriptGraph::Link* l : links->second) {
            if (l->input != static_cast<int>(i)) continue;
            const FlowPin::Type t = of(*nodes_.at(l->from), l->output, true);
            if (result == FlowPin::Any || (t == FlowPin::Vector && result == FlowPin::Number)) result = t;
        }
    }
    if (math && result != FlowPin::Vector) result = FlowPin::Number;
    return known_[n.id] = result;
}

FlowPin::Type FlowTypes::of(const ScriptGraph::Node& n, int pin, bool output) {
    const FlowPin::Type t = (output ? n.kind->out : n.kind->in)[at(pin)].type;
    return t == FlowPin::Math || t == FlowPin::Like ? own(n) : t;
}

FlowPin::Type ScriptGraph::type(int node, int pin, bool output) const {
    const Node* n = find(node);
    return n == nullptr ? FlowPin::Any : FlowTypes(*this).of(*n, pin, output);
}

namespace {

// An input that takes its type from its wires takes anything that its kind allows.
bool takes(const ScriptGraph::Node& n, const FlowPin& p) {
    return p.type == FlowPin::Math || (p.type == FlowPin::Like && std::none_of(n.kind->in.begin(), n.kind->in.end(), [](const FlowPin& q) { return q.hint == FlowPin::Variable; }));
}

}  // namespace

bool ScriptGraph::connect(int from, int output, int to, int input) {
    const Node *a = find(from), *b = find(to);
    if (a == nullptr || b == nullptr || from == to || output < 0 || input < 0 || at(output) >= a->kind->out.size() || at(input) >= b->kind->in.size()) return false;
    const FlowPin &o = a->kind->out[at(output)], &i = b->kind->in[at(input)];
    if (i.fixed) return false;
    FlowTypes types(*this);
    if (!fits(types.of(*a, output, true), takes(*b, i) ? i.type : types.of(*b, input, false))) return false;
    if (o.type == FlowPin::Flow) {
        std::erase_if(links, [&](const Link& l) { return l.from == from && l.output == output; });
    } else {
        // Values must not depend on themselves. Steps may, as they are done one after another.
        std::vector<int> open{from};
        std::set<int> seen;
        while (!open.empty()) {
            const int id = open.back();
            open.pop_back();
            if (!seen.insert(id).second || find(id)->kind->role != FlowKind::Value) continue;
            if (id == to) return false;
            for (const Link& l : links) if (l.to == id) open.push_back(l.from);
        }
        std::erase_if(links, [&](const Link& l) { return l.to == to && l.input == input; });
    }
    links.push_back({from, output, to, input});
    return true;
}

void ScriptGraph::remove(int id) {
    std::erase_if(links, [&](const Link& l) { return l.from == id || l.to == id; });
    std::erase_if(nodes, [&](const Node& n) { return n.id == id; });
}

bool ScriptGraph::tidy() {
    const std::size_t before = links.size();
    std::unordered_map<int, const Node*> byId;
    for (const Node& n : nodes) byId.emplace(n.id, &n);
    std::erase_if(links, [&](const Link& l) {
        const auto a = byId.find(l.from), b = byId.find(l.to);
        if (a == byId.end() || b == byId.end() || l.from == l.to || l.output < 0 || l.input < 0) return true;
        return at(l.output) >= a->second->kind->out.size() || at(l.input) >= b->second->kind->in.size() || b->second->kind->in[at(l.input)].fixed;
    });
    // One value for each input, and one way on from each flow.
    std::set<std::pair<int, int>> full, left;
    std::erase_if(links, [&](const Link& l) {
        const bool flow = byId.at(l.from)->kind->out[at(l.output)].type == FlowPin::Flow;
        return flow ? !left.insert({l.from, l.output}).second : !full.insert({l.to, l.input}).second;
    });
    // Values must not depend on themselves. 1: being looked at, 2: fine.
    std::unordered_map<int, std::vector<std::size_t>> in;
    for (std::size_t i = 0; i < links.size(); ++i) in[links[i].to].push_back(i);
    std::unordered_map<int, int> state;
    std::set<std::size_t> circles;
    const auto visit = [&](const auto& again, int id) -> void {
        state[id] = 1;
        for (const std::size_t i : in[id]) {
            const int from = links[i].from;
            if (byId.at(from)->kind->role != FlowKind::Value) continue;
            if (state[from] == 1) circles.insert(i);
            else if (state[from] == 0) again(again, from);
        }
        state[id] = 2;
    };
    for (const Node& n : nodes) if (n.kind->role == FlowKind::Value && state[n.id] == 0) visit(visit, n.id);
    std::size_t index = 0;
    std::erase_if(links, [&](const Link&) { return circles.count(index++) != 0; });
    // Each wire that goes may change what others carry.
    for (bool more = true; more;) {
        std::vector<Link> good;
        FlowTypes types(*this);
        for (const Link& l : links) {
            const Node &a = *byId.at(l.from), &b = *byId.at(l.to);
            const FlowPin& i = b.kind->in[at(l.input)];
            if (fits(types.of(a, l.output, true), takes(b, i) ? i.type : types.of(b, l.input, false))) good.push_back(l);
        }
        more = good.size() != links.size();
        links = std::move(good);
    }
    return links.size() != before;
}

bool ScriptGraph::isName(const std::string& name) {
    if (name.empty() || name.size() > 60 || name[0] == '_' || (name[0] >= '0' && name[0] <= '9') || taken().count(name) != 0) return false;
    return std::all_of(name.begin(), name.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'; });
}

namespace {
constexpr std::array<std::pair<const char*, FlowPin::Type>, 6> kVariableTypes{{{"number", FlowPin::Number}, {"bool", FlowPin::Bool}, {"text", FlowPin::Text}, {"vector", FlowPin::Vector}, {"thing", FlowPin::Thing}, {"list", FlowPin::List}}};
}

Json ScriptGraph::save() const {
    Json j;
    j["nodes"] = Json::array();
    for (const Node& n : nodes) {
        Json o{{"id", n.id}, {"kind", n.kind->name}, {"at", {std::round(n.at.x), std::round(n.at.y)}}};
        for (std::size_t i = 0; i < n.values.size(); ++i) {
            if (n.values[i] != n.kind->in[i].value) o["values"][n.kind->in[i].name] = n.values[i];
        }
        j["nodes"].push_back(std::move(o));
    }
    j["links"] = Json::array();
    for (const Link& l : links) {
        const Node &a = *find(l.from), &b = *find(l.to);
        j["links"].push_back({l.from, pinName(a.kind->out[at(l.output)], true), l.to, pinName(b.kind->in[at(l.input)], false)});
    }
    j["variables"] = Json::array();
    for (const Variable& v : variables) {
        const auto t = std::find_if(kVariableTypes.begin(), kVariableTypes.end(), [&](const auto& k) { return k.second == v.type; });
        j["variables"].push_back({{"name", v.name}, {"type", t->first}, {"value", v.value}, {"shown", v.shown}});
    }
    return j;
}

bool ScriptGraph::load(const Json& json, std::string* trouble) {
    nodes.clear();
    links.clear();
    variables.clear();
    std::string wrong;
    const auto text = [](const Json& j, const char* key) { return j.is_object() && j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string(); };
    const auto whole = [](const Json& j) { return j.is_number_integer() ? static_cast<int>(std::clamp<std::int64_t>(j.get<std::int64_t>(), 0, 1 << 30)) : 0; };
    const auto pin = [](const std::vector<FlowPin>& pins, const Json& name, bool output) {
        for (std::size_t i = 0; name.is_string() && i < pins.size(); ++i) {
            if (name.get_ref<const std::string&>() == pinName(pins[i], output)) return static_cast<int>(i);
        }
        return -1;
    };
    if (!json.is_object()) wrong = "the file";
    if (const auto list = json.find("variables"); json.is_object() && list != json.end() && list->is_array()) {
        for (const Json& j : *list) {
            const std::string name = text(j, "name"), type = text(j, "type");
            const auto t = std::find_if(kVariableTypes.begin(), kVariableTypes.end(), [&](const auto& k) { return type == k.first; });
            if (t == kVariableTypes.end() || !isName(name) || variable(name) != nullptr || variables.size() >= kMaxVariables) {
                wrong = "variable \"" + name + "\"";
                continue;
            }
            Variable v{name, t->second, nullptr, !j.contains("shown") || j["shown"] != false};
            if (const auto value = j.find("value"); value != j.end() && simple(*value)) v.value = *value;
            variables.push_back(std::move(v));
        }
    }
    if (const auto list = json.find("nodes"); json.is_object() && list != json.end() && list->is_array()) {
        std::unordered_set<int> ids;
        for (const Json& j : *list) {
            const std::string kind = text(j, "kind");
            const int id = j.is_object() && j.contains("id") ? whole(j["id"]) : 0;
            const FlowKind* k = flowKind(kind);
            if (k == nullptr || id <= 0 || nodes.size() >= kMaxNodes || !ids.insert(id).second) {
                wrong = "node \"" + kind + "\"";
                continue;
            }
            Node n{id, k, {}, {}};
            for (const FlowPin& p : k->in) n.values.push_back(p.value);
            if (const auto where = j.find("at"); where != j.end() && where->is_array() && where->size() == 2 && (*where)[0].is_number() && (*where)[1].is_number()) {
                const double x = (*where)[0].get<double>(), y = (*where)[1].get<double>();
                if (std::fabs(x) < 1e6 && std::fabs(y) < 1e6) n.at = {static_cast<float>(x), static_cast<float>(y)};
            }
            if (const auto values = j.find("values"); values != j.end() && values->is_object()) {
                for (std::size_t i = 0; i < n.values.size(); ++i) {
                    const auto v = values->find(k->in[i].name);
                    if (v == values->end()) continue;
                    if (simple(*v)) n.values[i] = *v;
                    else wrong = "a value of \"" + kind + "\"";
                }
            }
            nodes.push_back(std::move(n));
        }
    }
    if (const auto list = json.find("links"); json.is_object() && list != json.end() && list->is_array()) {
        if (list->size() > kMaxNodes * 8) wrong = "too many links";
        else for (const Json& j : *list) {
            const bool form = j.is_array() && j.size() == 4;
            const Node* a = form ? find(whole(j[0])) : nullptr;
            const Node* b = form ? find(whole(j[2])) : nullptr;
            if (a == nullptr || b == nullptr) wrong = "a wire";
            else links.push_back({a->id, pin(a->kind->out, j[1], true), b->id, pin(b->kind->in, j[3], false)});
        }
        if (tidy()) wrong = "a wire";
    }
    if (trouble != nullptr) *trouble = wrong;
    return wrong.empty();
}

FlowCode compileFlow(const ScriptGraph& graph, bool marks) { return Compiler(graph, marks).run(); }

}  // namespace orange
