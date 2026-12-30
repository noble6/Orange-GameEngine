// Sculpting, painting and generating the ground.
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <fstream>

#include "editor/Editor.h"
#include "engine/core/Log.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace fs = std::filesystem;

namespace orange {

namespace {

const char* kModes[] = {"Raise", "Lower", "Smooth", "Flatten", "Noise", "Erode", "Paint"};
const char* kModeTips[] = {"Shift lowers, Ctrl smooths", "Shift raises, Ctrl smooths", "Takes the edges off", "Pulls everything to the height where the stroke begins", "Adds bumps the size of the brush and smaller", "Rain washes soil downhill", "Covers the ground with a layer"};

bool slider(const char* name, float* v, float lo, float hi, const char* format, const char* tip, ImGuiSliderFlags flags = 0) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(name);
    ImGui::SameLine(96);
    ImGui::SetNextItemWidth(-1);
    ImGui::PushID(name);
    const bool changed = ImGui::SliderFloat("##v", v, lo, hi, format, flags);
    if (tip != nullptr) ImGui::SetItemTooltip("%s", tip);
    ImGui::PopID();
    return changed;
}

}  // namespace

TerrainAsset* Editor::editedTerrain(Entity* entity) {
    Scene& s = world_.scene;
    Entity e = s.valid(primary()) && s.get<Terrain>(primary()) != nullptr ? primary() : kNoEntity;
    if (e == kNoEntity && s.pool<Terrain>().size() == 1) e = s.pool<Terrain>().entities()[0];
    if (entity != nullptr) *entity = e;
    return e != kNoEntity ? world_.assets.terrain(s.get<Terrain>(e)->file) : nullptr;
}

Entity Editor::createTerrain(int cells, float cell, const TerrainRecipe* recipe) {
    std::error_code ec;
    fs::create_directories(project_.root / "terrain", ec);
    fs::create_directories(project_.root / "materials", ec);
    TerrainAsset t;
    t.create(cells, cell);
    if (recipe != nullptr) {
        generateTerrain(t, *recipe);
        autoPaint(t, terrainSteep_, mathLerp(t.range().x, t.range().y, terrainSnow_));
    }
    const std::string file = "terrain/" + uniqueName(project_.root / "terrain", "terrain", ".terrain");
    if (!t.write(project_.root / file)) {
        ORANGE_ERROR("Cannot write %s", file.c_str());
        return kNoEntity;
    }
    struct Layer {
        const char* name;
        Vec3 color;
        float roughness, scale, bumps;
    };
    const Layer layers[4] = {{"terrain_grass", {0.29f, 0.36f, 0.16f}, 0.95f, 0.22f, 0.5f}, {"terrain_soil", {0.42f, 0.32f, 0.21f}, 0.95f, 0.35f, 0.7f}, {"terrain_rock", {0.42f, 0.4f, 0.38f}, 0.85f, 0.16f, 1.2f}, {"terrain_snow", {0.92f, 0.94f, 0.97f}, 0.55f, 0.2f, 0.25f}};
    std::string names[4];
    for (int i = 0; i < 4; ++i) {
        const Layer& l = layers[i];
        names[i] = std::string("materials/") + l.name + ".mat";
        if (fs::exists(project_.root / names[i], ec)) continue;
        Json j{{"baseColor", {l.color.x, l.color.y, l.color.z, 1}}, {"roughness", l.roughness}, {"uvScale", l.scale}, {"normalStrength", l.bumps}, {"albedoMap", "builtin:noise"}, {"normalMap", "builtin:bumps"}, {"worldUv", true}};
        if (i == 0) {
            j["grassHeight"] = 0.4f;
            j["grassDensity"] = 0.8f;
            j["grassWidth"] = 0.016f;
            j["grassColor"] = {0.4f, 0.47f, 0.2f};
        }
        std::ofstream(project_.root / names[i]) << j.dump(1) << '\n';
    }
    return createEntity("Terrain", [&](Entity e) {
        world_.scene.transform(e).position = Vec3{};
        Terrain& c = world_.scene.add<Terrain>(e);
        c.file = file;
        c.ground = names[0];
        c.soil = names[1];
        c.rock = names[2];
        c.top = names[3];
    });
}

