// The graph editor: states as boxes, transitions as arrows, and the parameters that drive them. While an object
// that uses the graph is selected, the panel shows what it is doing and lets you drive it by hand.
#include <algorithm>
#include <cmath>
#include <fstream>

#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#include "editor/Editor.h"
#include "engine/core/Log.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace orange {

namespace {

constexpr float kBoxWidth = 150;
constexpr float kBoxHeight = 46;
constexpr float kAnyX = -180;
constexpr float kAnyY = 60;
const ImVec4 kDim(0.62f, 0.63f, 0.66f, 1);

// Gives the new name only once typing is over, so that references are not renamed letter by letter.
bool nameField(const char* id, std::string& value) {
    static ImGuiID active = 0;
    static std::string text;
    const ImGuiID me = ImGui::GetID(id);
    std::string shown = active == me ? text : value;
    ImGui::InputText(id, &shown);
    if (ImGui::IsItemActive()) {
        active = me;
        text = shown;
    }
    const bool done = ImGui::IsItemDeactivatedAfterEdit();
    if (ImGui::IsItemDeactivated()) active = 0;
    if (!done || shown.empty() || shown == value) return false;
    value = shown;
    return true;
}

bool choose(const char* id, std::string& value, const std::vector<std::string>& names, const char* none) {
    bool changed = false;
    if (!ImGui::BeginCombo(id, value.empty() ? none : value.c_str())) return false;
    if (none != nullptr && ImGui::Selectable(none, value.empty())) {
        changed = !value.empty();
        value.clear();
    }
    for (const std::string& n : names) {
        if (ImGui::Selectable(n.c_str(), n == value) && n != value) {
            value = n;
            changed = true;
        }
    }
    ImGui::EndCombo();
    return changed;
}

template <class List>
std::vector<std::string> namesOf(const List& list) {
    std::vector<std::string> out;
    for (const auto& item : list) {
        if constexpr (requires { item.shape; }) {
            if (item.shape) continue;  // No bone.
        }
        out.push_back(item.name);
    }
    return out;
}

template <class List>
std::string freshName(const List& list, const std::string& stem) {
    const std::vector<std::string> names = namesOf(list);
    std::string name = stem;
    for (int i = 2; std::find(names.begin(), names.end(), name) != names.end(); ++i) name = stem + " " + std::to_string(i);
    return name;
}

float distanceToLine(const ImVec2& p, const ImVec2& a, const ImVec2& b) {
    const ImVec2 d(b.x - a.x, b.y - a.y);
    const float l = d.x * d.x + d.y * d.y;
    const float t = l > 0 ? std::clamp(((p.x - a.x) * d.x + (p.y - a.y) * d.y) / l, 0.0f, 1.0f) : 0.0f;
    return std::hypot(p.x - a.x - d.x * t, p.y - a.y - d.y * t);
}

void renameEverywhere(AnimGraph::Layer& l, const std::string& from, const std::string& to) {
    if (l.start == from) l.start = to;
    for (AnimGraph::Transition& t : l.transitions) {
        if (t.from == from) t.from = to;
        if (t.to == from) t.to = to;
    }
}

void label(const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(kDim, "%s", text);
    ImGui::SameLine(92);
    ImGui::SetNextItemWidth(-1);
}

}  // namespace

bool Editor::openGraph(const std::string& name) {
    const AnimGraph* g = world_.assets.animGraph(name);
    if (g == nullptr) return false;
    graphName_ = name;
    graph_ = *g;
    graphSeen_ = g->version;
    graphLast_ = graphSaved_ = graph_.write();
    graphUndo_.clear();
    graphRedo_.clear();
    graphLayer_ = 0;
    graphState_ = graphTransition_ = -1;
    graphPan_ = Vec2{200, -40};
    return true;
}

std::string Editor::createGraph(const std::string& name, const std::string& rig) {
    AnimGraph g;
    g.rig = rig;
    AnimGraph::Layer layer;
    if (const Rig* r = world_.assets.rig(rig); r != nullptr) {
        for (const AnimationClip& c : r->clips) {
            AnimGraph::State s;
            s.name = c.name;
            s.motions.push_back({c.name, 0});
            s.x = 40 + 220.0f * static_cast<float>(layer.states.size() % 3);
            s.y = 60 + 110.0f * static_cast<float>(layer.states.size() / 3);
            layer.states.push_back(std::move(s));
        }
    }
    if (layer.states.empty()) layer.states.push_back(AnimGraph::State{"Idle", {}, "", 1, "", true, {}, 40, 60, -1, -1});
    layer.start = layer.states[0].name;
    g.layers.push_back(std::move(layer));
    std::ofstream(project_.root / name) << g.write().dump(1) << '\n';
    return name;
}

