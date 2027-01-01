#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <cfloat>
#include <fstream>
#include <sstream>
#include <unordered_set>

#include "editor/Editor.h"
#include "engine/core/Log.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace fs = std::filesystem;

namespace orange {
namespace {

bool hidden(const fs::path& path) {
    const std::string name = path.filename().string();
    return name.empty() || name[0] == '.' || name == "build" || name.ends_with(".blend.glb") || name.ends_with(".blend1");
}

const char* const kNewFlow = R"({
 "nodes": [
  {"id": 1, "kind": "update", "at": [0, 0]},
  {"id": 2, "kind": "turn", "at": [460, 0]},
  {"id": 3, "kind": "multiply", "at": [230, 110]},
  {"id": 4, "kind": "get", "at": [0, 150], "values": {"Variable": "speed"}},
  {"id": 5, "kind": "vector", "at": [0, 220], "values": {"Y": 1}},
  {"id": 6, "kind": "multiply", "at": [230, 210]}
 ],
 "links": [[1, "then", 2, "in"], [1, "Seconds", 3, "A"], [4, "Value", 3, "B"], [3, "Product", 6, "A"], [5, "Vector", 6, "B"], [6, "Product", 2, "By"]],
 "variables": [{"name": "speed", "type": "number", "value": 90, "shown": true}]
}
)";

const char* const kNewScript = R"(-- Attach this to an entity with a Script component.
local Script = {
  properties = {
    speed = 90, -- Shown and editable in the inspector.
  },
}

function Script:start()
end

function Script:update(dt)
  self.entity.rotation = self.entity.rotation + vec3(0, self.speed * dt, 0)
end

function Script:on_collision(other, point, impulse)
end

return Script
)";

}  // namespace

std::string Editor::uniqueName(const fs::path& folder, const std::string& stem, const std::string& extension) {
    std::string name = stem + extension;
    for (int i = 2; fs::exists(folder / name); ++i) name = stem + "_" + std::to_string(i) + extension;
    return name;
}

void Editor::importFile(const fs::path& file) {
    std::error_code ec;
    const std::string name = uniqueName(folder_, file.stem().string(), file.extension().string());
    fs::copy(file, folder_ / name, fs::copy_options::recursive, ec);
    if (ec) {
        ORANGE_ERROR("Cannot import %s: %s", file.string().c_str(), ec.message().c_str());
        return;
    }
    // A .gltf refers to buffers and images beside it, an .obj to its .mtl.
    std::vector<std::string> extra;
    if (file.extension() == ".gltf") {
        std::ifstream in(file);
        const Json j = Json::parse(in, nullptr, false);
        for (const char* key : {"buffers", "images"}) {
            if (!j.is_object() || !j.contains(key)) continue;
            for (const Json& item : j[key]) {
                const std::string uri = item.value("uri", std::string());
                if (!uri.empty() && uri.rfind("data:", 0) != 0 && uri.find("..") == std::string::npos) extra.push_back(uri);
            }
        }
    }
    for (const std::string& uri : extra) {
        if (fs::path(uri).is_absolute()) continue;
        fs::create_directories((folder_ / uri).parent_path(), ec);
        fs::copy_file(file.parent_path() / uri, folder_ / uri, fs::copy_options::skip_existing, ec);
        if (ec) ORANGE_WARN("%s needs %s, which could not be copied", name.c_str(), uri.c_str());
    }
    ORANGE_INFO("Imported %s", name.c_str());
    selectedAsset_ = (folder_ / name).lexically_relative(project_.root).generic_string();
    if (assetType(name) == AssetType::Blend) blendModel(selectedAsset_, {});
}

void Editor::openAsset(const fs::path& path) {
    std::error_code ec;
    if (fs::is_directory(path, ec)) {
        folder_ = path;
        return;
    }
    const std::string name = path.lexically_relative(project_.root).generic_string();
    switch (assetType(path)) {
        case AssetType::Scene: guarded([this, name] { openScene(name); }); break;
        case AssetType::Script: openScript(name); break;
        case AssetType::Recording: guarded([this, name] { openRecording((project_.root / name).string()); }); break;
        case AssetType::Prefab:
        case AssetType::Blend:
        case AssetType::Shape:
        case AssetType::Model: deferred_.push_back([this, name] {
            const Vec3 at = camera.position + rotate(camera.rotation(), Vec3{0, 0, -1}) * 8.0f;
            const Vec3 ground{at.x, std::max(at.y, 0.0f), at.z};
            instantiateAsset(name, &ground);
        }); break;
        case AssetType::Material:
            materialName_ = name;
            showPanel(world_.assets.materials()[static_cast<std::size_t>(world_.assets.material(name))].graph.empty() ? "Material" : "Nodes");
            break;
        case AssetType::Animation:
            if (openGraph(name)) showPanel("Animation");
            break;
        case AssetType::Sound: world_.audio.play(name, PlaySound{.volume = 0.8f, .group = SoundGroup::Interface}); break;
        default: break;
    }
}