// Plants are ordinary prefabs and materials of the project, made on first use and free to be changed.
Entity Editor::pathOf(Entity e) {
    Scene& s = world_.scene;
    if (!s.valid(e)) return kNoEntity;
    if (s.get<Path>(e) != nullptr) return e;
    const Entity parent = s.transform(e).parent;
    return s.valid(parent) && s.get<Path>(parent) != nullptr ? parent : kNoEntity;
}

Entity Editor::createPath(const std::string& name, const Path& recipe) {
    return createEntity(name, [&](Entity e) {
        Scene& s = world_.scene;
        s.add<Path>(e) = recipe;
        const Vec3 at = s.transform(e).position;
        int number = 0;
        for (const Vec3& offset : {Vec3{-9, 0, 0}, Vec3{-3, 0, -3}, Vec3{3, 0, 3}, Vec3{9, 0, 0}}) {
            const Entity point = s.create("Point " + std::to_string(++number), e);
            Vec3 ground;
            Vec3 normal;
            s.transform(point).position = offset;
            if (TerrainSystem::ground(s, world_.assets, at.x + offset.x, at.z + offset.z, ground, normal)) s.transform(point).position.y = ground.y - at.y;
        }
    });
}

// Two rails and a post from the parts that every project has.
Entity Editor::createFence() {
    std::error_code ec;
    fs::create_directories(project_.root / "prefabs", ec);
    fs::create_directories(project_.root / "materials", ec);
    const std::string wood = "materials/wood.mat";
    if (!fs::exists(project_.root / wood, ec)) {
        std::ofstream(project_.root / wood) << Json{{"baseColor", {0.42f, 0.3f, 0.2f, 1}}, {"roughness", 0.85f}, {"albedoMap", "builtin:noise"}, {"worldUv", true}}.dump(1) << '\n';
    }
    const std::string file = "prefabs/fence.prefab";
    if (!fs::exists(project_.root / file, ec)) {
        const std::string top = uuidToString(world_.scene.newUuid());
        Json entities = Json::array();
        entities.push_back({{"id", top}, {"name", "Fence"}, {"components", {{"Transform", Json::object()}, {"Collider", {{"size", {0.12f, 1.1f, 2}}, {"offset", {0, 0.55f, 0}}}}}}});
        const auto part = [&](const char* name, const Vec3& at, const Vec3& size) {
            entities.push_back({{"id", uuidToString(world_.scene.newUuid())}, {"parent", top}, {"name", name},
                                {"components", {{"Transform", {{"position", {at.x, at.y, at.z}}, {"scale", {size.x, size.y, size.z}}}}, {"MeshRenderer", {{"mesh", "builtin:cube"}, {"material", wood}}}}}});
        };
        part("Post", {0, 0.45f, 1}, {0.12f, 1.3f, 0.12f});
        part("Upper rail", {0, 0.9f, 0}, {0.05f, 0.12f, 2});
        part("Lower rail", {0, 0.45f, 0}, {0.05f, 0.12f, 2});
        std::ofstream(project_.root / file) << Json{{"version", 1}, {"entities", entities}}.dump(1) << '\n';
    }
    Path fence;
    fence.thing = file;
    fence.spacing = 2;
    fence.join = true;
    return createPath("Fence", fence);
}

