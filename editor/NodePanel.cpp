// Materials made of nodes. Every node shows what comes out of it, worked out on the CPU, and the object in the viewport
// changes with the next frame.
#include <algorithm>
#include <cmath>

#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#include "editor/Editor.h"
#include "engine/core/Log.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace orange {
namespace {

constexpr float kWidth = 156;
constexpr float kHead = 24;
constexpr float kRow = 20;
constexpr float kPicture = 72;
constexpr int kCells = 18;  // Of a small picture, along each side.
const ImVec4 kDim(0.62f, 0.63f, 0.66f, 1);

ImU32 pinColor(const NodePin& p) {
    if (p.rest == NodePin::Normal) return IM_COL32(168, 140, 255, 255);
    if (p.rest == NodePin::Color) return IM_COL32(240, 200, 90, 255);
    return p.size == 1 ? IM_COL32(190, 192, 200, 255) : (p.size == 2 ? IM_COL32(120, 210, 140, 255) : IM_COL32(110, 180, 240, 255));
}

ImU32 headColor(const std::string& group) {
    if (group.empty()) return IM_COL32(200, 100, 16, 255);
    if (group == "Input") return IM_COL32(120, 54, 54, 255);
    if (group == "Pictures") return IM_COL32(112, 82, 40, 255);
    if (group == "Coordinates") return IM_COL32(44, 96, 64, 255);
    if (group == "Patterns") return IM_COL32(44, 84, 110, 255);
    if (group == "Color") return IM_COL32(112, 96, 36, 255);
    if (group == "Surface") return IM_COL32(84, 64, 128, 255);
    return IM_COL32(66, 68, 78, 255);
}

std::uint32_t shown(const Vec3& linear) {
    const auto one = [](float f) {
        f = std::isfinite(f) ? std::clamp(f, 0.0f, 1.0f) : 0.0f;
        return static_cast<int>((f <= 0.0031308f ? f * 12.92f : 1.055f * std::pow(f, 1 / 2.4f) - 0.055f) * 255 + 0.5f);
    };
    return IM_COL32(one(linear.x), one(linear.y), one(linear.z), 255);
}

bool sees(const std::string& text, const std::string& search) {
    const auto it = std::search(text.begin(), text.end(), search.begin(), search.end(), [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
    return it != text.end();
}

float heightOf(const MaterialGraph::Node& n, bool pictures) { return kHead + static_cast<float>(n.kind->in.size() + n.kind->out.size()) * kRow + 8 + (pictures ? kPicture + 6 : 0); }

}  // namespace

// Undo for materials. One step for everything that one widget does while it is held.

Json Editor::materialState(int id) const {
    const MaterialAsset& m = world_.assets.materials()[static_cast<std::size_t>(id)];
    Json j;
    JsonWriter w{j};
    const_cast<MaterialAsset&>(m).reflect(w);
    if (!m.graph.empty()) j["graph"] = m.graph.save();
    return j;
}

void Editor::watchMaterial() {
    if (materialWatched_ == materialName_) return;
    materialWatched_ = materialName_;
    materialUndo_.clear();
    materialRedo_.clear();
    nodesPicked_.clear();
    nodeViews_.clear();
    nodesWire_ = {};
    nodesFit_ = true;
    materialLast_ = materialName_.empty() ? Json{} : materialState(world_.assets.material(materialName_));
}

void Editor::materialEdited() {
    Json now = materialState(world_.assets.material(materialName_));
    if (now == materialLast_) return;
    const ImGuiID active = ImGui::GetActiveID();
    if (active == 0 || active != materialEditing_) {
        materialUndo_.push_back(materialLast_);
        materialRedo_.clear();
    }
    materialEditing_ = active;
    materialLast_ = std::move(now);
    materialDirty_ = true;
}

void Editor::materialStep(std::vector<Json>& from, std::vector<Json>& to) {
    if (from.empty() || materialName_.empty()) return;
    const int id = world_.assets.material(materialName_);
    to.push_back(materialLast_);
    materialLast_ = std::move(from.back());
    from.pop_back();
    MaterialAsset& m = world_.assets.materials()[static_cast<std::size_t>(id)];
    JsonReader r{materialLast_};
    m.reflect(r);
    MaterialGraph g;
    if (materialLast_.contains("graph")) g.load(materialLast_["graph"]);
    world_.assets.setMaterialGraph(id, std::move(g));
    std::erase_if(nodesPicked_, [&](int n) { return m.graph.find(n) == nullptr; });
    nodeViews_.clear();
    materialEditing_ = 0;
    materialDirty_ = true;
}

void Editor::saveMaterial() {
    if (!materialName_.empty() && world_.assets.saveMaterial(materialName_)) materialDirty_ = false;
}

bool Editor::editNodes(const std::function<bool(MaterialGraph&)>& change) {
    if (materialName_.empty() || materialName_.rfind("builtin:", 0) == 0 || materialName_.find('#') != std::string::npos) return false;
    watchMaterial();
    const int id = world_.assets.material(materialName_);
    MaterialGraph g = world_.assets.materials()[static_cast<std::size_t>(id)].graph;
    if (!change(g)) return false;
    world_.assets.setMaterialGraph(id, std::move(g));
    nodeViews_.clear();
    materialEdited();
    return true;
}

// Takes over what the material looked like.
void Editor::makeNodes() {
    editNodes([&](MaterialGraph& g) {
        if (!g.empty()) return false;
        const MaterialAsset& m = world_.assets.materials()[static_cast<std::size_t>(world_.assets.material(materialName_))];
        const int end = g.add("surface", {420, 0});
        const auto set = [&](int node, int input, const Vec4& v) { g.find(node)->values[static_cast<std::size_t>(input)] = v; };
        set(end, 0, m.baseColor);
        set(end, 1, {m.metallic, 0, 0, 0});
        set(end, 2, {m.roughness, 0, 0, 0});
        set(end, 4, {m.baseColor.w, 0, 0, 0});
        int uv = 0;
        if (m.worldUv) {
            uv = g.add("project", {-360, 60});
            g.connect(g.add("world", {-560, 60}), 0, uv, 0);
            set(uv, 1, {m.uvScale, 0, 0, 0});
        } else if (m.uvScale != 1) {
            uv = g.add("tiling", {-360, 60});
            set(uv, 1, {m.uvScale, m.uvScale, 0, 0});
        }
        const auto picture = [&](const std::string& file, const char* kind, float y) {
            const int p = g.add(kind, {-140, y});
            g.find(p)->picture = file;
            if (uv != 0) g.connect(uv, 0, p, 0);
            return p;
        };
        const auto times = [&](int from, int output, const Vec4& by, const char* with, float y) {
            const int v = g.add(with, {60, y + 90}), p = g.add("multiply", {230, y});
            set(v, 0, by);
            g.connect(from, output, p, 0);
            g.connect(v, 0, p, 1);
            return p;
        };
        if (!m.albedoMap.empty()) {
            const int p = picture(m.albedoMap, "picture", -260);
            g.connect(times(p, 0, m.baseColor, "color", -260), 0, end, 0);
            if (m.transparent || m.alphaCut > 0) g.connect(p, 4, end, 4);
        }
        if (!m.ormMap.empty()) {
            const int p = picture(m.ormMap, "picture", 20);
            g.connect(times(p, 2, {m.roughness, 0, 0, 0}, "value", 20), 0, end, 2);
            g.connect(times(p, 3, {m.metallic, 0, 0, 0}, "value", 190), 0, end, 1);
            g.connect(p, 1, end, 6);
        }
        if (!m.normalMap.empty()) {
            const int p = picture(m.normalMap, "bumps", 300);
            set(p, 1, {m.normalStrength, 0, 0, 0});
            g.connect(p, 0, end, 5);
        }
        // The strength counts for light, and colors are kept the way a screen shows them.
        const auto stronger = [&](float c) {
            const float light = (c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f)) * m.emissiveStrength;
            return light <= 0.0031308f ? light * 12.92f : 1.055f * std::pow(light, 1 / 2.4f) - 0.055f;
        };
        const Vec3 glow{stronger(m.emissive.x), stronger(m.emissive.y), stronger(m.emissive.z)};
        if (m.emissiveStrength > 0 && !m.emissiveMap.empty()) {
            const int p = picture(m.emissiveMap, "picture", 480);
            g.connect(times(p, 0, {glow.x, glow.y, glow.z, 0}, "color", 480), 0, end, 3);
        } else {
            set(end, 3, {glow.x, glow.y, glow.z, 0});
        }
        return true;
    });
    nodesFit_ = true;
}

// What a node puts out on a piece of the surface, or the whole material as a ball.
const std::vector<ImU32>& Editor::nodeView(const MaterialGraph& graph, int node) {
    std::vector<ImU32>& view = nodeViews_[node];
    bool pending = false;
    if (!view.empty() && nodeViewsLoading_ == 0) return view;
    const MaterialGraph::Node& n = *graph.find(node);
    const bool ball = n.kind->out.empty();
    const MaterialProgram p = compileGraph(graph, ball ? 0 : node, 0);
    const MaterialProgram::Sampler sample = [&](int picture, Vec2 uv) {
        const int id = world_.assets.thumbnail(p.pictures[static_cast<std::size_t>(picture)].name);
        const TextureAsset& t = world_.assets.textures()[static_cast<std::size_t>(id)];
        pending = pending || t.pending;
        if (t.pending || t.blockFormat != 0 || t.data.size() < std::size_t{t.width} * t.height * 4) return Vec4{0.5f, 0.5f, 0.5f, 1};
        const auto at = [](float f, std::uint32_t size) { return std::min(static_cast<std::uint32_t>((f - std::floor(f)) * static_cast<float>(size)), size - 1); };
        const std::uint8_t* c = &t.data[(std::size_t{at(uv.y, t.height)} * t.width + at(uv.x, t.width)) * 4];
        const auto one = [](std::uint8_t b) { return std::pow(static_cast<float>(b) / 255, 2.2f); };
        return Vec4{one(c[0]), one(c[1]), one(c[2]), static_cast<float>(c[3]) / 255};
    };
    view.resize((kCells + 1) * (kCells + 1));
    for (int y = 0; y <= kCells; ++y) {
        for (int x = 0; x <= kCells; ++x) {
            GraphPoint at;
            at.uv = {static_cast<float>(x) / kCells, static_cast<float>(y) / kCells};
            at.random = 0.5f;
            at.world = at.place = Vec3{at.uv.x - 0.5f, 0.5f - at.uv.y, 0};
            at.normal = {0, 0, 1};
            ImU32& out = view[static_cast<std::size_t>(y * (kCells + 1) + x)];
            if (!ball) {
                out = shown(p.run(at, sample).color);
                continue;
            }
            const float u = at.place.x * 2.1f, v = at.place.y * 2.1f, r = u * u + v * v;
            at.normal = Vec3{u, v, std::sqrt(std::max(1 - r, 0.0f))};
            at.normal = normalizedOrZero(at.normal);
            at.world = at.place = at.normal * 0.5f;
            at.facing = at.normal.z;
            const GraphSurface s = p.run(at, sample);
            const float light = std::max(dot(at.normal, normalizedOrZero(Vec3{-0.5f, 0.6f, 0.7f})), 0.0f);
            const float shine = std::pow(light, 2 + 60 * (1 - s.roughness)) * (1 - s.roughness);
            const Vec3 c = s.color * (0.18f + light * 0.95f) + (s.metallic > 0.5f ? s.color : Vec3{1, 1, 1}) * shine * 0.8f + s.glow;
            out = r > 1 ? (shown(c) & 0x00FFFFFFu) : shown(c);
        }
    }
    if (pending) nodeViewsLoading_ = 2;
    return view;
}

void Editor::deleteNodes() {
    editNodes([&](MaterialGraph& g) {
        const std::size_t before = g.nodes.size();
        for (const int id : nodesPicked_) {
            if (const MaterialGraph::Node* n = g.find(id); n != nullptr && !n->kind->out.empty()) g.remove(id);
        }
        return g.nodes.size() != before;
    });
    nodesPicked_.clear();
}

void Editor::duplicateNodes() {
    std::vector<int> made;
    editNodes([&](MaterialGraph& g) {
        std::map<int, int> copies;
        for (const int id : nodesPicked_) {
            const MaterialGraph::Node* n = g.find(id);
            if (n == nullptr || n->kind->out.empty()) continue;
            const MaterialGraph::Node from = *n;
            const int copy = g.add(from.kind->name, {from.at.x + 30, from.at.y + 30});
            if (copy == 0) break;
            g.find(copy)->values = from.values;
            g.find(copy)->picture = from.picture;
            copies[id] = copy;
            made.push_back(copy);
        }
        const std::vector<MaterialGraph::Link> links = g.links;
        for (const MaterialGraph::Link& l : links) {
            if (copies.count(l.to) != 0) g.connect(copies.count(l.from) != 0 ? copies[l.from] : l.from, l.output, copies[l.to], l.input);
        }
        return !made.empty();
    });
    if (!made.empty()) nodesPicked_ = made;
}

// Undo, save and so on mean the material while its panel has the focus.
bool Editor::nodesShortcut(const std::string& action) {
    if ((!nodesFocused_ && !materialFocused_) || materialName_.empty()) return false;
    if (action == "Undo") materialStep(materialUndo_, materialRedo_);
    else if (action == "Redo") materialStep(materialRedo_, materialUndo_);
    else if (action == "Save scene" && materialDirty_) saveMaterial();
    else if (!nodesFocused_) return false;
    else if (action == "Delete") deleteNodes();
    else if (action == "Duplicate") duplicateNodes();
    else if (action == "Frame selection") nodesFit_ = true;
    else if (action == "Select all") {
        nodesPicked_.clear();
        for (const MaterialGraph::Node& n : world_.assets.materials()[static_cast<std::size_t>(world_.assets.material(materialName_))].graph.nodes) nodesPicked_.push_back(n.id);
    } else return false;
    return true;
}

void Editor::drawNodes() {
    nodesFocused_ = false;
    if (!beginPanel("Nodes", materialDirty_ ? ImGuiWindowFlags_UnsavedDocument : 0)) return;
    nodesFocused_ = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (materialName_.empty()) {
        if (const MeshRenderer* m = world_.scene.get<MeshRenderer>(primary()); m != nullptr) materialName_ = m->material;
    }
    watchMaterial();
    if (ImGui::GetActiveID() != materialEditing_) materialEditing_ = 0;
    nodeViewsLoading_ = std::max(nodeViewsLoading_ - 1, 0);
    std::string name = materialName_;
    ImGui::SetNextItemWidth(260);
    if (assetPicker("##material", name, FieldKind::Material) && !name.empty()) {
        materialName_ = name;
        materialDirty_ = false;
        watchMaterial();
    }
    if (const MeshRenderer* m = world_.scene.get<MeshRenderer>(primary()); m != nullptr && m->material != materialName_ && !m->material.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Of the selected object")) {
            materialName_ = m->material;
            materialDirty_ = false;
            watchMaterial();
        }
    }
    if (materialName_.empty()) {
        ImGui::TextDisabled("%s", "Pick a material, or select an object that has one.");
        ImGui::End();
        return;
    }
    const int id = world_.assets.material(materialName_);
    const MaterialAsset& m = world_.assets.materials()[static_cast<std::size_t>(id)];
    const bool fixed = materialName_.rfind("builtin:", 0) == 0 || materialName_.find('#') != std::string::npos;
    if (m.graph.empty()) {
        if (fixed) ImGui::TextDisabled("%s", "This material belongs to the engine or to a model. Create one of your own in Assets.");
        else {
            ImGui::TextDisabled("%s", "This material has plain settings. Nodes can mix patterns, pictures and time into anything.");
            if (ImGui::Button(ICON_FA_DIAGRAM_PROJECT "  Make it of nodes")) deferred_.push_back([this] { makeNodes(); });
        }
        ImGui::End();
        return;
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!materialDirty_);
    if (ImGui::Button(ICON_FA_FLOPPY_DISK)) saveMaterial();
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s", "Save the material");
    ImGui::SameLine();
    ImGui::BeginDisabled(materialUndo_.empty());
    if (ImGui::Button(ICON_FA_ROTATE_LEFT)) deferred_.push_back([this] { materialStep(materialUndo_, materialRedo_); });
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(materialRedo_.empty());
    if (ImGui::Button(ICON_FA_ROTATE_RIGHT)) deferred_.push_back([this] { materialStep(materialRedo_, materialUndo_); });
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(nodesPictures_ ? ICON_FA_EYE : ICON_FA_EYE_SLASH)) nodesPictures_ = !nodesPictures_;
    ImGui::SetItemTooltip("%s", "Show what comes out of each node");
    ImGui::SameLine(0, 16);
    if (!m.program->trouble.empty()) ImGui::TextColored(ImColor(255, 110, 90), ICON_FA_TRIANGLE_EXCLAMATION "  %s", m.program->trouble.c_str());
    else {
        ImGui::TextColored(kDim, "%d steps, weight %d, %zu of %zu pictures", m.program->steps, m.program->weight, m.program->pictures.size(), MaterialProgram::kMaxPictures);
        ImGui::SetItemTooltip("%s", "What a pixel costs. Noise counts 8 for each layer of detail, cells count 30, everything else 1.\nWhat is never used or always the same costs nothing.");
    }

    const MaterialGraph& graph = m.graph;
    std::function<bool(MaterialGraph&)> change;  // Done at the end, so that nothing moves while it is drawn.
    const float height = ImGui::GetContentRegionAvail().y;
    const ImVec2 size(std::max(160.0f, ImGui::GetContentRegionAvail().x - 268), height);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(20, 20, 22, 255));
    if (ImGui::BeginChild("canvas", size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove)) drawNodeCanvas(graph, size, change);
    ImGui::EndChild();
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::BeginChild("details", ImVec2(0, height), ImGuiChildFlags_Borders)) drawNodeDetails(m, change);
    ImGui::EndChild();
    if (change) {
        if (fixed) nodesPicked_.clear();
        else editNodes(change);
    }
    ImGui::End();
}