void Editor::drawFolderTree(const fs::path& folder) {
    std::error_code ec;
    std::vector<fs::path> children;
    for (const fs::directory_entry& e : fs::directory_iterator(folder, ec)) {
        if (e.is_directory(ec) && !hidden(e.path())) children.push_back(e.path());
    }
    std::sort(children.begin(), children.end());
    const bool root = folder == project_.root;
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
    if (children.empty()) flags |= ImGuiTreeNodeFlags_Leaf;
    if (root) flags |= ImGuiTreeNodeFlags_DefaultOpen;
    if (folder == folder_) flags |= ImGuiTreeNodeFlags_Selected;
    const std::string label = root ? project_.name : folder.filename().string();
    const bool open = ImGui::TreeNodeEx(folder.string().c_str(), flags, ICON_FA_FOLDER "  %s", label.c_str());
    if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) folder_ = folder;
    if (!open) return;
    for (const fs::path& c : children) drawFolderTree(c);
    ImGui::TreePop();
}

void Editor::drawAssets() {
    if (!beginPanel("Assets")) return;
    std::error_code ec;
    if (!fs::is_directory(folder_, ec)) folder_ = project_.root;
    if (ImGui::BeginChild("folders", ImVec2(190, 0), ImGuiChildFlags_ResizeX | ImGuiChildFlags_Borders)) drawFolderTree(project_.root);
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginGroup();
    // Breadcrumbs
    fs::path walk = project_.root;
    if (ImGui::SmallButton(project_.name.c_str())) folder_ = project_.root;
    const fs::path relative = folder_.lexically_relative(project_.root);
    for (const fs::path& part : fs::path(relative == "." ? fs::path() : relative)) {
        walk /= part;
        ImGui::SameLine(0, 4);
        ImGui::TextDisabled("/");
        ImGui::SameLine(0, 4);
        if (ImGui::SmallButton(part.string().c_str())) folder_ = walk;
    }
    ImGui::SameLine();
    const float right = ImGui::GetContentRegionAvail().x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, right - 330));
    ImGui::SetNextItemWidth(170);
    ImGui::InputTextWithHint("##filter", ICON_FA_MAGNIFYING_GLASS "  Search project", &assetFilter_);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(70);
    ImGui::SliderFloat("##size", &assetSize_, 54, 130, "");
    ImGui::SameLine();
    if (ImGui::Button(ICON_FA_PLUS " New")) ImGui::OpenPopup("new");
    const auto create = [&](const char* stem, const char* extension, const std::string& text) {
        const std::string name = uniqueName(folder_, stem, extension);
        std::ofstream(folder_ / name) << text;
        selectedAsset_ = (folder_ / name).lexically_relative(project_.root).generic_string();
        return selectedAsset_;
    };
    const auto newMenu = [&] {
        if (ImGui::MenuItem("Folder")) fs::create_directory(folder_ / uniqueName(folder_, "folder", ""), ec);
        if (ImGui::MenuItem("Script")) openScript(create("script", ".lua", kNewScript));
        if (ImGui::MenuItem("Script of nodes")) openFlow(create("script", ".flow", kNewFlow));
        if (ImGui::MenuItem("Animation graph")) {
            const std::string name = create("animation", ".anim", "");
            createGraph(name, "");
            if (openGraph(name)) showPanel("Animation");
        }
        if (ImGui::MenuItem("Material")) {
            MaterialAsset fresh;
            Json j;
            JsonWriter w{j};
            fresh.reflect(w);
            materialName_ = create("material", ".mat", j.dump(1) + "\n");
            materialDirty_ = false;
            showPanel("Material");
        }
    };
    if (ImGui::BeginPopup("new")) {
        newMenu();
        ImGui::EndPopup();
    }

    std::vector<fs::directory_entry> entries;
    if (assetFilter_.empty()) {
        for (const fs::directory_entry& e : fs::directory_iterator(folder_, ec)) {
            if (!hidden(e.path())) entries.push_back(e);
        }
    } else {
        for (fs::recursive_directory_iterator it(project_.root, fs::directory_options::skip_permission_denied, ec), end; it != end && !ec; it.increment(ec)) {
            if (hidden(it->path())) {
                if (it->is_directory(ec)) it.disable_recursion_pending();
                continue;
            }
            if (it->path().filename().string().find(assetFilter_) != std::string::npos && entries.size() < 400) entries.push_back(*it);
        }
    }
    std::sort(entries.begin(), entries.end(), [&](const fs::directory_entry& a, const fs::directory_entry& b) {
        const bool da = a.is_directory(ec);
        const bool db = b.is_directory(ec);
        return da != db ? da : a.path().filename() < b.path().filename();
    });

    if (ImGui::BeginChild("grid", ImVec2(0, 0), ImGuiChildFlags_None)) {
        const float cell = assetSize_ + 14;
        const int columns = std::max(1, static_cast<int>(ImGui::GetContentRegionAvail().x / cell));
        ImDrawList* list = ImGui::GetWindowDrawList();
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const fs::path& path = entries[i].path();
            const bool folder = entries[i].is_directory(ec);
            const AssetType type = folder ? AssetType::Folder : assetType(path);
            const std::string name = path.lexically_relative(project_.root).generic_string();
            if (static_cast<int>(i) % columns != 0) ImGui::SameLine(0, 6);
            ImGui::PushID(static_cast<int>(i));
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const ImVec2 size(cell - 4, assetSize_ + 24);
            const bool chosen = name == selectedAsset_;
            if (ImGui::InvisibleButton("item", size)) selectedAsset_ = name;
            const bool hovered = ImGui::IsItemHovered();
            if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) openAsset(path);
            if (hovered) ImGui::SetItemTooltip("%s", name.c_str());
            if (chosen || hovered) list->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), chosen ? IM_COL32(255, 138, 30, 50) : IM_COL32(255, 255, 255, 14), 6);
            if (ImGui::BeginDragDropSource()) {
                ImGui::SetDragDropPayload(kAssetPayload, name.c_str(), name.size() + 1);
                ImGui::Text("%s  %s", assetIcon(type), path.filename().string().c_str());
                ImGui::EndDragDropSource();
            }
            if (ImGui::BeginPopupContextItem("context")) {
                selectedAsset_ = name;
                if (type == AssetType::Prefab && ImGui::MenuItem("Edit prefab")) guarded([this, name = path.lexically_relative(project_.root).generic_string()] { openScene(name); });
                if (ImGui::MenuItem(folder ? "Open" : (type == AssetType::Prefab || type == AssetType::Model || type == AssetType::Shape || type == AssetType::Blend ? "Add to scene" : "Open"))) openAsset(path);
                if (type == AssetType::Blend && ImGui::MenuItem("Edit in Blender")) openBlender(name);
                if (ImGui::MenuItem("Rename")) {
                    dialog_ = Dialog::Rename;
                    dialogOpening_ = true;
                    dialogText_ = path.filename().string();
                    dialogMessage_.clear();
                }
                if (ImGui::MenuItem("Copy path")) ImGui::SetClipboardText(name.c_str());
                if (ImGui::MenuItem("Move to trash")) {
                    dialog_ = Dialog::Trash;
                    dialogOpening_ = true;
                }
                ImGui::EndPopup();
            }
            if (ImGui::IsRectVisible(p, ImVec2(p.x + size.x, p.y + size.y))) {
                const ImVec2 c(p.x + size.x * 0.5f, p.y + assetSize_ * 0.5f + 2);
                bool drawn = false;
                if (type == AssetType::Texture) {
                    if (const std::uint64_t texture = app_.assetTexture(world_.assets.thumbnail(name)); texture != 0) {
                        const float h = assetSize_ * 0.42f;
                        list->AddImageRounded(ImTextureRef(static_cast<ImTextureID>(texture)), ImVec2(c.x - h, c.y - h), ImVec2(c.x + h, c.y + h), ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 5);
                        drawn = true;
                    }
                } else if (type == AssetType::Material) {
                    // A small lit ball in the material's color.
                    const MaterialAsset& m = world_.assets.materials()[static_cast<std::size_t>(world_.assets.material(name))];
                    const float r = assetSize_ * 0.36f;
                    bool glows = m.emissiveStrength > 0;
                    Vec3 base = glows ? m.emissive : Vec3{m.baseColor.x, m.baseColor.y, m.baseColor.z};
                    if (m.program != nullptr && m.program->trouble.empty()) {
                        auto& [program, average] = nodeAverages_[name];
                        if (program != m.program) average = (program = m.program)->average();
                        const auto screen = [](float f) { return std::pow(std::clamp(f, 0.0f, 1.0f), 1 / 2.2f); };
                        glows = std::max({average.glow.x, average.glow.y, average.glow.z}) > 0.5f;
                        const Vec3& mean = glows ? average.glow : average.color;
                        base = {screen(mean.x), screen(mean.y), screen(mean.z)};
                    }
                    for (int k = 0; k < 14; ++k) {
                        const float t = static_cast<float>(k) / 13;
                        const float light = glows ? 0.75f + 0.5f * t : 0.28f + 0.85f * t;
                        const Vec3 q = base * light + Vec3{1, 1, 1} * (std::pow(t, 6.0f) * (1 - m.roughness) * 0.8f);
                        list->AddCircleFilled(ImVec2(c.x - r * 0.32f * t, c.y - r * 0.36f * t), r * (1 - 0.92f * t), packColor(Vec4{q.x, q.y, q.z, 1}), 36);
                    }
                    drawn = true;
                }
                if (!drawn) {
                    const float fs = assetSize_ * 0.52f;
                    const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, assetIcon(type));
                    list->AddText(nullptr, fs, ImVec2(c.x - ts.x * 0.5f, c.y - ts.y * 0.5f), assetColor(type), assetIcon(type));
                }
                std::string label = folder ? path.filename().string() : path.stem().string();
                ImGui::PushFont(nullptr, 13);
                while (label.size() > 3 && ImGui::CalcTextSize(label.c_str()).x > size.x - 6) label = label.substr(0, label.size() - (label.ends_with("..") ? 3 : 1)) + "..";
                const ImVec2 ts = ImGui::CalcTextSize(label.c_str());
                list->AddText(ImVec2(c.x - ts.x * 0.5f, p.y + assetSize_ + 4), ImGui::GetColorU32(chosen ? ImGuiCol_Text : ImGuiCol_TextDisabled), label.c_str());
                ImGui::PopFont();
            }
            ImGui::PopID();
        }
        if (entries.empty()) ImGui::TextDisabled("Empty. Drop files on the window to import them here.");
        if (ImGui::BeginPopupContextWindow("empty", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
            newMenu();
            ImGui::EndPopup();
        }
    }
    ImGui::EndChild();
    ImGui::EndGroup();
    ImGui::End();
}

