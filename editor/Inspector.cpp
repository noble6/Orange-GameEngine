#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <unordered_set>

#include "editor/Editor.h"
#include "engine/core/Log.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace fs = std::filesystem;

namespace orange {
namespace {

std::string pretty(const char* name) {
    std::string out;
    for (const char* c = name; *c != '\0'; ++c) {
        if (c == name) out += static_cast<char>(std::toupper(*c));
        else if (std::isupper(static_cast<unsigned char>(*c)) != 0) {
            out += ' ';
            out += static_cast<char>(std::tolower(*c));
        } else out += *c == '_' ? ' ' : *c;
    }
    return out;
}

// Label on the left, widget filling the rest of the row.
void row(const char* label, const char* tip) {
    const float width = ImGui::GetContentRegionAvail().x;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    if (tip != nullptr) ImGui::SetItemTooltip("%s", tip);
    ImGui::SameLine(std::max(width * 0.37f, 96.0f));
    ImGui::SetNextItemWidth(-1);
}

bool vector3(const char* id, Vec3& v, float speed, float lo = 0, float hi = 0) {
    static const ImU32 colors[] = {IM_COL32(226, 80, 74, 255), IM_COL32(112, 190, 74, 255), IM_COL32(74, 138, 230, 255)};
    bool changed = false;
    ImGui::PushID(id);
    const float width = (ImGui::GetContentRegionAvail().x - 8) / 3;
    float* f[] = {&v.x, &v.y, &v.z};
    for (int i = 0; i < 3; ++i) {
        ImGui::PushID(i);
        if (i > 0) ImGui::SameLine(0, 4);
        ImGui::SetNextItemWidth(width);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        changed |= ImGui::DragFloat("##v", f[i], speed, lo, hi, "%.3g");
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, p.y + 2), ImVec2(p.x + 3, p.y + ImGui::GetFrameHeight() - 2), colors[i], 2);
        ImGui::PopID();
    }
    ImGui::PopID();
    return changed;
}

struct AssetChoice {
    FieldKind kind;
    AssetLibrary& assets;
};

// Whether a file can go into a field.
bool fits(FieldKind kind, AssetType t) {
    switch (kind) {
        case FieldKind::Mesh: return t == AssetType::Model || t == AssetType::Shape;
        case FieldKind::Rig: return t == AssetType::Model || t == AssetType::Shape;
        case FieldKind::Thing: return t == AssetType::Model || t == AssetType::Prefab;
        case FieldKind::Material: return t == AssetType::Material;
        case FieldKind::Texture: return t == AssetType::Texture;
        case FieldKind::ScriptFile: return t == AssetType::Script;
        case FieldKind::Sound: return t == AssetType::Sound;
        case FieldKind::AnimationGraph: return t == AssetType::Animation;
        case FieldKind::TerrainFile: return t == AssetType::Terrain;
        default: return false;
    }
}