// Shows the change everywhere at once and remembers how it was.
void Editor::graphEdited() {
    const ImGuiID active = ImGui::GetActiveID();
    if (active == 0 || active != graphEditing_) {
        graphUndo_.push_back(graphLast_);
        graphRedo_.clear();
    }
    graphEditing_ = active;
    graphLast_ = graph_.write();
    graphProblems_ = graph_.link();
    graphSeen_ = world_.assets.setAnimGraph(graphName_, graph_)->version;
}

void Editor::graphStep(std::vector<Json>& from, std::vector<Json>& to) {
    if (from.empty()) return;
    to.push_back(graphLast_);
    graphLast_ = from.back();
    from.pop_back();
    graph_.read(graphLast_);
    graphProblems_ = graph_.link();
    graphSeen_ = world_.assets.setAnimGraph(graphName_, graph_)->version;
    graphLayer_ = std::min(graphLayer_, std::max(static_cast<int>(graph_.layers.size()) - 1, 0));
    graphState_ = graphTransition_ = -1;
}

bool Editor::saveGraph() {
    if (graphName_.empty()) return false;
    std::ofstream out(project_.root / graphName_);
    out << graphLast_.dump(1) << '\n';
    if (!out.flush()) {
        ORANGE_ERROR("Cannot write %s", graphName_.c_str());
        return false;
    }
    graphSaved_ = graphLast_;
    ORANGE_INFO("Saved %s", graphName_.c_str());
    return true;
}

void Editor::graphDelete() {
    if (graphLayer_ >= static_cast<int>(graph_.layers.size())) return;
    AnimGraph::Layer& l = graph_.layers[static_cast<std::size_t>(graphLayer_)];
    if (graphState_ >= 0 && l.states.size() > 1) {
        const std::string name = l.states[static_cast<std::size_t>(graphState_)].name;
        l.states.erase(l.states.begin() + graphState_);
        l.transitions.erase(std::remove_if(l.transitions.begin(), l.transitions.end(), [&](const AnimGraph::Transition& t) { return t.from == name || t.to == name; }), l.transitions.end());
        if (l.start == name) l.start = l.states[0].name;
    } else if (graphTransition_ >= 0) {
        l.transitions.erase(l.transitions.begin() + graphTransition_);
    } else {
        return;
    }
    graphState_ = graphTransition_ = -1;
    graphEdited();
}

// Undo, save and delete mean the graph while its panel has the focus.
bool Editor::graphShortcut(const std::string& action) {
    if (!graphFocused_ || graphName_.empty()) return false;
    if (action == "Undo") graphStep(graphUndo_, graphRedo_);
    else if (action == "Redo") graphStep(graphRedo_, graphUndo_);
    else if (action == "Save scene") saveGraph();
    else if (action == "Delete") graphDelete();
    else return false;
    return true;
}