// ---- Script editor ------------------------------------------------------------------------------------

void Editor::openScript(const std::string& path) {
    if (fs::path(path).extension() == ".flow") return openFlow(path);
    if (path != scriptPath_) {
        if (scriptText_ != scriptSaved_) {
            ORANGE_WARN("Save or revert %s before opening another script", scriptPath_.c_str());
            showPanel("Script");
            return;
        }
        std::ifstream in(world_.assets.resolve(path), std::ios::binary);
        if (!in) {
            ORANGE_ERROR("Cannot open %s", path.c_str());
            return;
        }
        std::stringstream text;
        text << in.rdbuf();
        scriptPath_ = path;
        scriptText_ = scriptSaved_ = text.str();
    }
    showPanel("Script");
}

namespace {

// Colors one line of Lua. The text itself is drawn by the input widget as invisible glyphs underneath.
void drawLuaLine(ImDrawList* list, ImVec2 at, const char* begin, const char* end) {
    static const std::unordered_set<std::string> keywords{"and", "break", "do", "else", "elseif", "end", "false", "for", "function", "goto", "if", "in", "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while"};
    static const std::unordered_set<std::string> library{"self", "vec3", "Scene", "Input", "Physics", "Audio", "UI", "Debug", "Time", "Game", "math", "string", "table", "print", "ipairs", "pairs", "require"};
    const char* p = begin;
    const auto emit = [&](const char* to, ImU32 color) {
        list->AddText(at, color, p, to);
        at.x += ImGui::CalcTextSize(p, to).x;
        p = to;
    };
    while (p < end) {
        const unsigned char c = static_cast<unsigned char>(*p);
        const char* q = p + 1;
        if (c == '-' && q < end && *q == '-') {
            emit(end, IM_COL32(112, 124, 138, 255));
        } else if (c == '"' || c == '\'') {
            while (q < end && *q != *p) q += *q == '\\' && q + 1 < end ? 2 : 1;
            emit(std::min(q + 1, end), IM_COL32(158, 206, 120, 255));
        } else if (std::isdigit(c) != 0) {
            while (q < end && (std::isalnum(static_cast<unsigned char>(*q)) != 0 || *q == '.')) ++q;
            emit(q, IM_COL32(214, 156, 255, 255));
        } else if (std::isalpha(c) != 0 || c == '_') {
            while (q < end && (std::isalnum(static_cast<unsigned char>(*q)) != 0 || *q == '_')) ++q;
            const std::string word(p, q);
            const bool call = q < end && *q == '(';
            emit(q, keywords.count(word) != 0 ? IM_COL32(255, 150, 60, 255) : (library.count(word) != 0 ? IM_COL32(110, 200, 220, 255) : (call ? IM_COL32(240, 216, 140, 255) : IM_COL32(220, 222, 228, 255))));
        } else {
            while (q < end && std::isalnum(static_cast<unsigned char>(*q)) == 0 && *q != '_' && *q != '"' && *q != '\'' && *q != '-') ++q;
            emit(q, IM_COL32(170, 176, 188, 255));
        }
    }
}

}  // namespace