std::vector<std::string> listAssets(const fs::path& root, FieldKind kind) {
    std::vector<std::string> out;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; it != end && !ec; it.increment(ec)) {
        const std::string file = it->path().filename().string();
        if (it->is_directory(ec)) {
            if (file == "build" || file[0] == '.') it.disable_recursion_pending();
            continue;
        }
        const AssetType t = assetType(it->path());
        const bool match = fits(kind, t);
        if (match) out.push_back(it->path().lexically_relative(root).generic_string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool assetField(const char* id, std::string& value, FieldKind kind, AssetLibrary& assets) {
    bool changed = false;
    const std::string shown = value.empty() ? "None" : value;
    if (ImGui::BeginCombo(id, shown.c_str(), ImGuiComboFlags_HeightLarge)) {
        static std::string filter;
        static std::vector<std::string> files;
        if (ImGui::IsWindowAppearing()) {
            filter.clear();
            files = listAssets(assets.root(), kind);
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(-1);
        ImGui::InputTextWithHint("##filter", "Search", &filter);
        const auto option = [&](const std::string& name) {
            if (!filter.empty() && name.find(filter) == std::string::npos) return;
            if (ImGui::Selectable(name.empty() ? "None" : name.c_str(), name == value)) {
                value = name;
                changed = true;
            }
        };
        if (kind != FieldKind::Mesh && kind != FieldKind::Material) option("");
        if (kind == FieldKind::Mesh || kind == FieldKind::Thing) for (const char* n : AssetLibrary::builtinMeshes()) option(n);
        if (kind == FieldKind::Texture) for (const char* n : AssetLibrary::builtinTextures()) option(n);
        if (kind == FieldKind::Material) {
            option("builtin:default");
            option("builtin:grid");
        }
        for (const std::string& f : files) option(f);
        ImGui::EndCombo();
    }
    if (ImGui::BeginDragDropTarget()) {
        const ImGuiPayload* p = ImGui::AcceptDragDropPayload(kAssetPayload, ImGuiDragDropFlags_AcceptPeekOnly);
        if (p != nullptr) {
            const std::string path(static_cast<const char*>(p->Data));
            const AssetType t = assetType(path);
            const bool match = fits(kind, t);
            if (match && p->IsDelivery()) {
                value = path;
                changed = true;
            }
        }
        ImGui::EndDragDropTarget();
    }
    return changed;
}

// Draws an editor for every reflected field.
struct FieldEditor {
    AssetLibrary& assets;
    std::string rig;  // Whose clips or bones to offer.
    bool changed = false;
    const Json* overridden = nullptr;  // Fields that differ from the prefab.
    std::string revert;                // Picked from the menu of such a field.
    static bool nameField(const char* id, std::string& value, const std::vector<std::string>& names) {
        bool picked = false;
        if (ImGui::BeginCombo(id, value.empty() ? "None" : value.c_str(), ImGuiComboFlags_HeightLarge)) {
            for (const std::string& name : names) {
                if (ImGui::Selectable(name.c_str(), name == value)) {
                    value = name;
                    picked = true;
                }
            }
            ImGui::EndCombo();
        }
        return picked;
    }
    void begin(const char* n, const FieldInfo& f) {
        const bool own = overridden != nullptr && overridden->is_object() && overridden->contains(n);
        if (!own) {
            row(pretty(n).c_str(), f.tip);
            return;
        }
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(at.x - 6, at.y + 2), ImVec2(at.x - 3, at.y + ImGui::GetFrameHeight() - 2), kAccent);
        const float width = ImGui::GetContentRegionAvail().x;
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(pretty(n).c_str());
        ImGui::SetItemTooltip("%s%sDiffers from the prefab. Right click to revert.", f.tip != nullptr ? f.tip : "", f.tip != nullptr ? "\n" : "");
        if (ImGui::BeginPopupContextItem(n)) {
            if (ImGui::MenuItem("Revert to prefab")) revert = n;
            ImGui::EndPopup();
        }
        ImGui::SameLine(std::max(width * 0.37f, 96.0f));
        ImGui::SetNextItemWidth(-1);
    }
    static std::string id(const char* n) { return std::string("##") + n; }

    void field(const char* n, bool& v, const FieldInfo& f = {}) {
        begin(n, f);
        changed |= ImGui::Checkbox(id(n).c_str(), &v);
    }
    void field(const char* n, float& v, const FieldInfo& f = {}) {
        begin(n, f);
        const bool ranged = f.max > f.min;
        if (ranged && f.max - f.min <= 1.001f) changed |= ImGui::SliderFloat(id(n).c_str(), &v, f.min, f.max, "%.3g", ImGuiSliderFlags_AlwaysClamp);
        else changed |= ImGui::DragFloat(id(n).c_str(), &v, f.speed, ranged ? f.min : 0, ranged ? f.max : 0, "%.4g", ranged ? ImGuiSliderFlags_AlwaysClamp : 0);
    }
    void field(const char* n, int& v, const FieldInfo& f = {}) {
        begin(n, f);
        if (f.enumNames != nullptr) changed |= ImGui::Combo(id(n).c_str(), &v, f.enumNames, f.enumCount);
        else changed |= ImGui::DragInt(id(n).c_str(), &v);
    }
    void field(const char* n, std::string& v, const FieldInfo& f = {}) {
        begin(n, f);
        if (f.kind == FieldKind::Default) changed |= ImGui::InputText(id(n).c_str(), &v);
        else if (f.kind == FieldKind::Clip || f.kind == FieldKind::Bone) {
            std::vector<std::string> names;
            if (const Rig* r = assets.rig(rig); r != nullptr && f.kind == FieldKind::Clip) {
                for (const AnimationClip& c : r->clips) names.push_back(c.name);
            } else if (r != nullptr) {
                for (const Rig::Node& node : r->nodes) {
                    if (!node.shape) names.push_back(node.name);
                }
            }
            changed |= nameField(id(n).c_str(), v, names);
        }
        else changed |= assetField(id(n).c_str(), v, f.kind, assets);
        if (f.kind == FieldKind::Rig) rig = v;
    }
    void field(const char* n, Vec3& v, const FieldInfo& f = {}) {
        begin(n, f);
        if (f.kind == FieldKind::Color) changed |= ImGui::ColorEdit3(id(n).c_str(), &v.x, ImGuiColorEditFlags_Float);
        else changed |= vector3(id(n).c_str(), v, f.speed, f.max > f.min ? f.min : 0, f.max > f.min ? f.max : 0);
    }
    void field(const char* n, Vec4& v, const FieldInfo& f = {}) {
        begin(n, f);
        changed |= ImGui::ColorEdit4(id(n).c_str(), &v.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_AlphaPreviewHalf);
    }
    void field(const char* n, Quat& v, const FieldInfo& f = {}) {
        begin(n, f);
        // Edit in degrees, but keep the typed numbers while dragging: converting back and forth flips angles.
        ImGuiStorage* storage = ImGui::GetStateStorage();
        const ImGuiID key = ImGui::GetID("euler");
        Vec3 euler{storage->GetFloat(key), storage->GetFloat(key + 1), storage->GetFloat(key + 2)};
        const Quat from = fromEuler(euler);
        if (std::fabs(from.x * v.x + from.y * v.y + from.z * v.z + from.w * v.w) < 0.99999f) euler = toEuler(v);
        if (vector3(id(n).c_str(), euler, 0.5f)) {
            v = fromEuler(euler);
            changed = true;
        }
        storage->SetFloat(key, euler.x);
        storage->SetFloat(key + 1, euler.y);
        storage->SetFloat(key + 2, euler.z);
    }
};

const char* componentIcon(const char* name) {
    const std::pair<const char*, const char*> icons[] = {{"MeshRenderer", ICON_FA_CUBE}, {"Light", ICON_FA_LIGHTBULB}, {"Camera", ICON_FA_VIDEO}, {"RigidBody", ICON_FA_WEIGHT_HANGING}, {"Collider", ICON_FA_VECTOR_SQUARE},
                                                         {"CharacterController", ICON_FA_PERSON_RUNNING}, {"Script", ICON_FA_CODE}, {"AudioSource", ICON_FA_VOLUME_HIGH}, {"ParticleEmitter", ICON_FA_FIRE}, {"Animator", ICON_FA_PERSON_WALKING}, {"Player", ICON_FA_GAMEPAD}, {"Zone", ICON_FA_LAYER_GROUP}, {"ShapeKeys", ICON_FA_FACE_SMILE}, {"Limbs", ICON_FA_SHOE_PRINTS}, {"BoneAttachment", ICON_FA_BONE}, {"Joint", ICON_FA_LINK}, {"Terrain", ICON_FA_MOUNTAIN}, {"Scatter", ICON_FA_TREE}, {"Path", ICON_FA_ROUTE}, {"Sequence", ICON_FA_FILM}, {"Water", ICON_FA_WATER}, {"Decal", ICON_FA_STAMP}, {"NavArea", ICON_FA_ROUTE}, {"NavAgent", ICON_FA_PERSON_WALKING_ARROW_RIGHT}};
    for (const auto& [n, icon] : icons) {
        if (std::strcmp(n, name) == 0) return icon;
    }
    return ICON_FA_PUZZLE_PIECE;
}

}  // namespace

// ---- Hierarchy ----------------------------------------------------------------------------------------

void Editor::drawHierarchyNode(Entity e) {
    Scene& s = world_.scene;
    const Info& info = s.info(e);
    std::vector<Entity> children = s.transform(e).children;
    std::erase_if(children, [&](Entity c) { return s.info(c).transient; });
    visibleRows_.push_back(e);
    ImGui::PushID(static_cast<int>(e));
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick | ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_FramePadding | ImGuiTreeNodeFlags_DrawLinesToNodes;
    if (children.empty()) flags |= ImGuiTreeNodeFlags_Leaf;
    if (selected(e)) flags |= ImGuiTreeNodeFlags_Selected;
    if (scrollTo_ != kNoEntity && scrollTo_ != e && s.valid(scrollTo_) && s.isAncestor(e, scrollTo_)) ImGui::SetNextItemOpen(true);
    const bool active = s.activeInHierarchy(e);
    const bool top = !info.prefab.empty() && info.source == 0;
    const bool colored = !active || top || info.source != 0;
    if (colored) ImGui::PushStyleColor(ImGuiCol_Text, !active ? ImGui::GetColorU32(ImGuiCol_TextDisabled) : (info.packed ? IM_COL32(255, 104, 88, 255) : IM_COL32(130, 190, 255, 255)));
    const char* icon = ICON_FA_CIRCLE_DOT;
    int kinds = 0;
    forEachType(OptionalComponents{}, [&]<class T>() {
        if (s.get<T>(e) != nullptr && (kinds++ == 0 || std::is_same_v<T, Camera> || std::is_same_v<T, CharacterController>)) icon = componentIcon(T::kName);
    });
    if (kinds == 0 && !children.empty()) icon = ICON_FA_FOLDER;
    if (top) icon = ICON_FA_CUBES;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4, 2));
    const bool rename = renaming_ == e;
    const bool open = ImGui::TreeNodeEx("##node", flags, "%s  %s", icon, rename ? "" : info.name.c_str());
    ImGui::PopStyleVar();
    if (colored) ImGui::PopStyleColor();
    const ImVec2 rowMin = ImGui::GetItemRectMin();
    const ImVec2 rowMax = ImGui::GetItemRectMax();
    if (scrollTo_ == e) {
        if (!ImGui::IsItemVisible()) ImGui::SetScrollHereY();
        scrollTo_ = kNoEntity;
    }
    // Select on release, so starting a drag does not drop a multi selection.
    if (ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen() && ImGui::GetDragDropPayload() == nullptr) {
        const ImGuiIO& io = ImGui::GetIO();
        if (io.KeyShift && s.valid(rangeAnchor_)) {
            deferred_.push_back([this, e] {
                auto a = std::find(visibleRows_.begin(), visibleRows_.end(), rangeAnchor_);
                auto b = std::find(visibleRows_.begin(), visibleRows_.end(), e);
                if (a == visibleRows_.end() || b == visibleRows_.end()) return;
                if (b < a) std::swap(a, b);
                selection_.assign(a, b + 1);
            });
        } else {
            select(e, io.KeyCtrl);
            scrollTo_ = kNoEntity;
            rangeAnchor_ = e;
        }
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && children.empty()) frameSelection();
    if (ImGui::BeginPopupContextItem()) {
        if (!selected(e)) select(e);
        for (const char* name : {"Rename", "Duplicate", "Copy", "Delete", "Group", "Empty child", "Frame selection", "Save selection as prefab"}) {
            if (ImGui::MenuItem(name)) deferred_.push_back([this, name] { runAction(name); });
        }
        if (s.instanceOf(e) != kNoEntity) {
            ImGui::Separator();
            const bool model = AssetLibrary::isModel(s.info(s.instanceOf(e)).prefab);
            for (const char* name : {"Open prefab", "Apply to prefab", "Revert to prefab", "Unlink from prefab"}) {
                if (model && (name[0] == 'O' || name[0] == 'A')) continue;  // Its file is made elsewhere.
                if (ImGui::MenuItem(name)) deferred_.push_back([this, name] { runAction(name); });
            }
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginDragDropSource()) {
        ImGui::SetDragDropPayload(kEntityPayload, &e, sizeof(e));
        ImGui::Text("%s%s", info.name.c_str(), selected(e) && selection_.size() > 1 ? " and others" : "");
        ImGui::EndDragDropSource();
    }
    if (ImGui::BeginDragDropTarget()) {
        // Top and bottom quarter insert beside the row, the middle makes a child.
        const float y = (ImGui::GetMousePos().y - rowMin.y) / (rowMax.y - rowMin.y);
        const ImGuiPayload* p = ImGui::AcceptDragDropPayload(kEntityPayload, ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
        if (p != nullptr) {
            const bool between = y < 0.28f || y > 0.72f;
            const float at = y < 0.28f ? rowMin.y : rowMax.y;
            if (between) ImGui::GetWindowDrawList()->AddLine(ImVec2(rowMin.x, at), ImVec2(rowMax.x, at), kAccent, 2);
            else ImGui::GetWindowDrawList()->AddRect(rowMin, rowMax, kAccent, 3, 1.5f);
            if (p->IsDelivery()) {
                const Entity moving = *static_cast<const Entity*>(p->Data);
                deferred_.push_back([this, moving, e, between, y] {
                    if (!world_.scene.valid(e)) return;
                    if (between) reparent(moving, world_.scene.transform(e).parent, siblingIndex(e) + (y > 0.5f ? 1 : 0));
                    else reparent(moving, e, -1);
                });
            }
        }
        if (const ImGuiPayload* a = ImGui::AcceptDragDropPayload(kAssetPayload)) {
            const std::string path(static_cast<const char*>(a->Data));
            deferred_.push_back([this, path, e] {
                const Vec3 zero{};
                instantiateAsset(path, &zero, e);
            });
        }
        ImGui::EndDragDropTarget();
    }
    if (rename) {
        ImGui::SameLine(0, 0);
        ImGui::SetCursorScreenPos(ImVec2(std::max(ImGui::GetCursorScreenPos().x, rowMin.x + 46), rowMin.y));
        ImGui::SetNextItemWidth(-1);
        if (renameFocus_) ImGui::SetKeyboardFocusHere();
        const bool done = ImGui::InputText("##rename", &renameText_, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        if (done || (!renameFocus_ && ImGui::IsItemDeactivated())) {
            if (!ImGui::IsKeyPressed(ImGuiKey_Escape) && !renameText_.empty()) {
                deferred_.push_back([this, e, name = renameText_] {
                    const Snapshot before = capture({e});
                    world_.scene.info(e).name = name;
                    record("Rename", before, {});
                });
            }
            renaming_ = kNoEntity;
        }
        renameFocus_ = false;
    } else {
        // Eye toggle on the right edge.
        const float x = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x - 20;
        const ImVec2 mouse = ImGui::GetMousePos();
        const bool over = ImGui::IsWindowHovered() && mouse.x > x && mouse.y >= rowMin.y && mouse.y < rowMax.y;
        if (!info.active || over) {
            ImGui::GetWindowDrawList()->AddText(nullptr, 12, ImVec2(x + 2, rowMin.y + 4), ImGui::GetColorU32(ImGuiCol_TextDisabled), info.active ? ICON_FA_EYE : ICON_FA_EYE_SLASH);
        }
        if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            deferred_.push_back([this, e] {
                const Snapshot before = capture({e});
                world_.scene.setActive(e, !world_.scene.info(e).active);
                record("Toggle active", before, {});
            });
        }
    }
    if (open) {
        // Large groups would cost milliseconds of UI, so only build the rows on screen.
        if (children.size() > 200) {
            ImGuiListClipper clip;
            clip.Begin(static_cast<int>(children.size()));
            while (clip.Step()) {
                for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) drawHierarchyNode(children[static_cast<std::size_t>(i)]);
            }
        } else {
            for (const Entity c : children) drawHierarchyNode(c);
        }
        ImGui::TreePop();
    }
    ImGui::PopID();
}

