// Scripts made of nodes: the canvas, the variables, and what goes on in them while the game runs.
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>

#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#include "editor/Editor.h"
#include "engine/core/Log.h"
#include "engine/runtime/IconsFontAwesome6.h"
#include "engine/core/Files.h"

namespace fs = std::filesystem;

namespace orange {
namespace {

constexpr float kWidth = 184;
constexpr float kHead = 24;
constexpr float kRow = 20;
const ImVec4 kDim(0.62f, 0.63f, 0.66f, 1);
const ImU32 kLive = IM_COL32(110, 220, 130, 255);

ImU32 pinColor(FlowPin::Type t) {
    switch (t) {
        case FlowPin::Flow: return IM_COL32(236, 236, 240, 255);
        case FlowPin::Number: return IM_COL32(120, 210, 140, 255);
        case FlowPin::Bool: return IM_COL32(236, 104, 96, 255);
        case FlowPin::Text: return IM_COL32(232, 130, 200, 255);
        case FlowPin::Vector: return IM_COL32(240, 200, 90, 255);
        case FlowPin::Thing: return IM_COL32(96, 176, 245, 255);
        case FlowPin::List: return IM_COL32(90, 205, 210, 255);
        default: return IM_COL32(165, 168, 178, 255);
    }
}

ImU32 headColor(const FlowKind& k) {
    switch (k.role) {
        case FlowKind::Event: return IM_COL32(150, 52, 44, 255);
        case FlowKind::Control: return IM_COL32(92, 94, 104, 255);
        case FlowKind::Action: return IM_COL32(44, 84, 128, 255);
        case FlowKind::Value: return IM_COL32(46, 98, 66, 255);
        default: return IM_COL32(112, 96, 36, 255);
    }
}

bool sees(const std::string& text, const std::string& search) {
    const auto it = std::search(text.begin(), text.end(), search.begin(), search.end(), [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
    return it != text.end();
}

// The way in and the way on are in the head, everything else has a row of its own.
bool inHead(const std::vector<FlowPin>& pins) { return !pins.empty() && pins[0].type == FlowPin::Flow && pins[0].name[0] == 0; }
int rowOf(const FlowKind& k, int pin, bool output) {
    const int outs = static_cast<int>(k.out.size()) - (inHead(k.out) ? 1 : 0);
    return output ? pin - (inHead(k.out) ? 1 : 0) : outs + pin - (inHead(k.in) ? 1 : 0);
}
float heightOf(const ScriptGraph::Node& n) {
    if (n.kind->role == FlowKind::Remark) {
        const std::string text = n.values[0].is_string() ? n.values[0].get<std::string>() : "";
        return kHead + 12 + 16 * static_cast<float>(1 + std::min<std::ptrdiff_t>(std::count(text.begin(), text.end(), '\n') + static_cast<std::ptrdiff_t>(text.size() / 28), 30));
    }
    const int rows = rowOf(*n.kind, static_cast<int>(n.kind->in.size()), false);
    return kHead + static_cast<float>(rows) * kRow + (rows > 0 ? 8.0f : 2.0f);
}

std::string word(const Json& j) { return j.is_string() ? j.get<std::string>() : std::string(); }

std::string shown(const Json& v, FlowPin::Type type) {
    char text[96];
    if (v == "self" && (type == FlowPin::Thing || type == FlowPin::Vector)) return "this";
    if (v.is_number()) std::snprintf(text, sizeof text, "%.4g", v.get<double>());
    else if (v.is_boolean()) return v.get<bool>() ? "yes" : "no";
    else if (v.is_array() && v.size() == 3) std::snprintf(text, sizeof text, "%.3g %.3g %.3g", v[0].get<double>(), v[1].get<double>(), v[2].get<double>());
    else if (v.is_string()) return v.get<std::string>();
    else return type == FlowPin::Bool ? "no" : (type == FlowPin::Number ? "0" : "-");
    return text;
}

// Components with their settings, as scene files name them.
const std::map<std::string, std::vector<std::string>>& components() {
    static const std::map<std::string, std::vector<std::string>> all = [] {
        std::map<std::string, std::vector<std::string>> made;
        forEachType(OptionalComponents{}, [&]<class T>() {
            T c;
            Json j = Json::object();
            JsonWriter w{j};
            c.reflect(w);
            for (const auto& [name, value] : j.items()) made[T::kName].push_back(name);
        });
        return made;
    }();
    return all;
}

// A list to choose from, where anything else can be typed as well.
bool choice(const char* id, std::string& value, const std::vector<std::string>& options, bool own = false) {
    bool changed = false;
    if (!ImGui::BeginCombo(id, value.empty() ? "-" : value.c_str(), ImGuiComboFlags_HeightLarge)) return false;
    static std::string filter;
    if (ImGui::IsWindowAppearing()) {
        filter.clear();
        ImGui::SetKeyboardFocusHere();
    }
    ImGui::SetNextItemWidth(-1);
    const bool enter = ImGui::InputTextWithHint("##filter", own ? "Search, or type a name" : "Search", &filter, ImGuiInputTextFlags_EnterReturnsTrue);
    bool any = false;
    for (const std::string& o : options) {
        if (!filter.empty() && !sees(o, filter)) continue;
        if (ImGui::Selectable(o.c_str(), o == value) || (enter && !any)) {
            value = o;
            changed = true;
        }
        any = true;
    }
    if (own && !any && !filter.empty() && (ImGui::Selectable(filter.c_str()) || enter)) {
        value = filter;
        changed = true;
    }
    if (enter) ImGui::CloseCurrentPopup();
    ImGui::EndCombo();
    return changed;
}

constexpr std::array<std::pair<const char*, FlowPin::Type>, 6> kTypes{{{"Number", FlowPin::Number}, {"Yes or no", FlowPin::Bool}, {"Text", FlowPin::Text}, {"Vector", FlowPin::Vector}, {"Thing", FlowPin::Thing}, {"List", FlowPin::List}}};

Json restOf(FlowPin::Type t) {
    switch (t) {
        case FlowPin::Number: return 0;
        case FlowPin::Bool: return false;
        case FlowPin::Text: return "";
        case FlowPin::Vector: return Json::array({0, 0, 0});
        default: return nullptr;
    }
}

}  // namespace

void Editor::openFlow(const std::string& path) {
    if (path != flow_.path) {
        if (flowDirty()) saveFlow();
        std::ifstream in(world_.assets.resolve(path), std::ios::binary);
        const Json j = Json::parse(in, nullptr, false);
        flow_ = {};
        std::string wrong;
        if (!in || j.is_discarded() || !flow_.graph.load(j, &wrong)) ORANGE_WARN("%s: %s", path.c_str(), wrong.empty() ? "cannot be read" : ("left out " + wrong).c_str());
        if (!fs::exists(world_.assets.resolve(path))) return;
        flow_.path = path;
        flow_.saved = flow_.last = flow_.graph.save();
        flow_.code = compileFlow(flow_.graph);
    }
    showPanel("Script nodes");
}

void Editor::saveFlow() {
    if (!flowDirty()) return;
    const fs::path path = world_.assets.resolve(flow_.path), temp = path.string() + ".tmp";
    {
        std::ofstream out(temp);
        out << flow_.last.dump(1) << '\n';
        if (!out.flush()) {
            ORANGE_ERROR("Cannot write %s", flow_.path.c_str());
            return;
        }
    }
    std::error_code ec;
    replaceFile(temp, path, ec);
    if (ec) ORANGE_ERROR("Cannot write %s", flow_.path.c_str());
    else flow_.saved = flow_.last;
}

void Editor::flowEdited() {
    Json now = flow_.graph.save();
    if (now == flow_.last) return;
    const ImGuiID active = ImGui::GetActiveID();
    if (active == 0 || active != flow_.editing) {
        flow_.undo.push_back(flow_.last);
        if (flow_.undo.size() > 200) flow_.undo.erase(flow_.undo.begin());
        flow_.redo.clear();
    }
    flow_.editing = active;
    flow_.last = std::move(now);
    flow_.code = compileFlow(flow_.graph);
}

bool Editor::editFlow(const std::function<bool(ScriptGraph&)>& change) {
    if (flow_.path.empty()) return false;
    ScriptGraph g = flow_.graph;
    if (!change(g)) return false;
    g.tidy();
    flow_.graph = std::move(g);
    flowEdited();
    return true;
}

void Editor::flowStep(std::vector<Json>& from, std::vector<Json>& to) {
    if (from.empty()) return;
    to.push_back(flow_.last);
    flow_.last = std::move(from.back());
    from.pop_back();
    flow_.graph.load(flow_.last);
    flow_.editing = 0;
    flow_.code = compileFlow(flow_.graph);
    std::erase_if(flow_.picked, [&](int n) { return flow_.graph.find(n) == nullptr; });
}

int Editor::addFlowNode(const std::string& kind, Vec2 at, const std::string& variable) {
    int made = 0;
    const Wire wire = std::exchange(flow_.wire, {});
    editFlow([&](ScriptGraph& g) {
        made = g.add(kind, at);
        if (made == 0) return false;
        ScriptGraph::Node& n = *g.find(made);
        for (std::size_t i = 0; i < n.values.size(); ++i) {
            if (n.kind->in[i].hint == FlowPin::Variable) n.values[i] = !variable.empty() ? variable : (g.variables.empty() ? std::string() : g.variables[0].name);
            // Events have names of their own.
            if (n.kind->role == FlowKind::Event && n.kind->in[i].hint == FlowPin::Event) {
                const auto there = [&](const std::string& name) { return g.variable(name) != nullptr || std::any_of(g.nodes.begin(), g.nodes.end(), [&](const ScriptGraph::Node& o) { return o.id != made && o.kind == n.kind && o.values[i] == name; }); };
                const std::string stem = word(n.values[i]);
                std::string name = stem;
                for (int k = 2; there(name); ++k) name = stem + std::to_string(k);
                n.values[i] = name;
            }
        }
        if (wire.node == 0) return true;
        if (!wire.output) n.at.x -= kWidth;
        // Where it fits best: the same type first.
        const ScriptGraph::Node& other = *g.find(wire.node);
        const FlowPin::Type t = g.type(other.id, wire.pin, wire.output);
        const std::vector<FlowPin>& pins = wire.output ? n.kind->in : n.kind->out;
        for (const bool exact : {true, false}) {
            for (int i = 0; i < static_cast<int>(pins.size()); ++i) {
                if (exact && g.type(made, i, !wire.output) != t) continue;
                if (wire.output ? g.connect(other.id, wire.pin, made, i) : g.connect(made, i, other.id, wire.pin)) return true;
            }
        }
        return true;
    });
    if (made != 0) flow_.picked = {made};
    return made;
}

// Chosen nodes as text, so that they can go into another script, or into a message.
std::string Editor::copyFlow() const {
    ScriptGraph some;
    for (const ScriptGraph::Node& n : flow_.graph.nodes) {
        if (std::find(flow_.picked.begin(), flow_.picked.end(), n.id) != flow_.picked.end()) some.nodes.push_back(n);
    }
    for (const ScriptGraph::Link& l : flow_.graph.links) {
        if (some.find(l.from) != nullptr && some.find(l.to) != nullptr) some.links.push_back(l);
    }
    for (const ScriptGraph::Variable& v : flow_.graph.variables) {
        const bool used = std::any_of(some.nodes.begin(), some.nodes.end(), [&](const ScriptGraph::Node& n) {
            for (std::size_t i = 0; i < n.values.size(); ++i) if (n.kind->in[i].hint == FlowPin::Variable && n.values[i] == v.name) return true;
            return false;
        });
        if (used) some.variables.push_back(v);
    }
    return some.nodes.empty() ? std::string() : some.save().dump();
}

bool Editor::pasteFlow(const std::string& text, Vec2 by) {
    ScriptGraph some;
    const Json j = text.size() < 4000000 ? Json::parse(text, nullptr, false) : Json();
    if (!j.is_object() || !j.contains("nodes")) return false;
    some.load(j);
    std::vector<int> made;
    editFlow([&](ScriptGraph& g) {
        for (const ScriptGraph::Variable& v : some.variables) if (g.variable(v.name) == nullptr && g.variables.size() < ScriptGraph::kMaxVariables) g.variables.push_back(v);
        std::map<int, int> ids;
        for (const ScriptGraph::Node& n : some.nodes) {
            const int id = g.add(n.kind->name, {n.at.x + by.x, n.at.y + by.y});
            if (id == 0) break;
            g.find(id)->values = n.values;
            ids[n.id] = id;
            made.push_back(id);
        }
        for (const ScriptGraph::Link& l : some.links) if (ids.count(l.from) != 0 && ids.count(l.to) != 0) g.links.push_back({ids[l.from], l.output, ids[l.to], l.input});
        return !made.empty();
    });
    if (!made.empty()) flow_.picked = made;
    return !made.empty();
}

bool Editor::flowShortcut(const std::string& action) {
    if (!flow_.focused || flow_.path.empty()) return false;
    if (action == "Undo") flowStep(flow_.undo, flow_.redo);
    else if (action == "Redo") flowStep(flow_.redo, flow_.undo);
    else if (action == "Save scene" && flowDirty()) saveFlow();
    else if (action == "Delete") {
        editFlow([&](ScriptGraph& g) {
            for (const int id : flow_.picked) g.remove(id);
            return !flow_.picked.empty();
        });
        flow_.picked.clear();
    } else if (action == "Copy") {
        if (const std::string text = copyFlow(); !text.empty()) ImGui::SetClipboardText(text.c_str());
    } else if (action == "Paste") {
        const char* text = ImGui::GetClipboardText();
        pasteFlow(text != nullptr ? text : "", {40, 40});
    } else if (action == "Duplicate") pasteFlow(copyFlow(), {40, 40});
    else if (action == "Frame selection") flow_.fit = true;
    else if (action == "Select all") {
        flow_.picked.clear();
        for (const ScriptGraph::Node& n : flow_.graph.nodes) flow_.picked.push_back(n.id);
    } else return false;
    return true;
}

void Editor::drawFlow() {
    flow_.focused = false;
    const bool visible = beginPanel("Script nodes", flowDirty() ? ImGuiWindowFlags_UnsavedDocument : 0);
    // While it is looked at, the game tells what it does.
    const Script* own = world_.scene.get<Script>(primary());
    const bool mine = own != nullptr && own->file == flow_.path;
    world_.scripts.watch(visible && playing() && !flow_.path.empty() ? flow_.path : std::string(), mine ? primary() : kNoEntity);
    if (!visible) return;
    flow_.focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (ImGui::GetActiveID() != flow_.editing) flow_.editing = 0;
    if (own != nullptr && !mine && fs::path(own->file).extension() == ".flow") {
        if (ImGui::Button("Of the selected object")) deferred_.push_back([this, file = own->file] { openFlow(file); });
        ImGui::SameLine();
    }
    if (flow_.path.empty()) {
        ImGui::TextDisabled("%s", "Scripts without writing: steps joined by wires. Create one in Assets, New, Script of nodes.");
        ImGui::End();
        return;
    }
    ImGui::BeginDisabled(!flowDirty());
    if (ImGui::Button(ICON_FA_FLOPPY_DISK)) saveFlow();
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s", "Save. A running game goes on with the new version");
    ImGui::SameLine();
    ImGui::BeginDisabled(flow_.undo.empty());
    if (ImGui::Button(ICON_FA_ROTATE_LEFT)) deferred_.push_back([this] { flowStep(flow_.undo, flow_.redo); });
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(flow_.redo.empty());
    if (ImGui::Button(ICON_FA_ROTATE_RIGHT)) deferred_.push_back([this] { flowStep(flow_.redo, flow_.undo); });
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(ICON_FA_CODE)) flow_.lua = !flow_.lua;
    ImGui::SetItemTooltip("%s", "The Lua that it becomes");
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(flow_.path.c_str());
    ImGui::SameLine(0, 16);
    const std::pair<int, std::string>* trouble = playing() ? world_.scripts.flowTrouble(flow_.path) : nullptr;
    const int wrong = !flow_.code.trouble.empty() ? flow_.code.troubleNode : (trouble != nullptr ? trouble->first : 0);
    if (!flow_.code.trouble.empty() || trouble != nullptr) {
        const std::string& why = !flow_.code.trouble.empty() ? flow_.code.trouble : trouble->second;
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 110, 90, 255));
        if (ImGui::Selectable((ICON_FA_TRIANGLE_EXCLAMATION "  " + why).c_str(), false, 0, ImVec2(std::max(ImGui::GetContentRegionAvail().x, 1.0f), 0)) && wrong != 0) {
            flow_.picked = {wrong};
            flow_.fit = true;
        }
        ImGui::PopStyleColor();
    } else if (flow_.code.idle > 0) {
        ImGui::TextColored(kDim, "%d steps that no event leads to", flow_.code.idle);
    } else if (playing()) {
        ImGui::TextColored(ImColor(kLive), "%s", mine ? "Live, of the selected object" : "Live, of all objects with this script");
    } else {
        ImGui::TextColored(kDim, "%zu nodes", flow_.graph.nodes.size());
    }