// Behind the selected point: halfway to the next one, or going on from the last one.
void Editor::addPathPoint() {
    Scene& s = world_.scene;
    const Entity path = pathOf(primary());
    if (path == kNoEntity) return;
    updateEdit();
    s.updateTransforms();
    const std::vector<Entity> points = PathSystem::points(s, path);
    std::size_t after = points.empty() ? 0 : points.size() - 1;
    for (std::size_t i = 0; i < points.size(); ++i) {
        if (points[i] == primary()) after = i;
    }
    const auto place = [&](std::size_t i) { return s.transform(points[i]).position; };
    Vec3 at{};
    if (after + 1 < points.size()) at = (place(after) + place(after + 1)) * 0.5f;
    else if (points.size() > 2 && s.get<Path>(path)->closed) at = (place(after) + place(0)) * 0.5f;
    else if (points.size() > 1) at = place(after) * 2.0f - place(after - 1);
    else if (points.size() == 1) at = place(0) + Vec3{4, 0, 0};
    const Entity e = s.create("Point " + std::to_string(points.size() + 1), path);
    s.transform(e).position = at;
    if (!points.empty()) s.setParent(e, path, false, siblingIndex(points[after]) + 1);
    s.markDirty(e);
    record("Add path point", {}, {e});
    select(e);
}

Entity Editor::createScatter(const std::string& what) {
    std::error_code ec;
    fs::create_directories(project_.root / "prefabs", ec);
    fs::create_directories(project_.root / "materials", ec);
    const auto material = [&](const char* name, const Vec3& color, float roughness, float scale, float bumps) {
        const std::string file = std::string("materials/") + name + ".mat";
        if (fs::exists(project_.root / file, ec)) return file;
        Json j{{"baseColor", {color.x, color.y, color.z, 1}}, {"roughness", roughness}, {"uvScale", scale}, {"albedoMap", "builtin:noise"}};
        if (bumps > 0) {
            j["normalMap"] = "builtin:bumps";
            j["normalStrength"] = bumps;
        }
        std::ofstream(project_.root / file) << j.dump(1) << '\n';
        return file;
    };
    const auto prefab = [&](const char* name, const char* label, const Json& collider, const std::vector<Json>& parts) {
        const std::string file = std::string("prefabs/") + name + ".prefab";
        if (fs::exists(project_.root / file, ec)) return file;
        Json entities = Json::array();
        const std::string top = uuidToString(world_.scene.newUuid());
        entities.push_back({{"id", top}, {"name", label}, {"components", {{"Transform", Json::object()}}}});
        if (!collider.is_null()) entities[0]["components"]["Collider"] = collider;
        for (Json part : parts) {
            part["id"] = uuidToString(world_.scene.newUuid());
            part["parent"] = top;
            entities.push_back(std::move(part));
        }
        std::ofstream(project_.root / file) << Json{{"version", 1}, {"entities", entities}}.dump(1) << '\n';
        return file;
    };
    const auto part = [](const char* name, float y, const Vec3& size, const char* mesh, const std::string& surface) {
        Json look{{"mesh", mesh}, {"material", surface}};
        if (std::string(mesh) != "builtin:trunk") look["clearView"] = 2.6f;
        return Json{{"name", name}, {"components", {{"Transform", {{"position", {0, y, 0}}, {"scale", {size.x, size.y, size.z}}}}, {"MeshRenderer", look}}}};
    };
    const Json stem{{"shape", "Capsule"}, {"radius", 0.3f}, {"height", 3}, {"offset", {0, 1.5f, 0}}};
    Scatter r;
    if (what == "Trees") {
        r.thing = prefab("tree", "Tree", stem, {part("Trunk", 0, {0.9f, 3.4f, 0.9f}, "builtin:trunk", material("bark", {0.36f, 0.27f, 0.2f}, 0.95f, 1, 1.4f)), part("Crown", 4.4f, {5, 4.2f, 5}, "builtin:crown", material("leaves", {0.36f, 0.46f, 0.16f}, 0.75f, 0.7f, 0))});
        r.spacing = 7;
        r.maxSlope = 25;
        r.layer = Scatter::Ground;
    } else if (what == "Pines") {
        r.thing = prefab("pine", "Pine", stem, {part("Trunk", 0, {0.7f, 5, 0.7f}, "builtin:trunk", material("bark", {0.36f, 0.27f, 0.2f}, 0.95f, 1, 1.4f)), part("Needles", 0.4f, {8.5f, 8.5f, 8.5f}, "builtin:pine", material("needles", {0.17f, 0.29f, 0.17f}, 0.8f, 0.7f, 0))});
        r.spacing = 6;
        r.clumps = 0.8f;
    } else if (what == "Bushes") {
        r.thing = prefab("bush", "Bush", Json(), {part("Leaves", 0.4f, {1.7f, 1.3f, 1.7f}, "builtin:crown", material("leaves", {0.36f, 0.46f, 0.16f}, 0.75f, 0.7f, 0))});
        r.spacing = 3.5f;
        r.coverage = 0.4f;
        r.clumps = 0.9f;
        r.layer = Scatter::Ground;
    } else {
        r.thing = "builtin:rock";
        r.material = material("stone", {0.45f, 0.43f, 0.4f}, 0.85f, 1.5f, 1.0f);
        r.spacing = 8;
        r.coverage = 0.3f;
        r.minScale = 0.3f;
        r.maxScale = 1.8f;
        r.followGround = 1;
        r.sink = 0.1f;
        r.maxSlope = 50;
    }
    return createEntity(what, [&](Entity e) { world_.scene.add<Scatter>(e) = r; });
}