void Editor::drawScriptEditor() {
    const bool dirty = scriptText_ != scriptSaved_;
    if (!beginPanel("Script", dirty ? ImGuiWindowFlags_UnsavedDocument : 0)) return;
    if (scriptPath_.empty()) {
        ImGui::TextDisabled("Double click a script in Assets to edit it.");
        ImGui::End();
        return;
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ImColor(kAccent), ICON_FA_FILE_CODE "  %s%s", scriptPath_.c_str(), dirty ? " *" : "");
    ImGui::SameLine();
    ImGui::BeginDisabled(!dirty);
    if (ImGui::Button(ICON_FA_FLOPPY_DISK "  Save")) runAction("Save script");
    ImGui::SameLine();
    if (ImGui::Button("Revert")) scriptText_ = scriptSaved_;
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("Saving reloads it into a running game.");

    ImGui::PushFont(app_.monoFont, 15);
    const float gutter = ImGui::CalcTextSize("00000").x;
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const ImVec2 size = ImGui::GetContentRegionAvail();
    ImGui::SetCursorScreenPos(ImVec2(start.x + gutter, start.y));
    ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_InputTextCursor, kAccent);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(20, 21, 24, 255));
    const std::size_t windows = ImGui::GetCurrentWindow()->DC.ChildWindows.size();
    ImGui::InputTextMultiline("##code", &scriptText_, ImVec2(size.x - gutter, size.y), ImGuiInputTextFlags_AllowTabInput);
    ImGui::PopStyleColor(3);
    // Draw colored text over the widget, following its scroll position.
    const ImVector<ImGuiWindow*>& children = ImGui::GetCurrentWindow()->DC.ChildWindows;
    if (children.Size > static_cast<int>(windows)) {
        ImGuiWindow* child = children[children.Size - 1];
        const ImVec2 padding = ImGui::GetStyle().FramePadding;
        const float line = ImGui::GetFontSize();
        float x = child->Pos.x + padding.x - child->Scroll.x;
        if (const ImGuiInputTextState* state = ImGui::GetInputTextState(ImGui::GetItemID()); state != nullptr) x -= state->Scroll.x;
        float y = child->Pos.y + padding.y - child->Scroll.y;
        ImDrawList* list = child->DrawList;
        ImDrawList* outer = ImGui::GetWindowDrawList();
        list->PushClipRect(child->InnerRect.Min, child->InnerRect.Max);
        outer->PushClipRect(start, ImVec2(start.x + gutter, start.y + size.y));
        const char* p = scriptText_.data();
        const char* end = p + scriptText_.size();
        for (int number = 1; p <= end; ++number, y += line) {
            const char* stop = std::find(p, end, '\n');
            if (y > child->Pos.y - line && y < child->Pos.y + child->Size.y) {
                drawLuaLine(list, ImVec2(x, y), p, stop);
                char text[16];
                std::snprintf(text, sizeof(text), "%4d", number);
                outer->AddText(ImVec2(start.x, y), IM_COL32(90, 94, 104, 255), text);
            }
            p = stop + 1;
        }
        outer->PopClipRect();
        list->PopClipRect();
    }
    ImGui::PopFont();
    ImGui::End();
}

}  // namespace orange