    std::function<bool(ScriptGraph&)> change;
    const float height = ImGui::GetContentRegionAvail().y;
    const ImVec2 size(std::max(160.0f, ImGui::GetContentRegionAvail().x - 288), height);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(20, 20, 22, 255));
    if (flow_.lua) {
        ImGui::PushFont(app_.monoFont, 14);
        ImGui::InputTextMultiline("##lua", &flow_.code.lua, size, ImGuiInputTextFlags_ReadOnly);
        ImGui::PopFont();
    } else {
        if (ImGui::BeginChild("canvas", size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove)) drawFlowCanvas(size, wrong, change);
        ImGui::EndChild();
    }
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::BeginChild("details", ImVec2(0, height), ImGuiChildFlags_Borders)) drawFlowDetails(change);
    ImGui::EndChild();
    if (change) editFlow(change);
    ImGui::End();
}

void Editor::drawFlowCanvas(const ImVec2& size, int wrong, std::function<bool(ScriptGraph&)>& change) {
    const ScriptGraph& graph = flow_.graph;
    FlowTypes types(graph);
    ImDrawList* list = ImGui::GetWindowDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    flow_.origin = origin;
    std::unordered_map<int, const ScriptGraph::Node*> byId;
    std::map<std::pair<int, int>, const ScriptGraph::Link*> into;
    std::set<std::pair<int, int>> leaves;
    for (const ScriptGraph::Node& n : graph.nodes) byId.emplace(n.id, &n);
    for (const ScriptGraph::Link& l : graph.links) {
        into.emplace(std::pair(l.to, l.input), &l);
        leaves.insert({l.from, l.output});
    }
    const auto picked = [&](int node) { return std::find(flow_.picked.begin(), flow_.picked.end(), node) != flow_.picked.end(); };
    if (flow_.fit && size.x > 200 && size.y > 60) {
        flow_.fit = false;
        ImVec2 lo(1e9f, 1e9f), hi(-1e9f, -1e9f);
        for (const ScriptGraph::Node& n : graph.nodes) {
            if (!flow_.picked.empty() && !picked(n.id)) continue;
            lo = ImVec2(std::min(lo.x, n.at.x), std::min(lo.y, n.at.y));
            hi = ImVec2(std::max(hi.x, n.at.x + kWidth), std::max(hi.y, n.at.y + heightOf(n)));
        }
        if (graph.nodes.empty()) lo = ImVec2(0, 0), hi = ImVec2(kWidth, 200);
        flow_.zoom = std::clamp(std::min((size.x - 50) / (hi.x - lo.x), (size.y - 50) / (hi.y - lo.y)), 0.25f, 1.0f);
        flow_.pan = ImVec2((size.x - (lo.x + hi.x) * flow_.zoom) / 2 - 8, (size.y - (lo.y + hi.y) * flow_.zoom) / 2 - 8);
    }
    ImGui::InvisibleButton("space", ImVec2(std::max(size.x - 16, 1.0f), std::max(size.y - 16, 1.0f)), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = io.MousePos;
    if (hovered && io.MouseWheel != 0) {
        const float zoom = std::clamp(flow_.zoom * std::pow(1.15f, io.MouseWheel), 0.25f, 2.0f);
        const ImVec2 p(mouse.x - origin.x, mouse.y - origin.y);
        flow_.pan = ImVec2(p.x - (p.x - flow_.pan.x) * zoom / flow_.zoom, p.y - (p.y - flow_.pan.y) * zoom / flow_.zoom);
        flow_.zoom = zoom;
    }
    if ((hovered || ImGui::IsItemActive()) && ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0)) flow_.pan = ImVec2(flow_.pan.x + io.MouseDelta.x, flow_.pan.y + io.MouseDelta.y);
    const float z = flow_.zoom;
    const auto at = [&](float x, float y) { return ImVec2(origin.x + flow_.pan.x + x * z, origin.y + flow_.pan.y + y * z); };
    const float grid = 24 * z * (z < 0.5f ? 4.0f : 1.0f);
    for (float x = std::fmod(flow_.pan.x, grid); x < size.x; x += grid) list->AddLine(ImVec2(origin.x + x, origin.y), ImVec2(origin.x + x, origin.y + size.y), IM_COL32(255, 255, 255, 8));
    for (float y = std::fmod(flow_.pan.y, grid); y < size.y; y += grid) list->AddLine(ImVec2(origin.x, origin.y + y), ImVec2(origin.x + size.x, origin.y + y), IM_COL32(255, 255, 255, 8));
    if (graph.nodes.size() < 3) list->AddText(ImVec2(origin.x + 6, origin.y + size.y - 34), IM_COL32(120, 122, 130, 255), "Right click or Space to add a node. Drag from a dot to connect.");

    const auto pin = [&](const ScriptGraph::Node& n, int i, bool output) {
        const bool head = i == 0 && inHead(output ? n.kind->out : n.kind->in);
        const float y = head ? kHead * 0.5f : kHead + 4 + (static_cast<float>(rowOf(*n.kind, i, output)) + 0.5f) * kRow;
        return at(n.at.x + (output ? kWidth : 0), n.at.y + y);
    };

    // What is under the mouse. The last one is drawn on top.
    int overNode = 0;
    Wire overPin;
    bool overValue = false;
    for (const ScriptGraph::Node& n : graph.nodes) {
        const ImVec2 a = at(n.at.x, n.at.y), b = at(n.at.x + kWidth, n.at.y + heightOf(n));
        const bool inside = mouse.x >= a.x && mouse.x < b.x && mouse.y >= a.y && mouse.y < b.y;
        if (inside) {
            overNode = n.id;
            overPin = {};
            overValue = false;
        }
        if (n.kind->role == FlowKind::Remark) continue;
        for (const bool output : {true, false}) {
            const std::vector<FlowPin>& pins = output ? n.kind->out : n.kind->in;
            for (int i = 0; i < static_cast<int>(pins.size()); ++i) {
                const ImVec2 p = pin(n, i, output);
                const FlowPin& kind = pins[static_cast<std::size_t>(i)];
                if (!kind.fixed && std::hypot(mouse.x - p.x, mouse.y - p.y) < std::max(11 * z, 7.0f)) {
                    overNode = n.id;
                    overPin = {n.id, i, output};
                    overValue = false;
                } else if (!output && inside && overPin.node == 0 && kind.type != FlowPin::Flow && into.count({n.id, i}) == 0 && std::fabs(mouse.y - p.y) < kRow * 0.5f * z && mouse.x > b.x - 92 * z) {
                    overPin = {n.id, i, false};
                    overValue = true;
                }
            }
        }
    }
    const Wire target = overValue ? Wire{} : overPin;
    if (!hovered && !ImGui::IsItemActive()) overNode = 0;

    // How lately something was done, from 1 down to 0.
    const auto& watched = world_.scripts.watchedNodes();
    const auto fresh = [&](int node) {
        if (!playing()) return 0.0f;
        const auto it = watched.find(node);
        return it == watched.end() || it->second.tick > world_.ticks ? 0.0f : std::max(0.0f, 1 - static_cast<float>(world_.ticks - it->second.tick) / 30);
    };
    const auto mixed = [](ImU32 from, ImU32 to, float t) { return ImGui::ColorConvertFloat4ToU32(ImLerp(ImGui::ColorConvertU32ToFloat4(from), ImGui::ColorConvertU32ToFloat4(to), t)); };
    const auto wire = [&](const ImVec2& a, const ImVec2& b, ImU32 color, float width) {
        const float bend = std::clamp(std::fabs(b.x - a.x) * 0.5f, 24 * z, 120 * z);
        list->AddBezierCubic(a, ImVec2(a.x + bend, a.y), ImVec2(b.x - bend, b.y), b, color, width);
    };
    for (const ScriptGraph::Link& l : graph.links) {
        const ScriptGraph::Node &a = *byId.at(l.from), &b = *byId.at(l.to);
        const FlowPin::Type t = types.of(a, l.output, true);
        const bool flows = t == FlowPin::Flow, chosen = picked(l.from) || picked(l.to);
        const float hot = flows ? std::min(fresh(l.from), fresh(l.to)) : 0;
        wire(pin(a, l.output, true), pin(b, l.input, false), chosen ? kAccent : mixed((pinColor(t) & 0x00FFFFFFu) | 0xB0000000u, kLive, hot), (chosen || hot > 0 ? 3.0f : (flows ? 2.6f : 1.8f)) * std::max(z, 0.6f));
    }

    ImGui::PushFont(nullptr, std::max(14 * z, 4.0f));
    const bool words = z > 0.4f;
    const auto text = [&](const ImVec2& p, ImU32 color, const std::string& what, float width, bool right = false) {
        const float w = ImGui::CalcTextSize(what.c_str()).x;
        list->PushClipRect(p, ImVec2(p.x + width, p.y + 20 * z), true);
        list->AddText(ImVec2(right ? std::max(p.x, p.x + width - w) : p.x, p.y), color, what.c_str());
        list->PopClipRect();
    };
    for (const ScriptGraph::Node& n : graph.nodes) {
        const float h = heightOf(n);
        const ImVec2 a = at(n.at.x, n.at.y), b = at(n.at.x + kWidth, n.at.y + h);
        if (b.x < origin.x || b.y < origin.y || a.x > origin.x + size.x || a.y > origin.y + size.y) continue;
        const bool note = n.kind->role == FlowKind::Remark;
        const float hot = fresh(n.id);
        list->AddRectFilled(a, b, note ? IM_COL32(70, 62, 30, 235) : IM_COL32(44, 45, 50, 245), 6 * z);
        list->AddRectFilled(a, ImVec2(b.x, a.y + kHead * z), headColor(*n.kind), 6 * z, h > kHead + 3 ? ImDrawFlags_RoundCornersTop : 0);
        const ImU32 edge = n.id == wrong ? IM_COL32(255, 80, 60, 255) : (picked(n.id) ? kAccent : (overNode == n.id ? IM_COL32(180, 182, 190, 255) : mixed(IM_COL32(74, 76, 84, 255), kLive, hot)));
        list->AddRect(a, b, edge, 6 * z, 0, picked(n.id) || n.id == wrong || hot > 0 ? 2.0f : 1.0f);
        if (words) {
            std::string title = n.kind->label;
            for (std::size_t i = 0; i < n.values.size(); ++i) {
                const FlowPin::Hint hint = n.kind->in[i].hint;
                if (hint == FlowPin::Variable || hint == FlowPin::Event || ((hint == FlowPin::Key || hint == FlowPin::Action) && n.kind->role == FlowKind::Event)) title += (n.kind->in[i].hint == FlowPin::Variable ? " " : ": ") + word(n.values[i]);
            }
            text(ImVec2(a.x + (inHead(n.kind->in) ? 14 : 8) * z, a.y + 4 * z), IM_COL32(240, 240, 244, 255), title, (kWidth - 28) * z);
            if (note) list->AddText(nullptr, 0, ImVec2(a.x + 8 * z, a.y + (kHead + 5) * z), IM_COL32(232, 226, 200, 255), word(n.values[0]).c_str(), nullptr, (kWidth - 16) * z);
        }
        if (note) continue;
        for (const bool output : {true, false}) {
            const std::vector<FlowPin>& pins = output ? n.kind->out : n.kind->in;
            for (int i = 0; i < static_cast<int>(pins.size()); ++i) {
                const FlowPin& p = pins[static_cast<std::size_t>(i)];
                const FlowPin::Type t = types.of(n, i, output);
                const ImVec2 c = pin(n, i, output);
                const bool linked = output ? leaves.count({n.id, i}) != 0 : into.count({n.id, i}) != 0;
                const bool over = target.node == n.id && target.pin == i && target.output == output;
                if (!p.fixed) {
                    const float r = (over ? 6.5f : 4.5f) * z;
                    if (p.type == FlowPin::Flow) {
                        list->AddTriangleFilled(ImVec2(c.x - r, c.y - r * 1.2f), ImVec2(c.x + r * 1.2f, c.y), ImVec2(c.x - r, c.y + r * 1.2f), pinColor(t));
                        if (!linked) list->AddTriangleFilled(ImVec2(c.x - r * 0.5f, c.y - r * 0.55f), ImVec2(c.x + r * 0.45f, c.y), ImVec2(c.x - r * 0.5f, c.y + r * 0.55f), IM_COL32(30, 30, 34, 255));
                    } else {
                        list->AddCircleFilled(c, r, pinColor(t));
                        if (!linked) list->AddCircleFilled(c, r * 0.58f, IM_COL32(30, 30, 34, 255));
                    }
                }
                if (!words || p.name[0] == 0) continue;
                const float w = ImGui::CalcTextSize(p.name).x;
                list->AddText(ImVec2(output ? c.x - 10 * z - w : c.x + 10 * z, c.y - 8 * z), IM_COL32(205, 206, 212, 255), p.name);
                if (output) {
                    // What came out of it last.
                    const auto it = playing() ? watched.find(n.id) : watched.end();
                    std::size_t k = 0;
                    for (int o = 0; o < i; ++o) k += pins[static_cast<std::size_t>(o)].type != FlowPin::Flow;
                    if (it != watched.end() && p.type != FlowPin::Flow && k < it->second.values.size() && it->second.values[k] != "nil") text(ImVec2(a.x + 8 * z, c.y - 8 * z), kLive, it->second.values[k], (kWidth - 26) * z - w);
                    continue;
                }
                if (linked || p.type == FlowPin::Flow) continue;
                const Json& v = n.values[static_cast<std::size_t>(i)];
                const bool warm = overValue && overPin.node == n.id && overPin.pin == i;
                const float left = std::max(b.x - 90 * z, c.x + 16 * z + w);
                list->AddRectFilled(ImVec2(left, c.y - 8 * z), ImVec2(b.x - 8 * z, c.y + 8 * z), warm ? IM_COL32(74, 76, 84, 255) : IM_COL32(30, 31, 35, 255), 3 * z);
                text(ImVec2(left + 4 * z, c.y - 8 * z), IM_COL32(225, 226, 230, 255), shown(v, t), b.x - 12 * z - left - 4 * z, v.is_number());
            }
        }
    }
    ImGui::PopFont();

    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        flow_.moved = false;
        if (target.node != 0) {
            flow_.wire = target;
            // What is connected already comes off.
            const auto l = target.output ? into.end() : into.find({target.node, target.pin});
            if (l != into.end()) {
                flow_.wire = {l->second->from, l->second->output, true};
                change = [k = *l->second](ScriptGraph& g) { return std::erase_if(g.links, [&](const ScriptGraph::Link& o) { return o.from == k.from && o.output == k.output && o.to == k.to && o.input == k.input; }) > 0; };
            }
        } else if (overValue) {
            const Json& v = byId.at(overPin.node)->values[static_cast<std::size_t>(overPin.pin)];
            if (v.is_number()) flow_.turn = overPin;
            if (v.is_boolean()) {
                change = [t = overPin, on = !v.get<bool>()](ScriptGraph& g) {
                    g.find(t.node)->values[static_cast<std::size_t>(t.pin)] = on;
                    return true;
                };
            }
            if (!picked(overNode)) flow_.picked = {overNode};
        } else if (overNode != 0) {
            if (io.KeyShift || io.KeyCtrl) {
                if (picked(overNode)) std::erase(flow_.picked, overNode);
                else flow_.picked.push_back(overNode);
            } else if (!picked(overNode)) {
                flow_.picked = {overNode};
            }
            flow_.drag = true;
        } else {
            if (!io.KeyShift) flow_.picked.clear();
            flow_.box = true;
            flow_.boxStart = mouse;
        }
    }
    if (flow_.turn.node != 0) {
        const auto n = byId.find(flow_.turn.node);
        if (n == byId.end() || !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            flow_.turn = {};
        } else if (io.MouseDelta.x != 0) {
            const double now = n->second->values[static_cast<std::size_t>(flow_.turn.pin)].get<double>();
            const double next = now + static_cast<double>(io.MouseDelta.x) * std::max(std::fabs(now), 0.1) / 120 * (io.KeyShift ? 0.1 : 1);
            change = [t = flow_.turn, next](ScriptGraph& g) {
                g.find(t.node)->values[static_cast<std::size_t>(t.pin)] = next;
                return true;
            };
        }
    }
    if (flow_.drag && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3)) {
        flow_.moved = true;
        for (const int id : flow_.picked) {
            if (ScriptGraph::Node* n = flow_.graph.find(id)) n->at = {n->at.x + io.MouseDelta.x / z, n->at.y + io.MouseDelta.y / z};
        }
    }
    if (flow_.box) {
        const ImVec2 lo(std::min(mouse.x, flow_.boxStart.x), std::min(mouse.y, flow_.boxStart.y)), hi(std::max(mouse.x, flow_.boxStart.x), std::max(mouse.y, flow_.boxStart.y));
        list->AddRectFilled(lo, hi, IM_COL32(255, 138, 30, 30));
        list->AddRect(lo, hi, IM_COL32(255, 138, 30, 180));
        for (const ScriptGraph::Node& n : graph.nodes) {
            const ImVec2 a = at(n.at.x, n.at.y), b = at(n.at.x + kWidth, n.at.y + heightOf(n));
            if (a.x < hi.x && b.x > lo.x && a.y < hi.y && b.y > lo.y && !picked(n.id) && std::hypot(hi.x - lo.x, hi.y - lo.y) > 4) flow_.picked.push_back(n.id);
        }
    }
    bool open = false;
    if (flow_.wire.node != 0) {
        const auto n = byId.find(flow_.wire.node);
        if (n == byId.end()) {
            flow_.wire = {};
        } else if (!ImGui::IsPopupOpen("add")) {
            const ImVec2 from = pin(*n->second, flow_.wire.pin, flow_.wire.output);
            wire(flow_.wire.output ? from : mouse, flow_.wire.output ? mouse : from, kAccent, 2.5f);
            if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                if (target.node != 0 && target.output != flow_.wire.output) {
                    const Wire a = flow_.wire.output ? flow_.wire : target, b = flow_.wire.output ? target : flow_.wire;
                    change = [a, b](ScriptGraph& g) { return g.connect(a.node, a.pin, b.node, b.pin); };
                    flow_.wire = {};
                } else if (overNode == 0 && hovered && std::hypot(mouse.x - from.x, mouse.y - from.y) > 30) {
                    open = true;  // Into nothing: what should be there?
                } else {
                    flow_.wire = {};
                }
            }
        }
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (flow_.drag && flow_.moved) flowEdited();
        flow_.drag = flow_.box = false;
    }
    if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) open = true;
    if (flow_.focused && !io.WantTextInput && hovered && ImGui::IsKeyPressed(ImGuiKey_Space, false)) open = true;
    if (open) {
        flow_.addAt = ImVec2((mouse.x - origin.x - flow_.pan.x) / z, (mouse.y - origin.y - flow_.pan.y) / z);
        flow_.search.clear();
        ImGui::OpenPopup("add");
    }
    ImGui::SetNextWindowSizeConstraints(ImVec2(240, 0), ImVec2(280, 420));
    if (ImGui::BeginPopup("add")) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(-1);
        const bool enter = ImGui::InputTextWithHint("##search", "Search nodes", &flow_.search, ImGuiInputTextFlags_EnterReturnsTrue);
        const auto from = byId.find(flow_.wire.node);
        const FlowPin::Type t = from != byId.end() ? types.of(*from->second, flow_.wire.pin, flow_.wire.output) : FlowPin::Any;
        const auto joins = [&](const FlowKind& k) {
            if (from == byId.end()) return true;
            const std::vector<FlowPin>& pins = flow_.wire.output ? k.in : k.out;
            return std::any_of(pins.begin(), pins.end(), [&](const FlowPin& p) { return !p.fixed && (flow_.wire.output ? ScriptGraph::fits(t, p.type) : ScriptGraph::fits(p.type, t)); });
        };
        std::string group;
        bool done = false;
        bool first = true;
        const auto option = [&](const FlowKind& k, const std::string& label, const std::string& variable) {
            if (done || (!flow_.search.empty() && !sees(label, flow_.search) && !sees(k.group, flow_.search)) || !joins(k)) return;
            if (group != k.group) ImGui::TextColored(kDim, "%s", (group = k.group).c_str());
            const bool take = ImGui::Selectable(label.c_str()) || (enter && first);
            if (k.tip[0] != 0) ImGui::SetItemTooltip("%s", k.tip);
            first = false;
            if (!take) return;
            done = true;
            addFlowNode(k.name, {flow_.addAt.x, flow_.addAt.y}, variable);
            ImGui::CloseCurrentPopup();
        };
        for (const FlowKind& k : flowKinds()) {
            if (done) break;  // The graph has changed.
            const bool many = std::any_of(k.in.begin(), k.in.end(), [](const FlowPin& p) { return p.hint == FlowPin::Variable; });
            if (!many) option(k, k.label, "");
            else for (std::size_t i = 0; !done && i < flow_.graph.variables.size(); ++i) option(k, std::string(k.label) + " " + flow_.graph.variables[i].name, flow_.graph.variables[i].name);
        }
        ImGui::EndPopup();
    } else if (!open && flow_.wire.node != 0 && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        flow_.wire = {};
    }
}