void Editor::beginStroke(TerrainAsset& t) {
    strokeHeights_ = t.heights;
    strokeWeights_ = t.weights;
    strokeRect_ = TerrainRect{};
}

void Editor::endStroke(TerrainAsset& t, const std::string& label) {
    if (strokeRect_.empty() || strokeHeights_.size() != t.heights.size()) {
        strokeHeights_.clear();
        return;
    }
    Change change;
    change.label = label;
    change.terrain = t.name;
    change.rect = strokeRect_;
    for (int z = strokeRect_.z0; z <= strokeRect_.z1; ++z) {
        const std::size_t row = static_cast<std::size_t>(z) * static_cast<std::size_t>(t.side());
        const std::ptrdiff_t a = static_cast<std::ptrdiff_t>(row) + strokeRect_.x0;
        const std::ptrdiff_t b = static_cast<std::ptrdiff_t>(row) + strokeRect_.x1 + 1;
        change.heightsBefore.insert(change.heightsBefore.end(), strokeHeights_.begin() + a, strokeHeights_.begin() + b);
        change.heightsAfter.insert(change.heightsAfter.end(), t.heights.begin() + a, t.heights.begin() + b);
        change.weightsBefore.insert(change.weightsBefore.end(), strokeWeights_.begin() + a, strokeWeights_.begin() + b);
        change.weightsAfter.insert(change.weightsAfter.end(), t.weights.begin() + a, t.weights.begin() + b);
    }
    if (change.heightsBefore == change.heightsAfter) {
        change.heightsBefore.clear();
        change.heightsAfter.clear();
    }
    if (change.weightsBefore == change.weightsAfter) {
        change.weightsBefore.clear();
        change.weightsAfter.clear();
    }
    strokeHeights_.clear();
    strokeWeights_.clear();
    if (change.heightsAfter.empty() && change.weightsAfter.empty()) return;
    dirtyTerrains_.insert(t.name);
    push(std::move(change));
}

void Editor::applyTerrain(const Change& c, bool forward) {
    TerrainAsset* t = world_.assets.terrain(c.terrain);
    if (t == nullptr || c.rect.x1 > t->cells || c.rect.z1 > t->cells) return;
    const std::vector<float>& heights = forward ? c.heightsAfter : c.heightsBefore;
    const std::vector<std::uint32_t>& weights = forward ? c.weightsAfter : c.weightsBefore;
    const std::size_t width = static_cast<std::size_t>(c.rect.x1 - c.rect.x0 + 1);
    for (int z = c.rect.z0; z <= c.rect.z1; ++z) {
        const std::size_t to = static_cast<std::size_t>(z) * static_cast<std::size_t>(t->side()) + static_cast<std::size_t>(c.rect.x0);
        const std::size_t from = static_cast<std::size_t>(z - c.rect.z0) * width;
        if (!heights.empty()) std::copy_n(heights.begin() + static_cast<std::ptrdiff_t>(from), width, t->heights.begin() + static_cast<std::ptrdiff_t>(to));
        if (!weights.empty()) std::copy_n(weights.begin() + static_cast<std::ptrdiff_t>(from), width, t->weights.begin() + static_cast<std::ptrdiff_t>(to));
    }
    world_.assets.terrainChanged(*t, c.rect, !heights.empty(), !weights.empty());
    dirtyTerrains_.insert(t->name);
}