void Editor::drawHierarchy() {
    if (!beginPanel("Hierarchy")) return;
    if (ImGui::Button(ICON_FA_PLUS)) ImGui::OpenPopup("create");
    ImGui::SetItemTooltip("Create");
    if (ImGui::BeginPopup("create")) {
        for (const Action& a : std::vector<Action>(actions_)) {
            if (a.menu != "Create") continue;
            if (a.separator) ImGui::Separator();
            if (ImGui::MenuItemEx(a.name.c_str(), a.icon, nullptr, false, !a.enabled || a.enabled())) deferred_.push_back(a.run);
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##filter", ICON_FA_MAGNIFYING_GLASS "  Search", &hierarchyFilter_);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4, 1));
    if (ImGui::BeginChild("tree")) {
        visibleRows_.clear();
        if (!hierarchyFilter_.empty()) {
            std::string needle = hierarchyFilter_;
            std::transform(needle.begin(), needle.end(), needle.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            Pool<Info>& pool = world_.scene.pool<Info>();
            int shown = 0;
            for (std::size_t i = 0; i < pool.size() && shown < 500; ++i) {
                std::string name = pool.data()[i].name;
                std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (name.find(needle) == std::string::npos) continue;
                ++shown;
                const Entity e = pool.entities()[i];
                ImGui::PushID(static_cast<int>(e));
                if (ImGui::Selectable(pool.data()[i].name.c_str(), selected(e))) {
                    select(e, ImGui::GetIO().KeyCtrl);
                    scrollTo_ = kNoEntity;
                }
                ImGui::PopID();
            }
        } else {
            const std::vector<Entity> roots = world_.scene.roots();
            for (const Entity e : roots) drawHierarchyNode(e);
        }
        // Empty space: deselect, or drop to the top level.
        const ImVec2 rest(ImGui::GetContentRegionAvail().x, std::max(ImGui::GetContentRegionAvail().y, 40.0f));
        if (ImGui::InvisibleButton("rest", rest)) selection_.clear();
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(kEntityPayload)) {
                const Entity moving = *static_cast<const Entity*>(p->Data);
                deferred_.push_back([this, moving] { reparent(moving, kNoEntity, -1); });
            }
            if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(kAssetPayload)) {
                const std::string path(static_cast<const char*>(p->Data));
                deferred_.push_back([this, path] {
                    const Vec3 zero{};
                    instantiateAsset(path, &zero);
                });
            }
            ImGui::EndDragDropTarget();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::End();
}

// ---- Inspector ----------------------------------------------------------------------------------------

bool Editor::scriptProperties(Script& script) {
    if (script.file.empty()) return false;
    std::error_code ec;
    const fs::path path = world_.assets.resolve(script.file);
    const auto modified = fs::last_write_time(path, ec);
    if (ec) {
        ImGui::TextColored(ImVec4(1, 0.45f, 0.38f, 1), "File not found");
        return false;
    }
    auto& cached = scriptDefaults_[script.file];
    if (cached.first != modified) cached = {modified, ScriptEngine::readProperties(path)};
    bool changed = false;
    if (!cached.second.empty()) ImGui::SeparatorText("Properties");
    for (const auto& [name, fallback] : cached.second.items()) {
        const auto own = script.properties.find(name);
        const bool overridden = own != script.properties.end() && own->type() == fallback.type();
        const bool numeric = own != script.properties.end() && own->is_number() && fallback.is_number();
        Json value = overridden || numeric ? *own : fallback;
        ImGui::PushID(name.c_str());
        if (overridden || numeric) ImGui::PushStyleColor(ImGuiCol_Text, kAccent);
        row(pretty(name.c_str()).c_str(), overridden || numeric ? "Changed from the script's default. Right click to reset" : nullptr);
        if (overridden || numeric) ImGui::PopStyleColor();
        bool edited = false;
        if (value.is_boolean()) {
            bool b = value;
            if ((edited = ImGui::Checkbox("##v", &b))) value = b;
        } else if (value.is_number()) {
            float f = value;
            if ((edited = ImGui::DragFloat("##v", &f, std::max(0.01f, std::fabs(f) * 0.01f), 0, 0, "%.4g"))) value = f;
        } else if (value.is_string()) {
            std::string t = value;
            if ((edited = ImGui::InputText("##v", &t))) value = t;
        } else if (value.is_array() && value.size() == 3) {
            Vec3 v{value[0], value[1], value[2]};
            if ((edited = vector3("##v", v, 0.05f))) value = {v.x, v.y, v.z};
        }
        if (edited) {
            script.properties[name] = value;
            changed = true;
        }
        if (ImGui::BeginPopupContextItem("reset")) {
            if (ImGui::MenuItem("Reset to default")) {
                script.properties.erase(name);
                changed = true;
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    return changed;
}

void Editor::drawInspector() {
    if (!beginPanel("Inspector")) return;
    Scene& s = world_.scene;
    const Entity e = primary();
    if (!s.valid(e)) {
        ImGui::TextDisabled("Nothing selected");
        ImGui::End();
        return;
    }
    ImGui::PushID(static_cast<int>(e));
    bool active = s.info(e).active;
    if (ImGui::Checkbox("##active", &active)) {
        beginEdit("Toggle active");
        s.setActive(e, active);
    }
    ImGui::SetItemTooltip("Active");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputText("##name", &s.info(e).name)) beginEdit("Rename");
    // Everything below knows what the prefab says, to mark what this instance changed.
    const Entity instance = s.instanceOf(e);
    const Json* original = prefabVersion(e);
    const Json changes = original != nullptr ? entityChanges(s.saveEntity(e), *original, e == instance) : Json::object();
    const auto changesOf = [&](const char* component) -> const Json* {
        const auto parts = changes.find("components");
        if (parts == changes.end()) return nullptr;
        const auto it = parts->find(component);
        return it != parts->end() ? &*it : nullptr;
    };
    const auto revertField = [&](const char* component, const std::string& field) {
        if (field.empty() || original == nullptr) return;
        const Json& parts = (*original)["components"];
        const Json value = parts.contains(component) && parts[component].contains(field) ? parts[component][field] : Json();
        if (value.is_null()) return;
        deferred_.push_back([this, e, name = std::string(component), field, value] {
            if (!world_.scene.valid(e)) return;
            updateEdit();
            const Snapshot before = capture({e});
            Json j = world_.scene.saveEntity(e);
            j["components"][name][field] = value;
            world_.scene.applyEntity(e, j);
            record("Revert field", before, {});
        });
    };
    if (instance != kNoEntity) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, IM_COL32(94, 170, 255, 26));
        if (ImGui::BeginChild("prefab", ImVec2(0, 0), ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding)) {
            ImGui::Text(ICON_FA_CUBES "  %s", s.info(instance).prefab.c_str());
            if (original == nullptr) ImGui::TextDisabled("%s", e == instance ? "The file is missing" : "Added to this instance");
            const bool model = AssetLibrary::isModel(s.info(instance).prefab);
            const int first = model ? 2 : 0;
            const float width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * static_cast<float>(3 - first)) / static_cast<float>(4 - first);
            const std::pair<const char*, const char*> buttons[] = {{"Open", "Open prefab"}, {"Apply", "Apply to prefab"}, {"Revert", "Revert to prefab"}, {"Unlink", "Unlink from prefab"}};
            const char* tips[] = {"Edit the prefab itself", "Write the changes of this instance to the prefab, all other instances follow", "Drop the changes of this instance", "Make these normal entities"};
            for (int i = first; i < 4; ++i) {
                if (i > first) ImGui::SameLine();
                if (ImGui::Button(buttons[i].first, ImVec2(width, 0))) deferred_.push_back([this, action = buttons[i].second] { runAction(action); });
                ImGui::SetItemTooltip("%s", tips[i]);
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }
    if (selection_.size() > 1) ImGui::TextDisabled("%zu selected, editing the last one", selection_.size());
    ImGui::Spacing();

    if (ImGui::CollapsingHeader(ICON_FA_UP_DOWN_LEFT_RIGHT "  Transform", ImGuiTreeNodeFlags_DefaultOpen)) {
        FieldEditor f{world_.assets};
        Json moved = changesOf("Transform") != nullptr ? *changesOf("Transform") : Json::object();
        if (e == instance) {
            moved.erase("position");  // Always its own.
            moved.erase("rotation");
        }
        f.overridden = &moved;
        s.transform(e).reflect(f);
        revertField("Transform", f.revert);
        if (f.changed) {
            beginEdit("Transform");
            s.markDirty(e);
            if (playing()) world_.physics.teleport(s, e);
        }
        ImGui::Spacing();
    }

    std::function<void()> later;
    forEachType(OptionalComponents{}, [&]<class T>() {
        T* c = s.get<T>(e);
        if (c == nullptr) return;
        ImGui::PushID(T::kName);
        bool keep = true;
        const bool open = ImGui::CollapsingHeader((std::string(componentIcon(T::kName)) + "  " + pretty(T::kName)).c_str(), &keep, ImGuiTreeNodeFlags_DefaultOpen);
        if (ImGui::BeginPopupContextItem("component")) {
            if (ImGui::MenuItem("Reset")) later = [this, e] {
                const Snapshot before = capture({e});
                T fresh{};
                if constexpr (std::is_same_v<T, Script>) fresh.file = world_.scene.get<T>(e)->file;
                if constexpr (std::is_same_v<T, ShapeKeys>) fresh = world_.assets.shapeKeys(world_.scene, e);
                *world_.scene.get<T>(e) = fresh;
                world_.scene.pool<T>().touch();
                record("Reset component", before, {});
            };
            if (ImGui::MenuItem("Copy")) {
                componentClipboardName_ = T::kName;
                componentClipboard_ = s.saveEntity(e)["components"][T::kName];
            }
            if (ImGui::MenuItem("Paste", nullptr, false, componentClipboardName_ == T::kName)) later = [this, e] {
                const Snapshot before = capture({e});
                Json j = world_.scene.saveEntity(e);
                j["components"][T::kName] = componentClipboard_;
                world_.scene.applyEntity(e, j);
                record("Paste component", before, {});
            };
            if (ImGui::MenuItem("Remove")) keep = false;
            ImGui::EndPopup();
        }
        if (!keep) later = [this, e] {
            const Snapshot before = capture({e});
            world_.scene.remove<T>(e);
            record("Remove component", before, {});
        };
        if (open) {
            FieldEditor f{world_.assets};
            if constexpr (std::is_same_v<T, BoneAttachment>) {
                const Entity parent = s.transform(e).parent;
                if (const Animator* a = s.valid(parent) ? s.get<Animator>(parent) : nullptr) f.rig = a->rig;
                else ImGui::TextColored(ImVec4(1, 0.77f, 0.3f, 1), "Needs a parent with an Animator");
            }
            f.overridden = changesOf(T::kName);
            c->reflect(f);
            revertField(T::kName, f.revert);
            if constexpr (std::is_same_v<T, Animator>) {
                const Rig* rig = world_.assets.rig(c->rig);
                if (rig != nullptr && c->current >= 0 && c->current < static_cast<int>(rig->clips.size())) {
                    const AnimationClip& clip = rig->clips[static_cast<std::size_t>(c->current)];
                    row("Preview", "Drag to scrub through the clip");
                    ImGui::SliderFloat("##time", &c->time, 0, clip.duration, "%.2f s", ImGuiSliderFlags_AlwaysClamp);
                    const auto shapes = std::count_if(rig->nodes.begin(), rig->nodes.end(), [](const Rig::Node& n) { return n.shape; });
                    ImGui::TextDisabled("%zu bones, %zu clips", rig->nodes.size() - static_cast<std::size_t>(shapes), rig->clips.size());
                }
            }
            if constexpr (std::is_same_v<T, ShapeKeys>) {
                if (c->values.empty()) ImGui::TextDisabled("This mesh has no shape keys. Models bring them along.");
            }
            if constexpr (std::is_same_v<T, Script>) {
                if (!c->file.empty()) {
                    if (ImGui::Button(ICON_FA_PEN_TO_SQUARE "  Edit script", ImVec2(-1, 0))) openScript(c->file);
                    if (c->failed) ImGui::TextColored(ImVec4(1, 0.45f, 0.38f, 1), "Stopped after an error, see Console");
                }
                f.changed |= scriptProperties(*c);
            }
            if constexpr (std::is_same_v<T, Sequence>) {
                if (ImGui::Button(ICON_FA_FILM "  Open in the Sequencer", ImVec2(-1, 0))) showPanel("Sequencer");
            }
            if constexpr (std::is_same_v<T, MeshRenderer>) {
                if (c->material.rfind("builtin:", 0) != 0) {
                    if (ImGui::Button(ICON_FA_CIRCLE_HALF_STROKE "  Edit material", ImVec2(-1, 0))) {
                        materialName_ = c->material;
                        showPanel("Material");
                    }
                }
                const MeshAsset& mesh = world_.assets.meshes()[static_cast<std::size_t>(world_.assets.mesh(c->mesh))];
                if (!mesh.lods.empty()) ImGui::TextDisabled("%u triangles, %zu detail levels", mesh.lods[0].indexCount / 3, mesh.lods.size());
            }
            if (f.changed) {
                beginEdit(std::string("Edit ") + T::kName);
                if constexpr (!std::is_same_v<T, Script>) s.pool<T>().touch(e);
            }
            ImGui::Spacing();
        }
        ImGui::PopID();
    });
    if (later) deferred_.push_back(later);

    ImGui::Spacing();
    if (ImGui::Button(ICON_FA_PLUS "  Add component", ImVec2(-1, 30))) {
        ImGui::OpenPopup("add");
        componentFilter_.clear();
    }
    if (ImGui::BeginPopup("add")) {
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(230);
        ImGui::InputTextWithHint("##find", "Search", &componentFilter_);
        forEachType(OptionalComponents{}, [&]<class T>() {
            const std::string name = pretty(T::kName);
            const auto same = [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); };
            if (std::search(name.begin(), name.end(), componentFilter_.begin(), componentFilter_.end(), same) == name.end()) return;
            if (ImGui::MenuItemEx(name.c_str(), componentIcon(T::kName), nullptr, false, s.get<T>(e) == nullptr)) {
                deferred_.push_back([this, e] {
                    const Snapshot before = capture({e});
                    T& fresh = world_.scene.add<T>(e);
                    if constexpr (std::is_same_v<T, ShapeKeys>) fresh = world_.assets.shapeKeys(world_.scene, e);
                    record(std::string("Add ") + T::kName, before, {});
                });
            }
        });
        ImGui::EndPopup();
    }
    // Dropping a script or sound anywhere on the inspector attaches it.
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(kAssetPayload)) {
            const std::string path(static_cast<const char*>(p->Data));
            deferred_.push_back([this, e, path] {
                const Snapshot before = capture({e});
                const AssetType t = assetType(path);
                if (t == AssetType::Script) {
                    world_.scene.add<Script>(e).file = path;
                } else if (t == AssetType::Sound) {
                    world_.scene.add<AudioSource>(e).clip = path;
                } else if (t == AssetType::Material && world_.scene.get<MeshRenderer>(e) != nullptr) {
                    world_.scene.get<MeshRenderer>(e)->material = path;
                    world_.scene.pool<MeshRenderer>().touch();
                }
                record("Attach asset", before, {});
            });
        }
        ImGui::EndDragDropTarget();
    }
    ImGui::PopID();
    ImGui::End();
}