// Something to edit a value with, by what it is.
bool Editor::flowValue(Json& v, FlowPin::Type type, FlowPin::Hint hint, const std::string& beside) {
    std::string text = word(v);
    const auto take = [&](bool changed) {
        if (changed) v = text;
        return changed;
    };
    switch (hint) {
        case FlowPin::Variable: {
            std::vector<std::string> names;
            for (const ScriptGraph::Variable& o : flow_.graph.variables) names.push_back(o.name);
            return take(choice("##v", text, names));
        }
        case FlowPin::Key: {
            static const std::vector<std::string> keys = [] {
                std::vector<std::string> all{"space", "shift", "ctrl", "return", "tab", "up", "down", "left", "right"};
                for (char c = 'a'; c <= 'z'; ++c) all.emplace_back(1, c);
                for (char c = '0'; c <= '9'; ++c) all.emplace_back(1, c);
                std::erase_if(all, [](const std::string& k) { return Input::scancode(k) == 0; });
                return all;
            }();
            if (!choice("##v", text, keys, true)) return false;
            if (Input::scancode(text) == 0) ORANGE_WARN("There is no key \"%s\"", text.c_str());
            return take(true);
        }
        case FlowPin::Action: {
            std::vector<std::string> names;
            for (const auto& [name, controls] : world_.input.actions) names.push_back(name);
            return take(choice("##v", text, names, true));
        }
        case FlowPin::Axis: return take(choice("##v", text, {"horizontal", "vertical", "look_x", "look_y"}));
        case FlowPin::Curve: return take(choice("##v", text, {"linear", "smooth", "in", "out", "back", "bounce"}));
        case FlowPin::Component: {
            std::vector<std::string> names;
            for (const auto& [name, fields] : components()) names.push_back(name);
            return take(choice("##v", text, names));
        }
        case FlowPin::Field: {
            const auto it = components().find(beside);
            return take(choice("##v", text, it != components().end() ? it->second : std::vector<std::string>{}, true));
        }
        case FlowPin::Sound: return take(assetPicker("##v", text, FieldKind::Sound));
        case FlowPin::Prefab: return take(assetPicker("##v", text, FieldKind::Thing));
        case FlowPin::Scene: {
            if (ImGui::GetID("##v") == 0) return false;
            static std::vector<std::string> scenes;
            static double looked = -10;
            if (ImGui::GetTime() - looked > 2) {
                looked = ImGui::GetTime();
                scenes.clear();
                std::error_code ec;
                for (fs::recursive_directory_iterator it(project_.root, fs::directory_options::skip_permission_denied, ec), end; it != end && !ec; it.increment(ec)) {
                    if (it->path().filename().string()[0] == '.') it.disable_recursion_pending();
                    else if (it->path().extension() == ".scene") scenes.push_back(it->path().lexically_relative(project_.root).generic_string());
                }
                std::sort(scenes.begin(), scenes.end());
            }
            return take(choice("##v", text, scenes, true));
        }
        case FlowPin::Note: return take(ImGui::InputTextMultiline("##v", &text, ImVec2(-1, 120)));
        default: break;
    }
    if (hint == FlowPin::Event || hint == FlowPin::Code || hint == FlowPin::Save) return take(ImGui::InputText("##v", &text));
    if (type == FlowPin::Any || type == FlowPin::Like) {
        const int now = v.is_boolean() ? 1 : (v.is_string() ? 2 : (v.is_array() ? 3 : (v.is_null() ? 4 : 0)));
        int next = now;
        ImGui::SetNextItemWidth(70);
        if (ImGui::Combo("##type", &next, "Number\0Yes/no\0Text\0Vector\0Nothing\0") && next != now) {
            v = next == 4 ? Json() : restOf(kTypes[static_cast<std::size_t>(next)].second);
            return true;
        }
        if (now == 4) return false;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1);
        type = kTypes[static_cast<std::size_t>(now)].second;
    }
    switch (type) {
        case FlowPin::Bool: {
            bool on = v.is_boolean() && v.get<bool>();
            if (!ImGui::Checkbox("##v", &on)) return false;
            v = on;
            return true;
        }
        case FlowPin::Text: return take(ImGui::InputText("##v", &text));
        case FlowPin::Vector: {
            if (v == "self") {
                if (ImGui::Button("Where this is", ImVec2(-1, 0))) {
                    v = Json::array({0, 0, 0});
                    return true;
                }
                ImGui::SetItemTooltip("%s", "Click for a place of your own");
                return false;
            }
            float f[3] = {};
            for (std::size_t i = 0; i < 3; ++i) f[i] = v.is_array() && v.size() == 3 ? v[i].get<float>() : (v.is_number() ? v.get<float>() : 0);
            if (!ImGui::DragFloat3("##v", f, 0.05f, 0, 0, "%.3g")) return false;
            v = Json::array({f[0], f[1], f[2]});
            return true;
        }
        case FlowPin::Thing: ImGui::TextColored(kDim, "%s", v == "self" ? "This object" : "None"); return false;
        case FlowPin::List: ImGui::TextColored(kDim, "%s", "Empty"); return false;
        default: {
            float f = v.is_number() ? v.get<float>() : 0;
            if (!ImGui::DragFloat("##v", &f, std::max(0.01f, std::fabs(f) * 0.01f), 0, 0, "%.4g")) return false;
            v = f;
            return true;
        }
    }
}