void Editor::saveTerrains() {
    for (const std::string& name : dirtyTerrains_) {
        if (!world_.assets.saveTerrain(name)) ORANGE_ERROR("Cannot write %s", name.c_str());
    }
    dirtyTerrains_.clear();
}

void Editor::dropTerrainEdits() {
    for (const std::string& name : dirtyTerrains_) world_.assets.reloadTerrain(name);
    dirtyTerrains_.clear();
}

// One moment of a stroke at a place in the world.
void Editor::brushAt(TerrainAsset& t, Entity e, const Vec3& world, int mode, float seconds) {
    TerrainBrush b = brush_;
    b.mode = mode;
    b.target = strokeTarget_;
    b.seed = mode == TerrainBrush::Erode ? ++strokeSeed_ : brush_.seed;
    const Vec3 p = transformPoint(inverse(world_.scene.transform(e).world), world);
    const TerrainRect touched = applyBrush(t, b, Vec2{p.x, p.z}, seconds);
    world_.assets.terrainChanged(t, touched, mode != TerrainBrush::Paint, mode == TerrainBrush::Paint);
    strokeRect_.add(touched);
}

// Returns true while the brush owns the mouse.
bool Editor::sculpt(const Vec3& from, const Vec3& direction, bool hovered, float dt) {
    brushShown_ = false;
    if (!sculpting_ || playing() || !panelVisible_["Terrain"]) return false;
    Entity e = kNoEntity;
    TerrainAsset* t = editedTerrain(&e);
    if (t == nullptr) return false;
    const Mat4 inv = inverse(world_.scene.transform(e).world);
    float distance = 5000;
    Vec3 normal;
    const bool hit = hovered && !flying_ && t->raycast(transformPoint(inv, from), transformDirection(inv, direction), distance, normal);
    if (hit) {
        brushShown_ = true;
        brushPoint_ = from + direction * distance;
    }
    const ImGuiIO& io = ImGui::GetIO();
    const bool stroking = !strokeHeights_.empty();
    if (hit && !stroking && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.KeyAlt) {
        updateEdit();
        beginStroke(*t);
        strokeTarget_ = transformPoint(inv, brushPoint_).y;
    } else if (stroking && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        endStroke(*t, brush_.mode == TerrainBrush::Paint ? "Paint terrain" : "Sculpt terrain");
    }
    if (hit && !strokeHeights_.empty()) {
        int mode = brush_.mode;
        if (mode != TerrainBrush::Paint && io.KeyCtrl) mode = TerrainBrush::Smooth;
        else if (io.KeyShift && mode == TerrainBrush::Raise) mode = TerrainBrush::Lower;
        else if (io.KeyShift && mode == TerrainBrush::Lower) mode = TerrainBrush::Raise;
        brushAt(*t, e, brushPoint_, mode, std::min(dt, 0.05f));
    }
    if (!io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket)) brush_.radius = std::max(brush_.radius / 1.15f, 0.5f);
        if (ImGui::IsKeyPressed(ImGuiKey_RightBracket)) brush_.radius = std::min(brush_.radius * 1.15f, 200.0f);
    }
    return true;
}