void Editor::drawAnimation() {
    graphFocused_ = false;
    const bool unsaved = !graphName_.empty() && graphLast_ != graphSaved_;
    if (!beginPanel("Animation", unsaved ? ImGuiWindowFlags_UnsavedDocument : 0)) return;
    graphFocused_ = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (ImGui::GetActiveID() != graphEditing_) graphEditing_ = 0;

    // The selected object, or the model below it.
    Entity shown = kNoEntity;
    if (world_.scene.valid(primary())) {
        std::vector<Entity> stack{primary()};
        while (!stack.empty() && shown == kNoEntity) {
            const Entity e = stack.back();
            stack.pop_back();
            if (world_.scene.get<Animator>(e) != nullptr) shown = e;
            for (const Entity c : world_.scene.transform(e).children) stack.push_back(c);
        }
        if (shown == kNoEntity) shown = AnimationSystem::animatorOf(world_.scene, primary());
    }
    Animator* animator = shown != kNoEntity ? world_.scene.get<Animator>(shown) : nullptr;
    if (graphName_.empty() && animator != nullptr && !animator->graph.empty()) openGraph(animator->graph);

    std::string name = graphName_;
    ImGui::SetNextItemWidth(260);
    if (assetPicker("##graph", name, FieldKind::AnimationGraph) && !name.empty()) openGraph(name);
    if (graphName_.empty()) {
        ImGui::TextDisabled("%s", "Pick a graph, or select an object with an Animator.");
        if (animator != nullptr && animator->graph.empty() && !playing() && ImGui::Button(ICON_FA_PLUS "  Create a graph for the selected object")) {
            const std::string stem = std::filesystem::path(animator->rig).stem().string();
            const std::filesystem::path folder = std::filesystem::path(animator->rig).parent_path();
            const std::string file = createGraph((folder / uniqueName(project_.root / folder, stem.empty() ? "animation" : stem, ".anim")).generic_string(), animator->rig);
            const Snapshot before = capture({shown});
            animator->graph = file;
            record("Create animation graph", before, {});
            openGraph(file);
        }
        ImGui::End();
        return;
    }
    // Follow edits made outside, unless there are own ones to lose.
    if (const AnimGraph* g = world_.assets.animGraph(graphName_); g != nullptr && g->version != graphSeen_) {
        if (!unsaved) {
            graph_ = *g;
            graphLast_ = graphSaved_ = graph_.write();
            graphState_ = graphTransition_ = -1;
        }
        graphSeen_ = g->version;
    }
    if (animator != nullptr && animator->graph != graphName_) animator = nullptr;
    const bool live = animator != nullptr && animator->playback.version == graphSeen_ && animator->playback.values.size() == graph_.parameters.size();

    ImGui::SameLine();
    ImGui::BeginDisabled(!unsaved);
    if (ImGui::Button(ICON_FA_FLOPPY_DISK)) saveGraph();
    ImGui::SetItemTooltip("Save the graph");
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(graphUndo_.empty());
    if (ImGui::Button(ICON_FA_ROTATE_LEFT)) graphStep(graphUndo_, graphRedo_);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(graphRedo_.empty());
    if (ImGui::Button(ICON_FA_ROTATE_RIGHT)) graphStep(graphRedo_, graphUndo_);
    ImGui::EndDisabled();
    ImGui::SameLine(0, 20);
    for (int i = 0; i < static_cast<int>(graph_.layers.size()); ++i) {
        ImGui::PushID(i);
        if (graphLayer_ == i) ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(255, 138, 30, 90));
        const bool open = graphLayer_ == i;
        if (ImGui::Button(graph_.layers[static_cast<std::size_t>(i)].name.c_str())) {
            graphLayer_ = i;
            graphState_ = graphTransition_ = -1;
        }
        if (open) ImGui::PopStyleColor();
        ImGui::PopID();
        ImGui::SameLine();
    }
    if (ImGui::Button(ICON_FA_PLUS "##layer")) {
        AnimGraph::Layer l;
        l.name = freshName(graph_.layers, "Layer");
        l.states.push_back(AnimGraph::State{"Nothing", {}, "", 1, "", true, {}, 40, 60, -1, -1});
        l.start = "Nothing";
        graph_.layers.push_back(std::move(l));
        graphLayer_ = static_cast<int>(graph_.layers.size()) - 1;
        graphState_ = graphTransition_ = -1;
        graphEdited();
    }
    ImGui::SetItemTooltip("%s", "Add a layer, for example for one arm");

    bool changed = false;
    const Rig* rig = world_.assets.rig(graph_.rig);
    const float height = ImGui::GetContentRegionAvail().y - (graphProblems_.empty() ? 0 : ImGui::GetTextLineHeightWithSpacing());

    // Parameters.
    if (ImGui::BeginChild("parameters", ImVec2(210, height), ImGuiChildFlags_Borders)) {
        ImGui::TextColored(kDim, "%s", "Parameters");
        ImGui::SameLine(ImGui::GetContentRegionAvail().x - 16);
        if (ImGui::SmallButton(ICON_FA_PLUS)) ImGui::OpenPopup("add");
        if (ImGui::BeginPopup("add")) {
            if (ImGui::MenuItem("Value")) {
                graph_.parameters.push_back({freshName(graph_.parameters, "value"), 0, false});
                changed = true;
            }
            if (ImGui::MenuItem("Trigger")) {
                graph_.parameters.push_back({freshName(graph_.parameters, "trigger"), 0, true});
                changed = true;
            }
            ImGui::EndPopup();
        }
        ImGui::SetItemTooltip("%s", live ? "Values belong to the selected object" : "Select an object with this graph to try it out");
        int gone = -1;
        for (std::size_t i = 0; i < graph_.parameters.size(); ++i) {
            AnimGraph::Parameter& p = graph_.parameters[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::SetNextItemWidth(94);
            std::string text = p.name;
            if (nameField("##name", text) && graph_.findParameter(text) < 0) {
                for (AnimGraph::Layer& l : graph_.layers) {
                    for (AnimGraph::State& s : l.states) {
                        if (s.blend == p.name) s.blend = text;
                        if (s.speedParameter == p.name) s.speedParameter = text;
                    }
                    for (AnimGraph::Transition& t : l.transitions) {
                        for (AnimGraph::Condition& c : t.conditions) {
                            if (c.parameter == p.name) c.parameter = text;
                        }
                    }
                }
                p.name = text;
                changed = true;
            }
            ImGui::SameLine();
            float* value = live && i < animator->playback.values.size() ? &animator->playback.values[i] : nullptr;
            if (p.trigger) {
                ImGui::BeginDisabled(value == nullptr);
                if (ImGui::Button("Fire", ImVec2(56, 0)) && value != nullptr) *value = 1;
                ImGui::EndDisabled();
            } else {
                ImGui::SetNextItemWidth(56);
                if (value != nullptr) ImGui::DragFloat("##value", value, 0.02f, 0, 0, "%.2f");
                else changed |= ImGui::DragFloat("##value", &p.value, 0.02f, 0, 0, "%.2f");
                ImGui::SetItemTooltip("%s", value != nullptr ? "Of the selected object" : "At the start");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(ICON_FA_XMARK)) gone = static_cast<int>(i);
            ImGui::PopID();
        }
        if (gone >= 0) {
            graph_.parameters.erase(graph_.parameters.begin() + gone);
            changed = true;
        }
        ImGui::Separator();
        ImGui::TextColored(kDim, "%s", "Clips from");
        ImGui::SetNextItemWidth(-1);
        changed |= assetPicker("##rig", graph_.rig, FieldKind::Rig);
        if (rig == nullptr) ImGui::TextWrapped("%s", "Pick the model to list its clips and bones.");
    }
    ImGui::EndChild();
    ImGui::SameLine();

    AnimGraph::Layer& layer = graph_.layers.empty() ? graph_.layers.emplace_back() : graph_.layers[static_cast<std::size_t>(graphLayer_)];
    const AnimPlayback::Layer* now = live && static_cast<std::size_t>(graphLayer_) < animator->playback.layers.size() ? &animator->playback.layers[static_cast<std::size_t>(graphLayer_)] : nullptr;

    // The canvas.
    const ImVec2 size(std::max(120.0f, ImGui::GetContentRegionAvail().x - 278), height);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(20, 20, 22, 255));
    if (ImGui::BeginChild("canvas", size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove)) {
        ImDrawList* list = ImGui::GetWindowDrawList();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const auto at = [&](float x, float y) { return ImVec2(origin.x + graphPan_.x + x, origin.y + graphPan_.y + y); };
        for (float x = std::fmod(graphPan_.x, 24.0f); x < size.x; x += 24) list->AddLine(ImVec2(origin.x + x, origin.y), ImVec2(origin.x + x, origin.y + size.y), IM_COL32(255, 255, 255, 8));
        for (float y = std::fmod(graphPan_.y, 24.0f); y < size.y; y += 24) list->AddLine(ImVec2(origin.x, origin.y + y), ImVec2(origin.x + size.x, origin.y + y), IM_COL32(255, 255, 255, 8));
        const auto corner = [&](int state) { return state < 0 ? at(kAnyX, kAnyY) : at(layer.states[static_cast<std::size_t>(state)].x, layer.states[static_cast<std::size_t>(state)].y); };
        const auto middle = [&](int state) {
            const ImVec2 c = corner(state);
            return ImVec2(c.x + kBoxWidth / 2, c.y + kBoxHeight / 2);
        };
        const auto under = [&]() {
            for (int i = static_cast<int>(layer.states.size()) - 1; i >= -1; --i) {
                const ImVec2 c = corner(i);
                if (mouse.x >= c.x && mouse.x < c.x + kBoxWidth && mouse.y >= c.y && mouse.y < c.y + kBoxHeight) return i;
            }
            return -2;
        };
        // An invisible button takes the mouse for the whole canvas.
        ImGui::InvisibleButton("space", ImVec2(std::max(size.x - 16, 1.0f), std::max(size.y - 16, 1.0f)), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
        const bool hovered = ImGui::IsItemHovered();
        const int box = hovered || graphLink_ > -2 ? under() : -2;

        int hoveredArrow = -1;
        const auto arrow = [&](const ImVec2& from, const ImVec2& to, ImU32 color, float width) {
            list->AddLine(from, to, color, width);
            const float l = std::max(std::hypot(to.x - from.x, to.y - from.y), 1.0f);
            const ImVec2 d((to.x - from.x) / l, (to.y - from.y) / l);
            const ImVec2 m((from.x + to.x) / 2, (from.y + to.y) / 2);
            list->AddTriangleFilled(ImVec2(m.x + d.x * 8, m.y + d.y * 8), ImVec2(m.x - d.x * 5 - d.y * 6, m.y - d.y * 5 + d.x * 6), ImVec2(m.x - d.x * 5 + d.y * 6, m.y - d.y * 5 - d.x * 6), color);
        };
        const auto line = [&](const AnimGraph::Transition& t) {
            const ImVec2 a = middle(t.from.empty() ? -1 : t.fromIndex);
            const ImVec2 b = middle(t.toIndex);
            const float l = std::max(std::hypot(b.x - a.x, b.y - a.y), 1.0f);
            const ImVec2 side(-(b.y - a.y) / l * 7, (b.x - a.x) / l * 7);  // There and back do not overlap.
            return std::pair{ImVec2(a.x + side.x, a.y + side.y), ImVec2(b.x + side.x, b.y + side.y)};
        };
        const auto drawable = [&](const AnimGraph::Transition& t) { return t.toIndex >= 0 && t.toIndex < static_cast<int>(layer.states.size()) && (t.from.empty() || t.fromIndex >= 0); };
        if (hovered && box == -2) {
            float best = 7;
            for (std::size_t i = 0; i < layer.transitions.size(); ++i) {
                if (!drawable(layer.transitions[i])) continue;
                const auto [a, b] = line(layer.transitions[i]);
                const float d = distanceToLine(mouse, a, b);
                if (d < best) {
                    best = d;
                    hoveredArrow = static_cast<int>(i);
                }
            }
        }
        for (std::size_t i = 0; i < layer.transitions.size(); ++i) {
            const AnimGraph::Transition& t = layer.transitions[i];
            if (!drawable(t)) continue;
            const auto [a, b] = line(t);
            const bool running = now != nullptr && now->blend < 1 && now->state == t.toIndex && (t.from.empty() || now->previous == t.fromIndex);
            const bool chosen = graphTransition_ == static_cast<int>(i);
            arrow(a, b, chosen ? kAccent : (running ? IM_COL32(120, 220, 140, 255) : (hoveredArrow == static_cast<int>(i) ? IM_COL32(235, 235, 240, 255) : IM_COL32(140, 142, 150, 255))), chosen || running ? 3.0f : 2.0f);
        }
        if (graphLink_ > -2) arrow(middle(graphLink_), mouse, kAccent, 2);
        for (int i = -1; i < static_cast<int>(layer.states.size()); ++i) {
            const ImVec2 c = corner(i);
            const ImVec2 end(c.x + kBoxWidth, c.y + kBoxHeight);
            const bool active = i >= 0 && now != nullptr && now->state == i;
            const bool leaving = i >= 0 && now != nullptr && now->blend < 1 && now->previous == i;
            list->AddRectFilled(c, end, i < 0 ? IM_COL32(44, 58, 72, 255) : (active ? IM_COL32(44, 78, 54, 255) : IM_COL32(46, 47, 52, 255)), 6);
            if (active || leaving) {
                const float phase = active ? now->phase : now->previousPhase;
                list->AddRectFilled(ImVec2(c.x + 6, end.y - 7), ImVec2(c.x + 6 + (kBoxWidth - 12) * phase, end.y - 4), IM_COL32(120, 220, 140, active ? 255 : 120), 2);
            }
            list->AddRect(c, end, graphState_ == i && i >= 0 ? kAccent : (box == i ? IM_COL32(180, 182, 190, 255) : IM_COL32(78, 80, 88, 255)), 6, 0, graphState_ == i && i >= 0 ? 2.0f : 1.0f);
            list->PushClipRect(c, ImVec2(end.x - 6, end.y), true);
            const AnimGraph::State* s = i >= 0 ? &layer.states[static_cast<std::size_t>(i)] : nullptr;
            list->AddText(ImVec2(c.x + 10, c.y + 5), IM_COL32(236, 236, 240, 255), s != nullptr ? s->name.c_str() : "Any state");
            std::string under_ = s == nullptr ? "Counts in every state" : (s->motions.empty() ? "No clip" : s->motions[0].clip);
            for (std::size_t m = 1; s != nullptr && m < s->motions.size(); ++m) under_ += " / " + s->motions[m].clip;
            list->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.82f, ImVec2(c.x + 10, c.y + 23), IM_COL32(150, 152, 160, 255), under_.c_str());
            list->PopClipRect();
            if (s != nullptr && s->name == layer.start) list->AddCircleFilled(ImVec2(end.x - 10, c.y + 11), 4, kAccent);
        }

        // Mouse.
        static ImVec2 context;
        static int contextBox = -2;
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            if (graphLink_ > -2) {
                if (box >= 0 && box != graphLink_) {
                    AnimGraph::Transition t;
                    t.from = graphLink_ >= 0 ? layer.states[static_cast<std::size_t>(graphLink_)].name : "";
                    t.to = layer.states[static_cast<std::size_t>(box)].name;
                    t.after = 1;
                    layer.transitions.push_back(std::move(t));
                    graphState_ = -1;
                    graphTransition_ = static_cast<int>(layer.transitions.size()) - 1;
                    changed = true;
                }
                graphLink_ = -2;
            } else {
                graphState_ = std::max(box, -1);
                graphTransition_ = hoveredArrow;
                graphDrag_ = box >= 0;
            }
        }
        if (graphDrag_ && graphState_ >= 0 && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3)) {
            layer.states[static_cast<std::size_t>(graphState_)].x += ImGui::GetIO().MouseDelta.x;
            layer.states[static_cast<std::size_t>(graphState_)].y += ImGui::GetIO().MouseDelta.y;
        }
        if (graphDrag_ && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            graphDrag_ = false;
            if (graphState_ >= 0) {
                AnimGraph::State& s = layer.states[static_cast<std::size_t>(graphState_)];
                s.x = std::round(s.x / 10) * 10;
                s.y = std::round(s.y / 10) * 10;
                changed |= graph_.write() != graphLast_;
            }
        }
        if ((hovered || ImGui::IsItemActive()) && (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0) || (!graphDrag_ && box == -2 && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3)))) {
            graphPan_.x += ImGui::GetIO().MouseDelta.x;
            graphPan_.y += ImGui::GetIO().MouseDelta.y;
        }
        if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
            graphLink_ = -2;
            context = ImVec2(mouse.x - origin.x - graphPan_.x, mouse.y - origin.y - graphPan_.y);
            contextBox = box;
            graphState_ = std::max(box, -1);
            graphTransition_ = hoveredArrow;
            ImGui::OpenPopup("context");
        }
        if (hovered && box >= 0 && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && now != nullptr) {
            // Jump there, to see it.
            AnimPlayback::Layer& l = animator->playback.layers[static_cast<std::size_t>(graphLayer_)];
            l = AnimPlayback::Layer{};
            l.state = box;
        }
        if (ImGui::BeginPopup("context")) {
            if (contextBox > -2 && ImGui::MenuItem("Add transition")) graphLink_ = contextBox;
            if (contextBox >= 0 && ImGui::MenuItem("Start here", nullptr, layer.states[static_cast<std::size_t>(contextBox)].name == layer.start)) {
                layer.start = layer.states[static_cast<std::size_t>(contextBox)].name;
                changed = true;
            }
            if (contextBox < 0 && graphTransition_ < 0 && ImGui::BeginMenu("Add state")) {
                const auto addState = [&](const std::string& stem, const std::string& clip) {
                    AnimGraph::State s;
                    s.name = freshName(layer.states, stem);
                    if (!clip.empty()) s.motions.push_back({clip, 0});
                    s.x = std::round(context.x / 10) * 10;
                    s.y = std::round(context.y / 10) * 10;
                    if (layer.states.empty()) layer.start = s.name;
                    layer.states.push_back(std::move(s));
                    graphState_ = static_cast<int>(layer.states.size()) - 1;
                    changed = true;
                };
                if (rig != nullptr) {
                    for (const AnimationClip& c : rig->clips) {
                        if (ImGui::MenuItem(c.name.c_str())) addState(c.name, c.name);
                    }
                    ImGui::Separator();
                }
                if (ImGui::MenuItem("Empty")) addState("Nothing", "");
                ImGui::EndMenu();
            }
            if ((contextBox >= 0 || graphTransition_ >= 0) && ImGui::MenuItem("Delete")) deferred_.push_back([this] { graphDelete(); });
            ImGui::EndPopup();
        }
        if (graphLink_ > -2) list->AddText(ImVec2(origin.x + 6, origin.y + size.y - 34), IM_COL32(200, 202, 210, 255), "Click the state to go to");
        else if (now == nullptr) list->AddText(ImVec2(origin.x + 6, origin.y + size.y - 34), IM_COL32(120, 122, 130, 255), "Right click to add. Select an object with this graph to watch it.");
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::SameLine();

    // What is selected.
    if (ImGui::BeginChild("details", ImVec2(0, height), ImGuiChildFlags_Borders)) {
        const std::vector<std::string> parameters = namesOf(graph_.parameters);
        std::vector<std::string> clips;
        if (rig != nullptr) clips = namesOf(rig->clips);
        if (graphState_ >= 0 && graphState_ < static_cast<int>(layer.states.size())) {
            AnimGraph::State& s = layer.states[static_cast<std::size_t>(graphState_)];
            label("Name");
            std::string text = s.name;
            if (nameField("##state", text) && layer.find(text) < 0) {
                renameEverywhere(layer, s.name, text);
                s.name = text;
                changed = true;
            }
            label("Speed");
            changed |= ImGui::DragFloat("##speed", &s.speed, 0.01f, -10, 10, "%.2f");
            label("Times");
            changed |= choose("##speedBy", s.speedParameter, parameters, "Nothing");
            label("Loop");
            changed |= ImGui::Checkbox("##loop", &s.loop);
            ImGui::SeparatorText("Clips");
            if (s.motions.size() > 1) {
                label("Mix by");
                changed |= choose("##blend", s.blend, parameters, "Nothing");
            }
            int gone = -1;
            for (std::size_t i = 0; i < s.motions.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                ImGui::SetNextItemWidth(s.motions.size() > 1 ? 130.0f : 200.0f);
                changed |= choose("##clip", s.motions[i].clip, clips, "None");
                if (s.motions.size() > 1) {
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(62);
                    changed |= ImGui::DragFloat("##at", &s.motions[i].at, 0.02f, 0, 0, "%.2f");
                    ImGui::SetItemTooltip("%s", "Played alone at this value of the parameter");
                }
                ImGui::SameLine();
                if (ImGui::SmallButton(ICON_FA_XMARK)) gone = static_cast<int>(i);
                ImGui::PopID();
            }
            if (gone >= 0) {
                s.motions.erase(s.motions.begin() + gone);
                if (s.motions.size() < 2) s.blend.clear();
                changed = true;
            }
            if (ImGui::Button(ICON_FA_PLUS "  Clip", ImVec2(-1, 0))) {
                s.motions.push_back({clips.empty() ? "" : clips[0], s.motions.empty() ? 0 : s.motions.back().at + 1});
                changed = true;
            }
            ImGui::SeparatorText("Events");
            gone = -1;
            for (std::size_t i = 0; i < s.events.size(); ++i) {
                ImGui::PushID(100 + static_cast<int>(i));
                ImGui::SetNextItemWidth(100);
                changed |= nameField("##event", s.events[i].name);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(92);
                changed |= ImGui::SliderFloat("##phase", &s.events[i].phase, 0, 1, "%.2f");
                ImGui::SetItemTooltip("%s", "How far through the state. Scripts get on_animation(name)");
                ImGui::SameLine();
                if (ImGui::SmallButton(ICON_FA_XMARK)) gone = static_cast<int>(i);
                ImGui::PopID();
            }
            if (gone >= 0) {
                s.events.erase(s.events.begin() + gone);
                changed = true;
            }
            if (ImGui::Button(ICON_FA_PLUS "  Event", ImVec2(-1, 0))) {
                s.events.push_back({freshName(s.events, "event"), 0});
                changed = true;
            }
        } else if (graphTransition_ >= 0 && graphTransition_ < static_cast<int>(layer.transitions.size())) {
            AnimGraph::Transition& t = layer.transitions[static_cast<std::size_t>(graphTransition_)];
            ImGui::TextWrapped("%s  " ICON_FA_ARROW_RIGHT "  %s", t.from.empty() ? "Any state" : t.from.c_str(), t.to.c_str());
            label("Fade");
            changed |= ImGui::DragFloat("##fade", &t.fade, 0.005f, 0, 5, "%.2f s");
            bool wait = t.after >= 0;
            label("Wait");
            if (ImGui::Checkbox("##wait", &wait)) {
                t.after = wait ? 1.0f : -1.0f;
                changed = true;
            }
            ImGui::SetItemTooltip("%s", "Until the state got this far. 1 is the end of its clip");
            if (wait) {
                ImGui::SameLine();
                ImGui::SetNextItemWidth(-1);
                changed |= ImGui::SliderFloat("##after", &t.after, 0, 1, "%.2f");
            }
            label("Keep time");
            changed |= ImGui::Checkbox("##sync", &t.sync);
            ImGui::SetItemTooltip("%s", "Start as far into the new state as the old one was, so that steps line up");
            ImGui::SeparatorText("When all of these hold");
            int gone = -1;
            for (std::size_t i = 0; i < t.conditions.size(); ++i) {
                AnimGraph::Condition& c = t.conditions[i];
                ImGui::PushID(static_cast<int>(i));
                ImGui::SetNextItemWidth(98);
                changed |= choose("##parameter", c.parameter, parameters, "None");
                ImGui::SameLine();
                ImGui::SetNextItemWidth(52);
                changed |= ImGui::Combo("##op", &c.op, AnimGraph::Condition::kOps, 4);
                if (c.op >= AnimGraph::Condition::Above) {
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(50);
                    changed |= ImGui::DragFloat("##value", &c.value, 0.02f, 0, 0, "%.2f");
                }
                ImGui::SameLine();
                if (ImGui::SmallButton(ICON_FA_XMARK)) gone = static_cast<int>(i);
                ImGui::PopID();
            }
            if (gone >= 0) {
                t.conditions.erase(t.conditions.begin() + gone);
                changed = true;
            }
            if (ImGui::Button(ICON_FA_PLUS "  Condition", ImVec2(-1, 0))) {
                AnimGraph::Condition c;
                if (!parameters.empty()) c.parameter = parameters[0];
                t.conditions.push_back(std::move(c));
                changed = true;
            }
            ImGui::TextWrapped("%s", "Of several transitions that could happen, the first one added wins.");
        } else {
            label("Layer");
            std::string text = layer.name;
            if (nameField("##layer", text)) {
                layer.name = text;
                changed = true;
            }
            label("Bones");
            changed |= choose("##bone", layer.bone, rig != nullptr ? namesOf(rig->nodes) : std::vector<std::string>{}, "Whole body");
            ImGui::SetItemTooltip("%s", "This layer moves only this bone and what hangs on it");
            label("Weight");
            changed |= ImGui::SliderFloat("##weight", &layer.weight, 0, 1, "%.2f");
            if (graph_.layers.size() > 1 && ImGui::Button("Delete this layer", ImVec2(-1, 0))) {
                graph_.layers.erase(graph_.layers.begin() + graphLayer_);
                graphLayer_ = 0;
                changed = true;
            }
            ImGui::Spacing();
            ImGui::TextWrapped("%s", "Select a state or an arrow to edit it. Double click a state to jump to it.");
        }
    }
    ImGui::EndChild();
    if (!graphProblems_.empty()) ImGui::TextColored(ImVec4(1, 0.77f, 0.3f, 1), ICON_FA_TRIANGLE_EXCLAMATION "  %s%s", graphProblems_[0].c_str(), graphProblems_.size() > 1 ? (" and " + std::to_string(graphProblems_.size() - 1) + " more").c_str() : "");
    if (changed) graphEdited();
    ImGui::End();
}

}  // namespace orange