void Editor::drawFlowDetails(std::function<bool(ScriptGraph&)>& change) {
    const ScriptGraph& graph = flow_.graph;
    const ScriptGraph::Node* n = flow_.picked.size() == 1 ? graph.find(flow_.picked[0]) : nullptr;
    if (n != nullptr) {
        ImGui::TextUnformatted(n->kind->label);
        ImGui::PushStyleColor(ImGuiCol_Text, kDim);
        if (n->kind->tip[0] != 0) ImGui::TextWrapped("%s", n->kind->tip);
        if (const auto it = world_.scripts.watchedNodes().find(n->id); playing() && it != world_.scripts.watchedNodes().end()) ImGui::Text("Done %llu times", static_cast<unsigned long long>(it->second.times));
        ImGui::PopStyleColor();
        ImGui::Separator();
        ImGui::PushID(n->id);
        for (int i = 0; i < static_cast<int>(n->kind->in.size()); ++i) {
            const FlowPin& p = n->kind->in[static_cast<std::size_t>(i)];
            if (p.type == FlowPin::Flow) continue;
            ImGui::PushID(i);
            if (p.hint != FlowPin::Note) {
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(p.name);
                ImGui::SameLine(92);
            }
            ImGui::SetNextItemWidth(-1);
            if (const ScriptGraph::Link* l = graph.into(n->id, i); l != nullptr) {
                ImGui::TextColored(kDim, "%s", graph.find(l->from)->kind->label);
            } else {
                Json v = n->values[static_cast<std::size_t>(i)];
                if (flowValue(v, graph.type(n->id, i, false), p.hint, i > 0 ? word(n->values[static_cast<std::size_t>(i - 1)]) : std::string())) {
                    change = [id = n->id, i, v](ScriptGraph& g) {
                        g.find(id)->values[static_cast<std::size_t>(i)] = v;
                        return true;
                    };
                }
            }
            ImGui::PopID();
        }
        ImGui::PopID();
        ImGui::Spacing();
    }

    ImGui::SeparatorText("Variables");
    for (std::size_t i = 0; i < graph.variables.size(); ++i) {
        const ScriptGraph::Variable& v = graph.variables[i];
        ImGui::PushID(static_cast<int>(i));
        ImGui::PushStyleColor(ImGuiCol_Text, pinColor(v.type));
        const bool open = ImGui::TreeNodeEx("##variable", ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_AllowOverlap, "%s", v.name.c_str());
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("%s%s", flowTypeName(v.type), v.shown && v.type != FlowPin::Thing && v.type != FlowPin::List ? ", shown in the inspector" : "");
        const auto place = [&](const char* kind) {
            const ImVec2 middle(-flow_.pan.x / flow_.zoom + 120, -flow_.pan.y / flow_.zoom + 60 + 40 * static_cast<float>(graph.nodes.size() % 5));
            deferred_.push_back([this, kind, middle, name = v.name] { addFlowNode(kind, {middle.x, middle.y}, name); });
        };
        ImGui::SameLine(ImGui::GetContentRegionMax().x - 76);
        if (ImGui::SmallButton("Get")) place("get");
        ImGui::SameLine();
        if (ImGui::SmallButton("Set")) place("set");
        if (open) {
            std::string name = v.name;
            ImGui::SetNextItemWidth(-1);
            if (ImGui::InputText("##name", &name, ImGuiInputTextFlags_EnterReturnsTrue) || (ImGui::IsItemDeactivatedAfterEdit() && name != v.name)) {
                if (!ScriptGraph::isName(name) || graph.variable(name) != nullptr) {
                    ORANGE_WARN("\"%s\" cannot be the name of a variable: letters, digits and _ only, and nothing that is taken", name.c_str());
                } else {
                    change = [i, name](ScriptGraph& g) {
                        const std::string before = std::exchange(g.variables[i].name, name);
                        for (ScriptGraph::Node& o : g.nodes) {
                            for (std::size_t k = 0; k < o.values.size(); ++k) if (o.kind->in[k].hint == FlowPin::Variable && o.values[k] == before) o.values[k] = name;
                        }
                        return true;
                    };
                }
            }
            int type = 0;
            for (std::size_t k = 0; k < kTypes.size(); ++k) if (kTypes[k].second == v.type) type = static_cast<int>(k);
            ImGui::SetNextItemWidth(100);
            if (ImGui::Combo("##type", &type, "Number\0Yes or no\0Text\0Vector\0Thing\0List\0")) {
                change = [i, type](ScriptGraph& g) {
                    g.variables[i].type = kTypes[static_cast<std::size_t>(type)].second;
                    g.variables[i].value = restOf(g.variables[i].type);
                    return true;
                };
            }
            if (v.type != FlowPin::Thing && v.type != FlowPin::List) {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(-1);
                Json value = v.value;
                if (flowValue(value, v.type, FlowPin::Plain, "")) {
                    change = [i, value](ScriptGraph& g) {
                        g.variables[i].value = value;
                        return true;
                    };
                }
                bool inspector = v.shown;
                if (ImGui::Checkbox("In the inspector", &inspector)) {
                    change = [i, inspector](ScriptGraph& g) {
                        g.variables[i].shown = inspector;
                        return true;
                    };
                }
                ImGui::SameLine();
            }
            if (ImGui::SmallButton(ICON_FA_TRASH)) {
                change = [i](ScriptGraph& g) {
                    g.variables.erase(g.variables.begin() + static_cast<std::ptrdiff_t>(i));
                    return true;
                };
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (ImGui::Button(ICON_FA_PLUS "  Variable", ImVec2(-1, 0))) {
        change = [](ScriptGraph& g) {
            if (g.variables.size() >= ScriptGraph::kMaxVariables) return false;
            std::string name = "value";
            for (int k = 2; g.variable(name) != nullptr; ++k) name = "value" + std::to_string(k);
            g.variables.push_back({name, FlowPin::Number, 0});
            return true;
        };
    }
    if (n != nullptr) return;
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, kDim);
    ImGui::TextWrapped("%s", "Right click or Space adds a node. Drag from a dot to connect, and off an input to take a wire away. Triangles say what comes next, round dots carry values. F shows everything.");
    ImGui::PopStyleColor();
}

}  // namespace orange