void Editor::brushLines() {
    if (!brushShown_) return;
    for (const float k : {1.0f, std::max(brush_.hardness, 0.05f)}) {
        Vec3 last;
        for (int i = 0; i <= 64; ++i) {
            const float a = static_cast<float>(i) / 64 * 6.2831853f;
            Vec3 at = brushPoint_ + Vec3{std::cos(a), 0, std::sin(a)} * (brush_.radius * k);
            Vec3 normal;
            Vec3 ground;
            if (TerrainSystem::ground(world_.scene, world_.assets, at.x, at.z, ground, normal)) at.y = ground.y;
            at.y += 0.06f + brush_.radius * 0.004f;
            if (i > 0) lines_.line(last, at, k >= 1 ? IM_COL32(255, 150, 50, 255) : IM_COL32(255, 200, 140, 130));
            last = at;
        }
    }
}

void Editor::drawTerrain() {
    panelVisible_["Terrain"] = false;
    if (!beginPanel("Terrain")) return;
    panelVisible_["Terrain"] = true;
    Entity e = kNoEntity;
    TerrainAsset* t = editedTerrain(&e);
    ImGui::BeginDisabled(playing());
    const auto recipe = [&] {
        int seed = static_cast<int>(recipe_.seed);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Seed");
        ImGui::SameLine(96);
        ImGui::SetNextItemWidth(-ImGui::GetFrameHeight() - 6);
        if (ImGui::InputInt("##seed", &seed)) recipe_.seed = static_cast<std::uint32_t>(seed);
        ImGui::SameLine();
        if (ImGui::Button(ICON_FA_DICE)) recipe_.seed = recipe_.seed * 1664525u % 99991u + 1;
        slider("Height", &recipe_.height, 1, 400, "%.0f m", "From valley to peak, roughly", ImGuiSliderFlags_Logarithmic);
        slider("Hill size", &recipe_.feature, 10, 1000, "%.0f m", nullptr, ImGuiSliderFlags_Logarithmic);
        slider("Ridges", &recipe_.ridges, 0, 1, "%.2f", "0 for round hills, 1 for sharp mountains");
        float rain = static_cast<float>(recipe_.erosion);
        if (slider("Erosion", &rain, 0, 200, "%.0f", "How long it rained")) recipe_.erosion = static_cast<int>(rain);
        slider("Flat middle", &recipe_.flatMiddle, 0, 200, "%.0f m", "A plain around the origin to build on");
        slider("Rock above", &terrainSteep_, 10, 70, "%.0f deg", "Steeper ground is painted as rock");
        slider("Snow above", &terrainSnow_, 0, 1, "%.2f", "Part of the height range above which the top layer lies");
    };
    if (t == nullptr) {
        ImGui::TextWrapped("%s", e != kNoEntity ? "The file of this terrain is missing." : "This scene has no terrain yet.");
        ImGui::SeparatorText("New terrain");
        const int sizes[] = {128, 256, 512, 1024, 2048};
        char text[48];
        const auto describe = [&](int cells) {
            std::snprintf(text, sizeof(text), "%d x %d cells, %.0f m wide", cells, cells, static_cast<double>(static_cast<float>(cells) * newCell_));
            return text;
        };
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##size", describe(newCells_))) {
            for (const int c : sizes) {
                if (ImGui::Selectable(describe(c), c == newCells_)) newCells_ = c;
            }
            ImGui::EndCombo();
        }
        slider("Cell size", &newCell_, 0.25f, 8, "%.2f m", "Smaller cells take finer detail");
        recipe();
        ImGui::Spacing();
        if (ImGui::Button(ICON_FA_MOUNTAIN "  Create landscape", ImVec2(-1, 0))) deferred_.push_back([this] { createTerrain(newCells_, newCell_, &recipe_); });
        if (ImGui::Button("Create flat ground", ImVec2(-1, 0))) deferred_.push_back([this] { createTerrain(newCells_, newCell_, nullptr); });
        ImGui::EndDisabled();
        ImGui::End();
        return;
    }

    ImGui::Checkbox("Edit with the brush", &sculpting_);
    ImGui::SetItemTooltip("%s", "Left drag in the viewport. [ and ] change the size");
    const float width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 3) / 4;
    for (int i = 0; i < 7; ++i) {
        if (i % 4 != 0) ImGui::SameLine();
        const bool on = brush_.mode == i;
        if (on) ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(255, 138, 30, 90));
        if (ImGui::Button(kModes[i], ImVec2(width, 0))) {
            brush_.mode = i;
            sculpting_ = true;
        }
        ImGui::SetItemTooltip("%s", kModeTips[i]);
        if (on) ImGui::PopStyleColor();
    }
    if (brush_.mode == TerrainBrush::Paint) {
        Terrain& c = *world_.scene.get<Terrain>(e);
        std::string* names[4] = {&c.ground, &c.soil, &c.rock, &c.top};
        for (int i = 0; i < 4; ++i) {
            ImGui::PushID(i);
            if (ImGui::RadioButton("##layer", brush_.layer == i)) brush_.layer = i;
            ImGui::SameLine();
            const MaterialAsset& m = world_.assets.materials()[static_cast<std::size_t>(world_.assets.material(names[i]->empty() ? "builtin:default" : *names[i]))];
            ImGui::ColorButton("##color", ImVec4(m.baseColor.x, m.baseColor.y, m.baseColor.z, 1), ImGuiColorEditFlags_NoTooltip);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1);
            std::string value = *names[i];
            if (assetPicker("##material", value, FieldKind::Material)) {
                const Snapshot before = capture({e});
                *names[i] = value;
                record("Terrain layer", before, {});
            }
            ImGui::PopID();
        }
    }
    slider("Radius", &brush_.radius, 0.5f, 200, "%.1f m", nullptr, ImGuiSliderFlags_Logarithmic);
    slider("Strength", &brush_.strength, 0.02f, 2, "%.2f", nullptr, ImGuiSliderFlags_Logarithmic);
    slider("Hardness", &brush_.hardness, 0, 0.95f, "%.2f", "Part of the brush with full effect");

    const auto whole = [&](const char* label, const std::function<void(TerrainAsset&)>& change) {
        deferred_.push_back([this, name = t->name, label = std::string(label), change] {
            TerrainAsset* land = world_.assets.terrain(name);
            if (land == nullptr) return;
            updateEdit();
            beginStroke(*land);
            change(*land);
            strokeRect_ = {0, 0, land->cells, land->cells};
            world_.assets.terrainChanged(*land, strokeRect_, true, true);
            endStroke(*land, label);
        });
    };
    const float steep = terrainSteep_;
    const float snow = terrainSnow_;
    if (ImGui::CollapsingHeader("Whole terrain")) {
        recipe();
        if (ImGui::Button("Generate again", ImVec2(-1, 0))) {
            whole("Generate terrain", [recipe = recipe_, steep, snow](TerrainAsset& land) {
                generateTerrain(land, recipe);
                autoPaint(land, steep, mathLerp(land.range().x, land.range().y, snow));
            });
        }
        if (ImGui::Button("More rain", ImVec2(-1, 0))) {
            whole("Erode terrain", [seed = ++strokeSeed_](TerrainAsset& land) { erodeTerrain(land, {0, 0, land.cells, land.cells}, land.cells * land.cells / 4, seed); });
        }
        if (ImGui::Button("Paint by height and slope", ImVec2(-1, 0))) {
            whole("Paint terrain", [steep, snow](TerrainAsset& land) { autoPaint(land, steep, mathLerp(land.range().x, land.range().y, snow)); });
        }
    }
    ImGui::Spacing();
    ImGui::TextDisabled("%d x %d cells of %.2f m, %.1f to %.1f m high", t->cells, t->cells, static_cast<double>(t->cell), static_cast<double>(t->range().x), static_cast<double>(t->range().y));
    if (!dirtyTerrains_.empty()) ImGui::TextDisabled("%s", "Saved together with the scene");
    ImGui::EndDisabled();
    ImGui::End();
}

}  // namespace orange