void Editor::drawNodeCanvas(const MaterialGraph& graph, const ImVec2& size, std::function<bool(MaterialGraph&)>& change) {
    ImDrawList* list = ImGui::GetWindowDrawList();
    ImGuiIO& io = ImGui::GetIO();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    nodesOrigin_ = origin;
    if (nodesFit_ && size.x > 200 && size.y > 60) {
        nodesFit_ = false;
        ImVec2 lo(1e9f, 1e9f), hi(-1e9f, -1e9f);
        for (const MaterialGraph::Node& n : graph.nodes) {
            if (!nodesPicked_.empty() && std::find(nodesPicked_.begin(), nodesPicked_.end(), n.id) == nodesPicked_.end()) continue;
            lo = ImVec2(std::min(lo.x, n.at.x), std::min(lo.y, n.at.y));
            hi = ImVec2(std::max(hi.x, n.at.x + kWidth), std::max(hi.y, n.at.y + heightOf(n, nodesPictures_)));
        }
        nodesZoom_ = std::clamp(std::min((size.x - 50) / (hi.x - lo.x), (size.y - 50) / (hi.y - lo.y)), 0.25f, 1.0f);
        nodesPan_ = ImVec2((size.x - (lo.x + hi.x) * nodesZoom_) / 2 - 8, (size.y - (lo.y + hi.y) * nodesZoom_) / 2 - 8);
    }
    ImGui::InvisibleButton("space", ImVec2(std::max(size.x - 16, 1.0f), std::max(size.y - 16, 1.0f)), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = io.MousePos;
    if (hovered && io.MouseWheel != 0) {
        const float zoom = std::clamp(nodesZoom_ * std::pow(1.15f, io.MouseWheel), 0.25f, 2.0f);
        const ImVec2 at(mouse.x - origin.x, mouse.y - origin.y);
        nodesPan_ = ImVec2(at.x - (at.x - nodesPan_.x) * zoom / nodesZoom_, at.y - (at.y - nodesPan_.y) * zoom / nodesZoom_);
        nodesZoom_ = zoom;
    }
    if ((hovered || ImGui::IsItemActive()) && ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0)) nodesPan_ = ImVec2(nodesPan_.x + io.MouseDelta.x, nodesPan_.y + io.MouseDelta.y);
    const float z = nodesZoom_;
    const auto at = [&](float x, float y) { return ImVec2(origin.x + nodesPan_.x + x * z, origin.y + nodesPan_.y + y * z); };
    const float grid = 24 * z * (z < 0.5f ? 4.0f : 1.0f);
    for (float x = std::fmod(nodesPan_.x, grid); x < size.x; x += grid) list->AddLine(ImVec2(origin.x + x, origin.y), ImVec2(origin.x + x, origin.y + size.y), IM_COL32(255, 255, 255, 8));
    for (float y = std::fmod(nodesPan_.y, grid); y < size.y; y += grid) list->AddLine(ImVec2(origin.x, origin.y + y), ImVec2(origin.x + size.x, origin.y + y), IM_COL32(255, 255, 255, 8));

    if (graph.nodes.size() < 3) list->AddText(ImVec2(origin.x + 6, origin.y + size.y - 34), IM_COL32(120, 122, 130, 255), "Right click or Space to add a node. Drag from a dot to connect.");

    const auto pin = [&](const MaterialGraph::Node& n, int i, bool output) {
        const float row = static_cast<float>(output ? i : i + static_cast<int>(n.kind->out.size()));
        return at(n.at.x + (output ? kWidth : 0), n.at.y + kHead + 4 + (row + 0.5f) * kRow);
    };
    const auto picked = [&](int node) { return std::find(nodesPicked_.begin(), nodesPicked_.end(), node) != nodesPicked_.end(); };
    const auto near = [&](const ImVec2& p, float r) { return std::hypot(mouse.x - p.x, mouse.y - p.y) < r; };

    // What is under the mouse. The last one is drawn on top.
    int overNode = 0;
    Wire overPin;
    bool overNumber = false;
    for (const MaterialGraph::Node& n : graph.nodes) {
        const ImVec2 a = at(n.at.x, n.at.y), b = at(n.at.x + kWidth, n.at.y + heightOf(n, nodesPictures_));
        if (mouse.x >= a.x && mouse.x < b.x && mouse.y >= a.y && mouse.y < b.y) {
            overNode = n.id;
            overPin = {};
            overNumber = false;
        }
        for (const bool output : {true, false}) {
            const std::vector<NodePin>& pins = output ? n.kind->out : n.kind->in;
            for (int i = 0; i < static_cast<int>(pins.size()); ++i) {
                const ImVec2 p = pin(n, i, output);
                if (near(p, std::max(11 * z, 7.0f))) {
                    overNode = n.id;
                    overPin = {n.id, i, output};
                } else if (!output && overNode == n.id && overPin.node == 0 && pins[static_cast<std::size_t>(i)].rest == NodePin::Value && pins[static_cast<std::size_t>(i)].size == 1 && graph.into(n.id, i) == nullptr && std::fabs(mouse.y - p.y) < kRow * 0.5f * z && mouse.x > b.x - 62 * z) {
                    overPin = {n.id, i, false};
                    overNumber = true;
                }
            }
        }
    }
    const Wire target = overNumber ? Wire{} : overPin;
    if (!hovered && !ImGui::IsItemActive()) overNode = 0;

    const auto wire = [&](const ImVec2& a, const ImVec2& b, ImU32 color, float width) {
        const float bend = std::clamp(std::fabs(b.x - a.x) * 0.5f, 24 * z, 120 * z);
        list->AddBezierCubic(a, ImVec2(a.x + bend, a.y), ImVec2(b.x - bend, b.y), b, color, width);
    };
    for (const MaterialGraph::Link& l : graph.links) {
        const MaterialGraph::Node* a = graph.find(l.from);
        const MaterialGraph::Node* b = graph.find(l.to);
        const bool chosen = picked(l.from) || picked(l.to);
        wire(pin(*a, l.output, true), pin(*b, l.input, false), chosen ? kAccent : (pinColor(a->kind->out[static_cast<std::size_t>(l.output)]) & 0x00FFFFFFu) | 0xB0000000u, (chosen ? 2.5f : 2.0f) * std::max(z, 0.6f));
    }

    ImGui::PushFont(nullptr, std::max(14 * z, 4.0f));
    const bool words = z > 0.4f;
    for (const MaterialGraph::Node& n : graph.nodes) {
        const float h = heightOf(n, nodesPictures_);
        const ImVec2 a = at(n.at.x, n.at.y), b = at(n.at.x + kWidth, n.at.y + h);
        if (b.x < origin.x || b.y < origin.y || a.x > origin.x + size.x || a.y > origin.y + size.y) continue;
        list->AddRectFilled(a, b, IM_COL32(44, 45, 50, 245), 6 * z);
        list->AddRectFilled(a, ImVec2(b.x, a.y + kHead * z), headColor(n.kind->group), 6 * z, ImDrawFlags_RoundCornersTop);
        list->AddRect(a, b, picked(n.id) ? kAccent : (overNode == n.id ? IM_COL32(180, 182, 190, 255) : IM_COL32(74, 76, 84, 255)), 6 * z, 0, picked(n.id) ? 2.0f : 1.0f);
        list->PushClipRect(a, b, true);
        if (words) list->AddText(ImVec2(a.x + 8 * z, a.y + 4 * z), IM_COL32(240, 240, 244, 255), n.kind->label);
        list->PopClipRect();
        for (const bool output : {true, false}) {
            const std::vector<NodePin>& pins = output ? n.kind->out : n.kind->in;
            for (int i = 0; i < static_cast<int>(pins.size()); ++i) {
                const NodePin& p = pins[static_cast<std::size_t>(i)];
                const ImVec2 c = pin(n, i, output);
                const bool linked = output || graph.into(n.id, i) != nullptr;
                const bool over = target.node == n.id && target.pin == i && target.output == output;
                list->AddCircleFilled(c, (over ? 6.5f : 4.5f) * z, pinColor(p));
                if (!linked) list->AddCircleFilled(c, 2.6f * z, IM_COL32(30, 30, 34, 255));
                if (!words) continue;
                const float w = ImGui::CalcTextSize(p.name).x;
                list->AddText(ImVec2(output ? c.x - 10 * z - w : c.x + 10 * z, c.y - 8 * z), IM_COL32(205, 206, 212, 255), p.name);
                if (linked || p.rest > NodePin::Color) continue;
                const Vec4& v = n.values[static_cast<std::size_t>(i)];
                if (p.rest == NodePin::Color) {
                    list->AddRectFilled(ImVec2(b.x - 34 * z, c.y - 6 * z), ImVec2(b.x - 8 * z, c.y + 6 * z), ImGui::ColorConvertFloat4ToU32(ImVec4(std::min(v.x, 1.0f), std::min(v.y, 1.0f), std::min(v.z, 1.0f), 1)), 3 * z);
                } else if (p.size == 1) {
                    char text[24];
                    std::snprintf(text, sizeof text, "%.3g", static_cast<double>(v.x));
                    const bool warm = (overNumber && overPin.node == n.id && overPin.pin == i) || (nodesTurn_.node == n.id && nodesTurn_.pin == i);
                    list->AddRectFilled(ImVec2(b.x - 60 * z, c.y - 8 * z), ImVec2(b.x - 8 * z, c.y + 8 * z), warm ? IM_COL32(74, 76, 84, 255) : IM_COL32(30, 31, 35, 255), 3 * z);
                    list->AddText(ImVec2(b.x - 12 * z - ImGui::CalcTextSize(text).x, c.y - 8 * z), IM_COL32(225, 226, 230, 255), text);
                }
            }
        }
        if (nodesPictures_) {
            const std::vector<ImU32>& view = nodeView(graph, n.id);
            const float side = kPicture * z, left = (a.x + b.x - side) / 2, top = b.y - side - 6 * z;
            const float cell = side / kCells;
            for (int y = 0; y < kCells; ++y) {
                for (int x = 0; x < kCells; ++x) {
                    const ImU32* c = &view[static_cast<std::size_t>(y * (kCells + 1) + x)];
                    list->AddRectFilledMultiColor(ImVec2(left + static_cast<float>(x) * cell, top + static_cast<float>(y) * cell), ImVec2(left + static_cast<float>(x + 1) * cell, top + static_cast<float>(y + 1) * cell), c[0], c[1], c[kCells + 2], c[kCells + 1]);
                }
            }
        }
    }
    ImGui::PopFont();

    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        nodesMoved_ = false;
        if (target.node != 0) {
            nodesWire_ = target;
            // What is connected already comes off.
            if (const MaterialGraph::Link* l = target.output ? nullptr : graph.into(target.node, target.pin); l != nullptr) {
                nodesWire_ = {l->from, l->output, true};
                change = [t = target](MaterialGraph& g) { return std::erase_if(g.links, [&](const MaterialGraph::Link& k) { return k.to == t.node && k.input == t.pin; }) > 0; };
            }
        } else if (overNumber) {
            nodesTurn_ = overPin;
            if (!picked(overNode)) nodesPicked_ = {overNode};
        } else if (overNode != 0) {
            if (io.KeyShift || io.KeyCtrl) {
                if (picked(overNode)) std::erase(nodesPicked_, overNode);
                else nodesPicked_.push_back(overNode);
            } else if (!picked(overNode)) {
                nodesPicked_ = {overNode};
            }
            nodesDrag_ = true;
        } else {
            if (!io.KeyShift) nodesPicked_.clear();
            nodesBox_ = true;
            nodesBoxStart_ = mouse;
        }
    }
    if (nodesTurn_.node != 0) {
        const MaterialGraph::Node* n = graph.find(nodesTurn_.node);
        if (n == nullptr || !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            nodesTurn_ = {};
        } else if (io.MouseDelta.x != 0) {
            const NodePin& p = n->kind->in[static_cast<std::size_t>(nodesTurn_.pin)];
            const float now = n->values[static_cast<std::size_t>(nodesTurn_.pin)].x;
            const float speed = (p.hi > p.lo ? (p.hi - p.lo) / 300 : std::max(std::fabs(now), 0.1f) / 120) * (io.KeyShift ? 0.1f : 1.0f);
            const float next = p.hi > p.lo ? std::clamp(now + io.MouseDelta.x * speed, p.lo, p.hi) : now + io.MouseDelta.x * speed;
            change = [t = nodesTurn_, next](MaterialGraph& g) {
                g.find(t.node)->values[static_cast<std::size_t>(t.pin)].x = next;
                return true;
            };
        }
    }
    if (nodesDrag_ && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3)) {
        nodesMoved_ = true;
        // Only where they are: the material stays as it is.
        MaterialGraph& g = world_.assets.materials()[static_cast<std::size_t>(world_.assets.material(materialName_))].graph;
        for (const int id : nodesPicked_) {
            if (MaterialGraph::Node* n = g.find(id)) n->at = {n->at.x + io.MouseDelta.x / z, n->at.y + io.MouseDelta.y / z};
        }
    }
    if (nodesBox_) {
        const ImVec2 lo(std::min(mouse.x, nodesBoxStart_.x), std::min(mouse.y, nodesBoxStart_.y)), hi(std::max(mouse.x, nodesBoxStart_.x), std::max(mouse.y, nodesBoxStart_.y));
        list->AddRectFilled(lo, hi, IM_COL32(255, 138, 30, 30));
        list->AddRect(lo, hi, IM_COL32(255, 138, 30, 180));
        for (const MaterialGraph::Node& n : graph.nodes) {
            const ImVec2 a = at(n.at.x, n.at.y), b = at(n.at.x + kWidth, n.at.y + heightOf(n, nodesPictures_));
            if (a.x < hi.x && b.x > lo.x && a.y < hi.y && b.y > lo.y && !picked(n.id) && std::hypot(hi.x - lo.x, hi.y - lo.y) > 4) nodesPicked_.push_back(n.id);
        }
    }
    bool open = false;
    if (nodesWire_.node != 0) {
        const MaterialGraph::Node* n = graph.find(nodesWire_.node);
        if (n == nullptr) {
            nodesWire_ = {};
        } else if (!ImGui::IsPopupOpen("add")) {
            const ImVec2 from = pin(*n, nodesWire_.pin, nodesWire_.output);
            wire(nodesWire_.output ? from : mouse, nodesWire_.output ? mouse : from, kAccent, 2.5f);
            if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
                if (target.node != 0 && target.output != nodesWire_.output) {
                    const Wire a = nodesWire_.output ? nodesWire_ : target, b = nodesWire_.output ? target : nodesWire_;
                    change = [a, b](MaterialGraph& g) { return g.connect(a.node, a.pin, b.node, b.pin); };
                    nodesWire_ = {};
                } else if (overNode == 0 && hovered && std::hypot(mouse.x - from.x, mouse.y - from.y) > 30) {
                    open = true;  // Into nothing: what should be there?
                } else {
                    nodesWire_ = {};
                }
            }
        }
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (nodesDrag_ && nodesMoved_) materialEdited();
        nodesDrag_ = nodesBox_ = false;
    }
    if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) open = true;
    if (nodesFocused_ && !io.WantTextInput && hovered && ImGui::IsKeyPressed(ImGuiKey_Space, false)) open = true;
    if (open) {
        nodesAddAt_ = ImVec2((mouse.x - origin.x - nodesPan_.x) / z, (mouse.y - origin.y - nodesPan_.y) / z);
        nodesSearch_.clear();
        ImGui::OpenPopup("add");
    }
    ImGui::SetNextWindowSizeConstraints(ImVec2(220, 0), ImVec2(260, 380));
    if (ImGui::BeginPopup("add")) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(-1);
        const bool enter = ImGui::InputTextWithHint("##search", "Search nodes", &nodesSearch_, ImGuiInputTextFlags_EnterReturnsTrue);
        const char* group = "";
        bool first = true;
        for (const NodeKind& k : nodeKinds()) {
            if (k.out.empty() || (!nodesSearch_.empty() && !sees(k.label, nodesSearch_) && !sees(k.group, nodesSearch_))) continue;
            if (nodesWire_.node != 0 && nodesWire_.output && k.in.empty()) continue;
            if (std::string(group) != k.group) ImGui::TextColored(kDim, "%s", group = k.group);
            const bool take = ImGui::Selectable(k.label) || (enter && first);
            if (k.tip[0] != 0) ImGui::SetItemTooltip("%s", k.tip);
            first = false;
            if (!take) continue;
            addNode(k.name, {nodesAddAt_.x, nodesAddAt_.y});
            ImGui::CloseCurrentPopup();
            break;
        }
        ImGui::EndPopup();
    } else if (!open && nodesWire_.node != 0 && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        nodesWire_ = {};  // The list was closed without a choice.
    }
}