void Editor::drawEnvironment() {
    if (!beginPanel("Environment")) return;
    FieldEditor f{world_.assets};
    world_.scene.environment.reflect(f);
    if (f.changed) beginEnvironmentEdit();
    ImGui::End();
}

bool Editor::assetPicker(const char* id, std::string& value, FieldKind kind) { return assetField(id, value, kind, world_.assets); }

void Editor::drawMaterialEditor() {
    materialFocused_ = false;
    if (!beginPanel("Material", materialDirty_ ? ImGuiWindowFlags_UnsavedDocument : 0)) return;
    materialFocused_ = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (materialName_.empty()) {
        if (const MeshRenderer* m = world_.scene.get<MeshRenderer>(primary()); m != nullptr) materialName_ = m->material;
    }
    std::string name = materialName_;
    row("Material", nullptr);
    if (assetField("##material", name, FieldKind::Material, world_.assets)) {
        materialName_ = name;
        materialDirty_ = false;
    }
    if (materialName_.empty()) {
        ImGui::TextDisabled("Pick a material, or select an object that has one.");
        ImGui::End();
        return;
    }
    watchMaterial();
    if (ImGui::GetActiveID() != materialEditing_) materialEditing_ = 0;
    const int id = world_.assets.material(materialName_);
    MaterialAsset& m = world_.assets.materials()[static_cast<std::size_t>(id)];
    const bool builtin = materialName_.rfind("builtin:", 0) == 0;
    if (ImGui::Button(m.graph.empty() ? ICON_FA_DIAGRAM_PROJECT "  Nodes" : ICON_FA_DIAGRAM_PROJECT "  Edit nodes", ImVec2(-1, 0))) showPanel("Nodes");
    if (!m.graph.empty()) ImGui::TextWrapped("Made of nodes. Of these settings, those about sides, holes and blending still count.");
    ImGui::Separator();
    ImGui::BeginDisabled(builtin);
    FieldEditor f{world_.assets};
    m.reflect(f);
    if (f.changed) {
        world_.assets.touchMaterials();
        materialEdited();
    }
    ImGui::Spacing();
    if (ImGui::Button(ICON_FA_FLOPPY_DISK "  Save material", ImVec2(-1, 0))) saveMaterial();
    ImGui::EndDisabled();
    if (builtin) ImGui::TextDisabled("Built in materials are read only. Create one in Assets.");
    else if (materialDirty_) ImGui::TextColored(ImColor(kAccent), "Unsaved");
    for (const std::string* map : {&m.albedoMap, &m.normalMap, &m.ormMap, &m.emissiveMap}) {
        if (map->empty()) continue;
        const std::uint64_t texture = app_.assetTexture(world_.assets.thumbnail(*map));
        if (texture == 0) continue;
        ImGui::Image(ImTextureRef(static_cast<ImTextureID>(texture)), ImVec2(72, 72));
        ImGui::SetItemTooltip("%s", map->c_str());
        ImGui::SameLine();
    }
    ImGui::End();
}

}  // namespace orange