// Next to where a wire was let go, it is connected right away.
int Editor::addNode(const std::string& kind, Vec2 at) {
    int made = 0;
    editNodes([&](MaterialGraph& g) {
        made = g.add(kind, at);
        if (made == 0) return false;
        MaterialGraph::Node& n = *g.find(made);
        if (nodesWire_.node != 0 && !nodesWire_.output) n.at.x -= kWidth;
        if (nodesWire_.node != 0 && nodesWire_.output) {
            // Where something of this size fits best: coordinates into coordinates, a color into a color.
            const NodePin& from = g.find(nodesWire_.node)->kind->out[static_cast<std::size_t>(nodesWire_.pin)];
            int best = 0;
            for (int i = static_cast<int>(n.kind->in.size()) - 1; i >= 0; --i) {
                const NodePin& p = n.kind->in[static_cast<std::size_t>(i)];
                if (p.rest == from.rest && p.size == from.size) best = i;
            }
            g.connect(nodesWire_.node, nodesWire_.pin, made, best);
        } else if (nodesWire_.node != 0) {
            g.connect(made, 0, nodesWire_.node, nodesWire_.pin);
        }
        return true;
    });
    nodesWire_ = {};
    if (made != 0) nodesPicked_ = {made};
    return made;
}

void Editor::drawNodeDetails(const MaterialAsset& m, std::function<bool(MaterialGraph&)>& change) {
    const MaterialGraph::Node* n = nodesPicked_.size() == 1 ? m.graph.find(nodesPicked_[0]) : nullptr;
    if (n == nullptr) {
        ImGui::TextColored(kDim, "%s", "Material");
        MaterialAsset& own = world_.assets.materials()[static_cast<std::size_t>(world_.assets.material(materialName_))];
        bool changed = ImGui::Checkbox("See-through", &own.transparent);
        ImGui::SetItemTooltip("%s", "Blends with what is behind it, by Alpha");
        changed |= ImGui::Checkbox("Two sides", &own.twoSided);
        bool holes = own.alphaCut > 0;
        if (ImGui::Checkbox("Holes", &holes)) {
            own.alphaCut = holes ? 0.5f : 0.0f;
            changed = true;
        }
        ImGui::SetItemTooltip("%s", "Nothing is drawn where Alpha is below this");
        if (holes) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1);
            changed |= ImGui::SliderFloat("##cut", &own.alphaCut, 0.01f, 1, "%.2f");
        }
        if (changed) {
            world_.assets.touchMaterials();
            materialEdited();
        }
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, kDim);
        ImGui::TextWrapped("%s", "Right click or Space adds a node. Drag from a dot to connect, and off an input to take a wire away. Numbers can be dragged. Middle button and wheel move the view, F shows everything.");
        ImGui::PopStyleColor();
        return;
    }
    ImGui::TextUnformatted(n->kind->label);
    if (n->kind->tip[0] != 0) {
        ImGui::PushStyleColor(ImGuiCol_Text, kDim);
        ImGui::TextWrapped("%s", n->kind->tip);
        ImGui::PopStyleColor();
    }
    ImGui::Separator();
    ImGui::PushID(n->id);
    if (n->kind->picture != 0) {
        std::string file = n->picture;
        ImGui::SetNextItemWidth(-1);
        if (assetPicker("##picture", file, FieldKind::Texture)) {
            change = [id = n->id, file](MaterialGraph& g) {
                g.find(id)->picture = file;
                return true;
            };
        }
    }
    for (int i = 0; i < static_cast<int>(n->kind->in.size()); ++i) {
        const NodePin& p = n->kind->in[static_cast<std::size_t>(i)];
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(p.name);
        ImGui::SameLine(96);
        ImGui::SetNextItemWidth(-1);
        if (const MaterialGraph::Link* l = m.graph.into(n->id, i); l != nullptr) {
            ImGui::TextColored(kDim, "%s", m.graph.find(l->from)->kind->label);
            continue;
        }
        if (p.rest > NodePin::Color) {
            ImGui::TextColored(kDim, "%s", p.rest == NodePin::Uv ? "Of the mesh" : (p.rest == NodePin::Place ? "On the object" : "Of the mesh"));
            continue;
        }
        Vec4 v = n->values[static_cast<std::size_t>(i)];
        ImGui::PushID(i);
        bool changed = false;
        if (p.rest == NodePin::Color) changed = ImGui::ColorEdit3("##v", &v.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
        else if (p.hi > p.lo) changed = ImGui::SliderFloat("##v", &v.x, p.lo, p.hi, "%.3g");
        else changed = ImGui::DragScalarN("##v", ImGuiDataType_Float, &v.x, p.size, 0.01f, nullptr, nullptr, "%.3g");
        ImGui::PopID();
        if (changed) {
            change = [id = n->id, i, v](MaterialGraph& g) {
                g.find(id)->values[static_cast<std::size_t>(i)] = v;
                return true;
            };
        }
    }
    ImGui::PopID();
}

}  // namespace orange
