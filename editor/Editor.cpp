#include "editor/Editor.h"

#include <SDL2/SDL.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <fstream>
#include <unordered_set>

#include "engine/assets/GltfWriter.h"
#include "engine/core/CpuProfiler.h"
#include "engine/core/Log.h"
#include "engine/core/Programs.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace fs = std::filesystem;

namespace orange {

AssetType assetType(const fs::path& path) {
    std::string x = path.extension().string();
    std::transform(x.begin(), x.end(), x.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (x == ".scene") return AssetType::Scene;
    if (x == ".prefab") return AssetType::Prefab;
    if (x == ".lua" || x == ".flow") return AssetType::Script;
    if (x == ".mat") return AssetType::Material;
    if (x == ".png" || x == ".jpg" || x == ".jpeg" || x == ".tga" || x == ".bmp" || x == ".ogt") return AssetType::Texture;
    if (x == ".obj" || x == ".gltf" || x == ".glb") return AssetType::Model;
    if (x == ".blend") return AssetType::Blend;
    if (x == ".terrain") return AssetType::Terrain;
    if (x == ".shape") return AssetType::Shape;
    if (x == ".anim") return AssetType::Animation;
    if (x == ".tape") return AssetType::Recording;
    if (x == ".wav" || x == ".ogg" || x == ".sfx") return AssetType::Sound;
    return AssetType::Other;
}

const char* assetIcon(AssetType type) {
    switch (type) {
        case AssetType::Folder: return ICON_FA_FOLDER;
        case AssetType::Scene: return ICON_FA_FILM;
        case AssetType::Prefab: return ICON_FA_CUBES;
        case AssetType::Script: return ICON_FA_FILE_CODE;
        case AssetType::Recording: return ICON_FA_CLOCK_ROTATE_LEFT;
        case AssetType::Material: return ICON_FA_CIRCLE_HALF_STROKE;
        case AssetType::Texture: return ICON_FA_IMAGE;
        case AssetType::Model:
        case AssetType::Blend: return ICON_FA_CUBE;
        case AssetType::Terrain: return ICON_FA_MOUNTAIN;
        case AssetType::Shape: return ICON_FA_DRAW_POLYGON;
        case AssetType::Animation: return ICON_FA_PERSON_WALKING;
        case AssetType::Sound: return ICON_FA_VOLUME_HIGH;
        case AssetType::Other: break;
    }
    return ICON_FA_FILE;
}

ImU32 assetColor(AssetType type) {
    switch (type) {
        case AssetType::Folder: return IM_COL32(214, 164, 92, 255);
        case AssetType::Scene: return IM_COL32(255, 138, 30, 255);
        case AssetType::Prefab: return IM_COL32(94, 170, 255, 255);
        case AssetType::Script: return IM_COL32(120, 210, 140, 255);
        case AssetType::Recording: return IM_COL32(255, 160, 90, 255);
        case AssetType::Material: return IM_COL32(214, 120, 200, 255);
        case AssetType::Texture: return IM_COL32(100, 200, 205, 255);
        case AssetType::Model: return IM_COL32(150, 160, 255, 255);
        case AssetType::Blend: return IM_COL32(245, 146, 60, 255);
        case AssetType::Terrain: return IM_COL32(150, 190, 110, 255);
        case AssetType::Shape: return IM_COL32(150, 160, 255, 255);
        case AssetType::Animation: return IM_COL32(255, 128, 128, 255);
        case AssetType::Sound: return IM_COL32(240, 205, 90, 255);
        case AssetType::Other: break;
    }
    return IM_COL32(150, 150, 155, 255);
}

Editor::Editor(App& app, std::string settingsDirectory) : app_(app), world_(app.world), settingsDirectory_(std::move(settingsDirectory)) {
    defaultPanels();
    app_.renderer.settings.loadEnvironment();
    applyTheme();
    loadSettings();
    buildActions();
}

// ---- Settings and projects ----------------------------------------------------------------------------

void Editor::defaultPanels() {
    for (const char* name : {"Viewport", "Hierarchy", "Inspector", "Assets", "Console", "Profiler", "Optimizer", "Environment", "Render Settings", "Material", "Terrain", "Model", "Sound", "Input"}) panels_[name] = name != std::string("Input");
    panels_["Render Graph"] = false;
    panels_["Script"] = false;
    panels_["Animation"] = false;
    panels_["Nodes"] = false;
    panels_["Script nodes"] = false;
    panels_["Picture layout"] = false;
    panels_["Clips"] = false;
    panels_["Sequencer"] = false;
}

void Editor::loadSettings() {
    if (settingsDirectory_.empty()) {
        layoutReset_ = true;
        return;
    }
    // A layout in which nothing is docked was never arranged. Start over instead of showing a pile of tiny windows.
    std::ifstream file(settingsDirectory_ + "layout.ini");
    const std::string layout((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const std::size_t view = layout.find("[Window][Viewport]");
    layoutReady_ = view != std::string::npos && layout.substr(view, layout.find("\n[", view + 1) - view).find("DockId=") != std::string::npos;
    if (layoutReady_) ImGui::LoadIniSettingsFromMemory(layout.data(), layout.size());
    else layoutReset_ = true;
    std::ifstream in(settingsDirectory_ + "editor.json");
    const Json j = in ? Json::parse(in, nullptr, false) : Json();
    if (!j.is_object()) return;
    try {
        recent_ = j.value("recent", std::vector<std::string>{});
        if (layoutReset_) defaultPanels();
        else for (auto& [name, open] : panels_) open = j.value("panels", Json::object()).value(name, open);
        snap_ = j.value("snap", snap_);
        gridVisible = j.value("grid", gridVisible);
        showStats_ = j.value("stats", showStats_);
        showIcons_ = j.value("icons", showIcons_);
        camera.speed = std::clamp(j.value("cameraSpeed", camera.speed), 0.5f, 200.0f);
        if (!j.value("vsync", true)) app_.setVsync(false);
    } catch (const std::exception& e) {
        ORANGE_WARN("Ignoring damaged editor settings: %s", e.what());
    }
}

void Editor::saveSettings() {
    if (settingsDirectory_.empty()) return;
    if (layoutReady_) ImGui::SaveIniSettingsToDisk((settingsDirectory_ + "layout.ini").c_str());
    std::ofstream out(settingsDirectory_ + "editor.json");
    out << Json{{"recent", recent_}, {"panels", panels_}, {"snap", snap_}, {"grid", gridVisible}, {"stats", showStats_}, {"icons", showIcons_}, {"cameraSpeed", camera.speed}, {"vsync", app_.vsync}}.dump(2);
}

bool Editor::openProject(const fs::path& directory) {
    Project next;
    if (!next.load(directory)) return false;
    if (playing()) stop();
    if (hasKept_) forgetWork();  // Whoever opens another project has been asked about unsaved changes.
    project_ = next;
    if (experimentStep_ >= 0) {
        experimentStep_ = -1;
        if (experimentVsync_) app_.setVsync(true);
    }
    app_.renderer.settings = RenderSettings{};
    app_.renderer.settings.load(project_.render);
    world_.audio.load(project_.audio);
    app_.renderer.settings.loadEnvironment();
    measuredBase_ = 0;
    fitMessage_.clear();
    world_.input.setActions(project_.input);
    world_.saves.open(settingsDirectory_.empty() ? std::string() : settingsDirectory_ + "saves/" + project_.fileName() + ".json");
    world_.assets.setRoot(project_.root);
    world_.audio.setRoot(project_.root);
    world_.clearPrefabCache();
    folder_ = project_.root;
    findBlends();
    scriptPath_.clear();
    flow_ = {};
    scriptDefaults_.clear();
    materialName_.clear();
    const std::string path = project_.root.string();
    recent_.erase(std::remove(recent_.begin(), recent_.end(), path), recent_.end());
    recent_.insert(recent_.begin(), path);
    if (recent_.size() > 8) recent_.resize(8);
    saveSettings();
    if (project_.startScene.empty() || !openScene(project_.startScene)) newScene();
    findWork();
    return true;
}

bool Editor::createProject(const fs::path& directory, const std::string& name, const std::string& templateName) {
    std::error_code ec;
    if (fs::exists(directory / "project.json")) {
        ORANGE_ERROR("%s already holds a project", directory.string().c_str());
        return false;
    }
    if (!templateName.empty()) {
        const fs::path source = templatesDirectory() / templateName;
        Project copy;
        if (!copy.load(source)) return false;
        fs::create_directories(directory, ec);
        fs::copy(source, directory, fs::copy_options::recursive | fs::copy_options::skip_existing, ec);
        if (ec) {
            ORANGE_ERROR("Cannot create %s: %s", directory.string().c_str(), ec.message().c_str());
            return false;
        }
        copy.name = name;
        copy.about.clear();
        copy.root = directory;
        return copy.save() && openProject(directory);
    }
    for (const char* sub : {"scenes", "scripts", "prefabs", "materials", "models", "textures", "sounds"}) fs::create_directories(directory / sub, ec);
    if (ec) {
        ORANGE_ERROR("Cannot create %s: %s", directory.string().c_str(), ec.message().c_str());
        return false;
    }
    Project p;
    p.name = name;
    p.startScene = "scenes/main.scene";
    p.root = directory;
    if (!p.save()) return false;
    if (playing()) stop();
    newScene();
    if (!world_.scene.saveFile((directory / p.startScene).string())) return false;
    return openProject(directory);
}

void Editor::newScene() {
    if (playing()) stop();
    sequencePreview_ = sequencePlaying_ = false;
    poseOff();
    Scene& s = world_.scene;
    s.clear();
    s.environment = Environment{};
    const Entity sun = s.create("Sun");
    s.transform(sun).position = Vec3{0, 10, 0};
    s.transform(sun).rotation = fromEuler(Vec3{-48, 35, 0});
    Light& l = s.add<Light>(sun);
    l.type = Light::Directional;
    l.intensity = 3.5f;
    const Entity cam = s.create("Main Camera");
    s.transform(cam).position = Vec3{0, 3, 9};
    s.transform(cam).rotation = fromEuler(Vec3{-12, 0, 0});
    s.add<Camera>(cam);
    const Entity floor = s.create("Floor");
    s.transform(floor).position = Vec3{0, -0.5f, 0};
    s.transform(floor).scale = Vec3{40, 1, 40};
    s.add<MeshRenderer>(floor).material = "builtin:grid";
    s.add<Collider>(floor);
    scenePath_.clear();
    selection_.clear();
    undo_.clear();
    redo_.clear();
    savedAt_ = 0;
    editing_ = false;
    camera = EditorCamera{};
}

bool Editor::openScene(const std::string& name) {
    if (playing()) stop();
    if (world_.prefabsChanged()) world_.clearPrefabCache();
    dropTerrainEdits();
    dropShapeEdits();
    sequencePreview_ = sequencePlaying_ = false;
    poseOff();
    if (!world_.scene.loadFile(world_.assets.resolve(name).string())) return false;
    scenePath_ = name;
    audited_ = false;
    selection_.clear();
    undo_.clear();
    redo_.clear();
    savedAt_ = 0;
    editing_ = false;
    // Start from the game camera, so the scene opens on its good side.
    world_.scene.updateTransforms();
    CameraView view;
    if (world_.activeCamera(view)) {
        const Vec3 euler = toEuler(view.rotation);
        const float speed = camera.speed;
        camera = EditorCamera{};
        camera.speed = speed;
        camera.position = view.position;
        camera.pitch = euler.x;
        camera.yaw = euler.y;
    }
    return true;
}

bool Editor::saveScene(const std::string& name) {
    if (playing()) {
        ORANGE_WARN("Stop the game before saving, so the running state is not written to the scene");
        return false;
    }
    settleModel();
    const fs::path path = world_.assets.resolve(name);
    const Unposed plain(*this);
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (!world_.scene.saveFile(path.string())) return false;
    saveTerrains();
    saveShapes();
    saveFlow();
    scenePath_ = name;
    savedAt_ = undo_.size();
    ORANGE_INFO("Saved %s", name.c_str());
    if (assetType(name) == AssetType::Prefab) {
        world_.clearPrefabCache();
    } else if (project_.startScene.empty()) {
        project_.startScene = name;
        project_.save();
    }
    return true;
}

namespace {

// The player in a folder, for whatever system it is, or nothing.
fs::path playerIn(const fs::path& folder) {
    std::error_code ec;
    for (const char* name : {"orange_player.exe", "orange_player"}) {
        if (fs::is_regular_file(folder / name, ec)) return folder / name;
    }
    return {};
}

std::string contentOf(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// Whether two players were made from the same sources. Their shaders can still differ, as compilers do.
bool sameVersion(const fs::path& a, const fs::path& b) {
    const std::string own = contentOf(a / "resources" / "version.txt");
    return !own.empty() && own == contentOf(b / "resources" / "version.txt");
}

}  // namespace

std::vector<fs::path> Editor::otherSystems() {
    std::vector<fs::path> out;
    std::error_code ec;
    for (const fs::directory_entry& e : fs::directory_iterator(fs::path(App::executableDirectory()) / "systems", ec)) {
        if (e.is_directory(ec) && !playerIn(e.path()).empty()) out.push_back(e.path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

bool Editor::exportGame(std::string& result, const fs::path& from) {
    // Everything the player needs in one folder: program, shaders, fonts and the project.
    std::string name = project_.name;
    for (char& c : name) {
        if (std::isalnum(static_cast<unsigned char>(c)) == 0 && c != '-' && c != '_') c = '_';
    }
    const fs::path own = App::executableDirectory();
    const fs::path base = from.empty() ? own : from;
    const fs::path program = from.empty() ? own / (std::string("orange_player") + programs::kSuffix) : playerIn(from);
    const bool windows = program.extension() == ".exe";
    const fs::path out = project_.root / "build" / (from.empty() ? name : name + (windows ? "_Windows" : "_Linux"));
    if (!from.empty() && (program.empty() || !sameVersion(own, from))) {
        result = from.filename().string() + " is not of the same version as this editor";
        ORANGE_ERROR("Export failed: %s", result.c_str());
        return false;
    }
    try {
        fs::create_directories(out / "project");
        const auto overwrite = fs::copy_options::overwrite_existing | fs::copy_options::recursive;
        fs::copy_file(program, out / (windows ? name + ".exe" : name), fs::copy_options::overwrite_existing);
        for (const fs::directory_entry& e : fs::directory_iterator(base)) {
            if (windows && e.path().extension() == ".dll") fs::copy_file(e.path(), out / e.path().filename(), fs::copy_options::overwrite_existing);
        }
        fs::copy(base / "shaders", out / "shaders", overwrite);
        fs::copy(base / "resources", out / "resources", overwrite);
        for (const fs::directory_entry& e : fs::directory_iterator(project_.root)) {
            const std::string file = e.path().filename().string();
            if (file == "build" || file == "recordings" || file[0] == '.') continue;
            fs::copy(e.path(), out / "project" / file, overwrite);
        }
        // The game reads what was made of them.
        std::vector<fs::path> sources;
        for (const fs::directory_entry& e : fs::recursive_directory_iterator(out / "project")) {
            if (e.path().extension() == ".blend" || e.path().extension() == ".blend1") sources.push_back(e.path());
        }
        for (const fs::path& p : sources) fs::remove(p);
        // With what was imported, so the first start is as fast as every other.
        world_.assets.shipCache(out / "project");
    } catch (const std::exception& e) {
        result = e.what();
        ORANGE_ERROR("Export failed: %s", e.what());
        return false;
    }
    result = out.string();
    ORANGE_INFO("Exported %s", result.c_str());
    return true;
}

std::vector<int> Editor::playTogether(const std::vector<std::string>& forHost, const std::vector<std::string>& forGuest) {
    const std::string program = (fs::path(App::executableDirectory()) / (std::string("orange_player") + programs::kSuffix)).string();
    std::vector<int> started;
    for (const bool host : {true, false}) {
        const std::vector<std::string>& options = host ? forHost : forGuest;
        std::vector<std::string> words{program, project_.root.string(), "--scene=" + scenePath_, host ? "--host" : "--join=127.0.0.1"};
        words.insert(words.end(), options.begin(), options.end());
        std::string why;
        const int id = programs::start(words, {}, why);
        if (id == 0) {
            ORANGE_ERROR("Cannot start %s: %s", program.c_str(), why.c_str());
            break;
        }
        started.push_back(id);
    }
    return started;
}

// ---- Play mode ----------------------------------------------------------------------------------------

void Editor::play() {
    if (playing()) return;
    settleModel();
    saveFlow();  // What is seen is what runs.
    updateEdit();
    sequencePreview_ = sequencePlaying_ = false;
    poseOff();
    playSnapshot_ = world_.scene.save();
    keepWork(&playSnapshot_);
    playSelection_.clear();
    for (const Entity e : selection_) {
        if (world_.scene.valid(e)) playSelection_.push_back(world_.scene.info(e).uuid);
    }
    world_.paused = false;
    world_.quitRequested = false;
    inputSetup_.actions = world_.input.actions;
    tape_.marks = true;
    tape_.record(world_, 1234);
    seekTarget_ = -1;
    gameFocused_ = true;
    ejected_ = false;
}

void Editor::stop() {
    if (!playing()) return;
    tape_.eject(world_);
    seekTarget_ = -1;
    world_.stopPlay();
    world_.audio.load(project_.audio);  // The game may have changed them.
    world_.paused = false;
    world_.input.setActions(project_.input);
    world_.scene.load(playSnapshot_);
    selection_.clear();
    for (const std::uint64_t id : playSelection_) {
        if (const Entity e = world_.scene.findUuid(id); e != kNoEntity) selection_.push_back(e);
    }
    gameFocused_ = false;
    app_.setMouseLocked(false);
    world_.input.reset();
    editing_ = false;
    world_.quitRequested = false;
}

// ---- Selection and undo -------------------------------------------------------------------------------

void Editor::select(Entity e, bool add) {
    if (!add) selection_.clear();
    const auto it = std::find(selection_.begin(), selection_.end(), e);
    if (it != selection_.end()) selection_.erase(it);
    else if (world_.scene.valid(e)) selection_.push_back(e);
    if (world_.scene.valid(e)) scrollTo_ = e;
}

bool Editor::selected(Entity e) const {
    return std::find(selection_.begin(), selection_.end(), e) != selection_.end();
}

int Editor::siblingIndex(Entity e) {
    const Entity parent = world_.scene.transform(e).parent;
    const std::vector<Entity>& list = world_.scene.valid(parent) ? world_.scene.transform(parent).children : world_.scene.roots();
    const auto it = std::find(list.begin(), list.end(), e);
    return it == list.end() ? -1 : static_cast<int>(it - list.begin());
}

Editor::Snapshot Editor::capture(const std::vector<Entity>& entities) {
    Snapshot out;
    std::unordered_set<Entity> seen;
    std::vector<Entity> stack(entities.rbegin(), entities.rend());
    while (!stack.empty()) {
        const Entity e = stack.back();
        stack.pop_back();
        if (!world_.scene.valid(e) || !seen.insert(e).second || world_.scene.info(e).transient) continue;
        out.push_back({world_.scene.info(e).uuid, {savedEntity(e), siblingIndex(e)}});
        const std::vector<Entity>& c = world_.scene.transform(e).children;
        stack.insert(stack.end(), c.rbegin(), c.rend());
    }
    return out;
}

void Editor::record(const std::string& label, const Snapshot& before, const std::vector<Entity>& afterEntities) {
    Change change;
    change.label = label;
    std::unordered_map<std::uint64_t, std::size_t> index;
    for (const auto& [uuid, state] : before) {
        index[uuid] = change.items.size();
        change.items.push_back({uuid, state.first, Json(), state.second, -1});
    }
    // Known entities are compared one by one. Walking into their children here would mistake children that
    // were never part of the edit for new ones, and undo would delete them.
    for (Change::Item& item : change.items) {
        const Entity e = world_.scene.findUuid(item.uuid);
        if (e == kNoEntity) continue;
        item.after = savedEntity(e);
        item.orderAfter = siblingIndex(e);
    }
    for (auto& [uuid, state] : capture(afterEntities)) {
        if (index.count(uuid) == 0) change.items.push_back({uuid, Json(), std::move(state.first), -1, state.second});
    }
    std::erase_if(change.items, [](const Change::Item& i) { return i.before == i.after && i.orderBefore == i.orderAfter; });
    if (!change.items.empty()) push(std::move(change));
}

void Editor::push(Change change) {
    if (playing()) {  // Play mode edits are thrown away on stop.
        tape_.edited();
        return;
    }
    ++edits_;
    if (savedAt_ > undo_.size()) savedAt_ = static_cast<std::size_t>(-1);  // The saved state was in the redo branch.
    undo_.push_back(std::move(change));
    redo_.clear();
    if (undo_.size() > 300) {
        undo_.erase(undo_.begin());
        savedAt_ = savedAt_ == 0 ? static_cast<std::size_t>(-1) : savedAt_ - 1;
    }
}

void Editor::apply(const Change& change, bool forward) {
    if (!change.terrain.empty()) {
        applyTerrain(change, forward);
        return;
    }
    if (!change.sculptedTo.empty()) {
        movePoints(change.shape, forward ? change.sculptedTo : change.sculptedFrom);
        return;
    }
    if (!change.shape.empty()) {
        if (const auto& state = forward ? change.shapeAfter : change.shapeBefore; state != nullptr) {
            showShape(change.shape, *state, true);
            picked_ = state->picked;
        }
        if (change.items.empty()) return;
    }
    const Unposed plain(*this);
    Scene& s = world_.scene;
    std::unordered_set<std::uint64_t> doomed;
    for (const Change::Item& i : change.items) {
        if ((forward ? i.after : i.before).is_null()) doomed.insert(i.uuid);
    }
    for (const std::uint64_t id : doomed) {
        const Entity e = s.findUuid(id);
        if (e == kNoEntity) continue;
        // Destroying takes children along, so move out the ones that stay.
        for (const Entity c : std::vector<Entity>(s.transform(e).children)) {
            if (s.info(c).transient) continue;
            // Members that a newer version of the prefab brought go along with their instance.
            const Entity top = s.info(c).source != 0 ? s.instanceOf(c) : kNoEntity;
            if (top != kNoEntity && doomed.count(s.info(top).uuid) != 0) continue;
            if (doomed.count(s.info(c).uuid) == 0) s.setParent(c, kNoEntity, false);
        }
        s.destroy(e);
    }
    for (const Change::Item& i : change.items) {
        const Json& state = forward ? i.after : i.before;
        if (state.is_null()) continue;
        const Entity e = s.findUuid(i.uuid);
        if (e == kNoEntity) s.loadEntity(state, true);
        else s.applyEntity(e, state);
    }
    // Links last: parents may have been created after their children were listed.
    std::vector<const Change::Item*> ordered;
    for (const Change::Item& i : change.items) ordered.push_back(&i);
    std::stable_sort(ordered.begin(), ordered.end(), [&](const auto* a, const auto* b) { return (forward ? a->orderAfter : a->orderBefore) < (forward ? b->orderAfter : b->orderBefore); });
    selection_.clear();
    for (const Change::Item* i : ordered) {
        const Json& state = forward ? i->after : i->before;
        if (state.is_null()) continue;
        const Entity e = s.findUuid(i->uuid);
        const Entity parent = state.contains("parent") ? s.findUuid(uuidFromString(state["parent"].get<std::string>())) : kNoEntity;
        s.setParent(e, parent, false, forward ? i->orderAfter : i->orderBefore);
        s.markDirty(e);
    }
    for (const Change::Item& i : change.items) {
        const Entity e = s.findUuid(i.uuid);
        const Json& state = forward ? i.after : i.before;
        if (e == kNoEntity) continue;
        // Select the top of each restored subtree.
        const std::string parent = state.value("parent", std::string());
        const bool inner = std::any_of(change.items.begin(), change.items.end(), [&](const Change::Item& o) { return !parent.empty() && uuidToString(o.uuid) == parent; });
        if (!inner && selection_.size() < 1000) selection_.push_back(e);
    }
    const Json& env = forward ? change.environmentAfter : change.environmentBefore;
    if (env.is_object()) {
        JsonReader r{env};
        s.environment.reflect(r);
    }
    ++s.structureVersion;
    editing_ = false;
}

void Editor::undo() {
    settleModel();
    updateEdit();
    if (undo_.empty() || playing()) return;
    const Change c = std::move(undo_.back());
    undo_.pop_back();
    apply(c, false);
    redo_.push_back(c);
}

void Editor::redo() {
    if (redo_.empty() || playing()) return;
    const Change c = std::move(redo_.back());
    redo_.pop_back();
    apply(c, true);
    undo_.push_back(c);
}

void Editor::beginEdit(const std::string& label) {
    if (editing_ || playing()) return;
    editing_ = true;
    editLabel_ = label;
    editBefore_ = idleSnapshot_;
}

// Keeps a snapshot of the selection while nothing is being dragged. A widget that changes something can
// then report the edit after the fact, and the whole drag becomes one undo step.
void Editor::updateEdit() {
    const bool busy = ImGui::IsAnyItemActive() || gizmoUsed_;
    if (editing_ && !busy) {
        editing_ = false;
        record(editLabel_, editBefore_, {});
    }
    if (environmentEditing_ && !busy) {
        environmentEditing_ = false;
        Change c;
        c.label = "Environment";
        c.environmentBefore = idleEnvironment_;
        JsonWriter w{c.environmentAfter};
        world_.scene.environment.reflect(w);
        push(std::move(c));
    }
    if (busy || playing()) return;
    // Only the selected entities themselves: inspector and gizmo never touch children's own data.
    idleSnapshot_.clear();
    for (const Entity e : selection_) {
        if (world_.scene.valid(e)) idleSnapshot_.push_back({world_.scene.info(e).uuid, {savedEntity(e), siblingIndex(e)}});
    }
    // Its panel edits it without selecting it.
    if (const Entity e = panels_["Sequencer"] ? sequenceEntity() : kNoEntity; e != kNoEntity && !selected(e)) idleSnapshot_.push_back({sequence_, {savedEntity(e), siblingIndex(e)}});
    idleEnvironment_ = Json();
    JsonWriter w{idleEnvironment_};
    world_.scene.environment.reflect(w);
}

void Editor::beginEnvironmentEdit() {
    if (!playing()) environmentEditing_ = true;
}

// ---- Entity operations --------------------------------------------------------------------------------

std::vector<Entity> Editor::selectionRoots() {
    std::vector<Entity> out;
    for (const Entity e : selection_) {
        if (!world_.scene.valid(e)) continue;
        const bool inner = std::any_of(selection_.begin(), selection_.end(), [&](Entity o) { return o != e && world_.scene.valid(o) && world_.scene.isAncestor(o, e); });
        if (!inner) out.push_back(e);
    }
    return out;
}

Entity Editor::createEntity(const std::string& name, const std::function<void(Entity)>& setup, bool underSelection) {
    updateEdit();
    Scene& s = world_.scene;
    const Entity parent = underSelection ? primary() : kNoEntity;
    const Entity e = s.create(name, s.valid(parent) ? parent : kNoEntity);
    if (!s.valid(parent)) {
        const Vec3 forward = rotate(camera.rotation(), Vec3{0, 0, -1});
        Vec3 at = camera.position + forward * 8.0f;
        // Put it on the ground when looking down at it.
        if (forward.y < -0.05f && camera.position.y > 0) {
            const float t = -camera.position.y / forward.y;
            if (t < 40) at = camera.position + forward * t;
        }
        at.y = std::max(at.y, 0.0f);
        s.transform(e).position = Vec3{std::round(at.x * 2) / 2, std::round(at.y * 2) / 2, std::round(at.z * 2) / 2};
    }
    if (setup) setup(e);
    s.markDirty(e);
    record("Create " + name, {}, {e});
    select(e);
    return e;
}

Entity Editor::createDecal() {
    std::error_code ec;
    fs::create_directories(project_.root / "materials", ec);
    if (!fs::exists(project_.root / "materials/splat.mat", ec)) {
        std::ofstream(project_.root / "materials/splat.mat") << Json{{"baseColor", {0.55f, 0.12f, 0.08f, 1}}, {"roughness", 0.35f}, {"albedoMap", "builtin:splat"}}.dump(1) << '\n';
    }
    // Where the middle of the view meets something, facing out of it.
    const Vec3 forward = rotate(camera.rotation(), Vec3{0, 0, -1});
    float distance = 0;
    Vec3 normal{0, 1, 0};
    const bool hit = pick(camera.position, forward, &distance, &normal) != kNoEntity && distance < 200;
    return createEntity("Decal", [&](Entity e) {
        world_.scene.add<Decal>(e).material = "materials/splat.mat";
        Transform& t = world_.scene.transform(e);
        t.scale = Vec3{2, 1, 2};
        if (!hit) return;
        t.position = camera.position + forward * distance;
        t.rotation = fromTo(Vec3{0, 1, 0}, normal);
    });
}

void Editor::deleteSelection() {
    updateEdit();
    const std::vector<Entity> roots = selectionRoots();
    if (roots.empty()) return;
    const Snapshot before = capture(roots);
    for (const Entity e : roots) {
        if (playing()) world_.requestDestroy(e);
        else world_.scene.destroy(e);
    }
    selection_.clear();
    record("Delete", before, {});
}

void Editor::duplicateSelection() {
    updateEdit();
    std::vector<Entity> made;
    for (const Entity e : selectionRoots()) made.push_back(world_.scene.duplicate(e));
    if (made.empty()) return;
    record("Duplicate", {}, made);
    selection_ = made;
}

void Editor::copySelection() {
    clipboard_ = Json::array();
    for (const Entity e : selectionRoots()) clipboard_.push_back(world_.scene.saveSubtree(e));
}

void Editor::paste() {
    updateEdit();
    std::vector<Entity> made;
    if (!clipboard_.is_array()) return;
    for (const Json& j : clipboard_) made.push_back(world_.scene.loadSubtree(j));
    if (made.empty()) return;
    record("Paste", {}, made);
    selection_ = made;
}

void Editor::groupSelection() {
    updateEdit();
    const std::vector<Entity> roots = selectionRoots();
    if (roots.empty()) return;
    const Snapshot before = capture(roots);
    Scene& s = world_.scene;
    s.updateTransforms();
    Vec3 center{};
    for (const Entity e : roots) center += Vec3{s.transform(e).world.m[3][0], s.transform(e).world.m[3][1], s.transform(e).world.m[3][2]};
    const Entity parent = s.transform(roots.front()).parent;
    const Entity group = s.create("Group");
    s.setWorldTransform(group, center * (1.0f / static_cast<float>(roots.size())), Quat{});
    s.updateTransforms();
    if (s.valid(parent)) s.setParent(group, parent);
    s.updateTransforms();
    for (const Entity e : roots) s.setParent(e, group);
    record("Group", before, {group});
    select(group);
}

void Editor::reparent(Entity e, Entity parent, int position) {
    Scene& s = world_.scene;
    if (!s.valid(e) || e == parent || (s.valid(parent) && s.isAncestor(e, parent))) return;
    updateEdit();
    std::vector<Entity> moving = selected(e) ? selectionRoots() : std::vector<Entity>{e};
    const Snapshot before = capture(moving);
    for (const Entity m : moving) {
        if (m == parent || (s.valid(parent) && s.isAncestor(m, parent))) continue;
        // Removing it from the same list first shifts everything behind it.
        int at = position;
        if (at >= 0 && s.transform(m).parent == parent && siblingIndex(m) < at) --at;
        s.setParent(m, parent, true, at);
        if (position >= 0) position = siblingIndex(m) + 1;
    }
    record("Move in hierarchy", before, {});
}

void Editor::instantiateAsset(const std::string& path, const Vec3* position, Entity parent) {
    if (assetType(path) == AssetType::Blend) {
        const std::uint64_t under = world_.scene.valid(parent) ? world_.scene.info(parent).uuid : 0;
        const std::string made = blendModel(path, [this, model = path + ".glb", at = position != nullptr ? *position : Vec3{}, placed = position != nullptr, under] {
            instantiateAsset(model, placed ? &at : nullptr, under != 0 ? world_.scene.findUuid(under) : kNoEntity);
        });
        if (!made.empty()) instantiateAsset(made, position, parent);
        return;
    }
    updateEdit();
    Scene& s = world_.scene;
    const AssetType type = assetType(path);
    Entity e = kNoEntity;
    if (type == AssetType::Prefab) {
        refreshPrefabs();
        e = world_.instantiate(path, position, nullptr, true);
    } else if (type == AssetType::Model) {
        // Linked as well: when the file changes, what was not touched here follows it.
        refreshPrefabs();
        e = world_.instantiate(path, position, nullptr, true);
    } else if (type == AssetType::Shape) {
        if (world_.assets.shape(path) == nullptr) return;
        e = s.create(fs::path(path).stem().string());
        s.add<MeshRenderer>(e).mesh = path;
        s.add<Collider>(e).shape = Collider::Mesh;
    } else if (type == AssetType::Script) {
        e = s.create(fs::path(path).stem().string());
        s.add<Script>(e).file = path;
    } else if (type == AssetType::Sound) {
        e = s.create(fs::path(path).stem().string());
        s.add<AudioSource>(e).clip = path;
    } else {
        return;
    }
    if (!s.valid(e)) return;
    if (position != nullptr) {
        s.transform(e).position = *position;
        s.markDirty(e);
    }
    s.updateTransforms();
    if (s.valid(parent)) s.setParent(e, parent, false);
    record("Add " + s.info(e).name, {}, {e});
    select(e);
}

// ---- Actions, menus, dialogs --------------------------------------------------------------------------

void Editor::guarded(std::function<void()> next) {
    updateEdit();
    if (playing()) stop();
    if (undo_.size() == savedAt_ && !flowDirty()) {
        next();
        return;
    }
    afterGuard_ = std::move(next);
    dialog_ = Dialog::Unsaved;
    dialogOpening_ = true;
}

bool Editor::confirmClose() {
    if (closeConfirmed_) {
        if (hasKept_) forgetWork();
        saveSettings();
        return true;
    }
    if (dialog_ != Dialog::Unsaved) guarded([this] { closeConfirmed_ = true; });
    if (closeConfirmed_) {
        if (hasKept_) forgetWork();
        saveSettings();
    }
    return closeConfirmed_;
}

void Editor::buildActions() {
    const auto open = [this](Dialog d, std::string text = {}) {
        dialog_ = d;
        dialogOpening_ = true;
        dialogText_ = std::move(text);
        dialogMessage_.clear();
    };
    const auto idle = [this] { return !playing(); };
    const auto any = [this] { return !selection_.empty(); };
    const auto add = [this](const char* menu, const char* name, const char* icon, ImGuiKeyChord key, std::function<void()> run, std::function<bool()> enabled = {}, bool separator = false) -> Action& {
        Action a;
        a.menu = menu;
        a.name = name;
        a.icon = icon;
        a.shortcut = key;
        a.run = std::move(run);
        a.enabled = std::move(enabled);
        a.separator = separator;
        actions_.push_back(std::move(a));
        return actions_.back();
    };
    const auto toggle = [&](const char* menu, const char* name, ImGuiKeyChord key, bool& value, bool separator = false) {
        add(menu, name, "", key, [&value] { value = !value; }, {}, separator).checked = [&value] { return value; };
    };
    const int ctrl = ImGuiMod_Ctrl;
    const int shift = ImGuiMod_Shift;

    add("File", "New scene", ICON_FA_FILE, ctrl | ImGuiKey_N, [this] { guarded([this] { newScene(); }); });
    add("File", "Open scene...", ICON_FA_FOLDER_OPEN, ctrl | ImGuiKey_O, [this, open] { guarded([open] { open(Dialog::OpenScene); }); });
    add("File", "Save scene", ICON_FA_FLOPPY_DISK, ctrl | ImGuiKey_S, [this, open] {
        updateEdit();
        if (!graphName_.empty() && graphLast_ != graphSaved_) saveGraph();
        if (scenePath_.empty()) open(Dialog::SaveAs, "scenes/untitled.scene");
        else saveScene(scenePath_);
    }, idle);
    add("File", "Save scene as...", "", ctrl | shift | ImGuiKey_S, [this, open] { open(Dialog::SaveAs, scenePath_.empty() ? "scenes/untitled.scene" : scenePath_); }, idle);
    add("File", "Use as start scene", ICON_FA_FLAG, 0, [this] {
        project_.startScene = scenePath_;
        if (project_.save()) ORANGE_INFO("The game now starts with %s", scenePath_.c_str());
    }, [this] { return !scenePath_.empty() && scenePath_ != project_.startScene; });
    add("File", "New project...", ICON_FA_FOLDER_PLUS, 0, [this] { guarded([this] { openHub(); }); }, {}, true);
    add("File", "Open project...", "", 0, [this, open] { guarded([this, open] { open(Dialog::OpenProject, project_.root.string()); }); });
    add("File", "Save as model...", ICON_FA_CUBE, 0, [this, open] {
        const std::string name = selection_.empty() ? fs::path(scenePath_).stem().string() : world_.scene.info(primary()).name;
        open(Dialog::SaveModel, "models/" + (name.empty() ? std::string("scene") : name) + ".glb");
    });
    add("File", "Export game...", ICON_FA_BOX_OPEN, ctrl | shift | ImGuiKey_B, [open] { open(Dialog::Export); }, idle, true);
    add("File", "Quit", ICON_FA_RIGHT_FROM_BRACKET, ctrl | ImGuiKey_Q, [this] { app_.closeRequested = true; }, {}, true);

    add("Edit", "Undo", ICON_FA_ROTATE_LEFT, ctrl | ImGuiKey_Z, [this] { undo(); }, [this] { return !undo_.empty() && !playing(); }).repeat = true;
    add("Edit", "Redo", ICON_FA_ROTATE_RIGHT, ctrl | shift | ImGuiKey_Z, [this] { redo(); }, [this] { return !redo_.empty() && !playing(); }).repeat = true;
    add("Edit", "Copy", ICON_FA_COPY, ctrl | ImGuiKey_C, [this] { copySelection(); }, any, true);
    add("Edit", "Paste", ICON_FA_PASTE, ctrl | ImGuiKey_V, [this] { paste(); }, [this] { return clipboard_.is_array(); });
    add("Edit", "Duplicate", ICON_FA_CLONE, ctrl | ImGuiKey_D, [this] { duplicateSelection(); }, any);
    add("Edit", "Delete", ICON_FA_TRASH, ImGuiKey_Delete, [this] { deleteSelection(); }, any);
    add("Edit", "Rename", ICON_FA_PEN, ImGuiKey_F2, [this] {
        renaming_ = primary();
        renameFocus_ = true;
        renameText_ = world_.scene.info(renaming_).name;
        showPanel("Hierarchy");
    }, any);
    add("Edit", "Add path point", ICON_FA_CIRCLE_PLUS, ImGuiMod_Shift | ImGuiKey_P, [this] { addPathPoint(); }, [this] { return pathOf(primary()) != kNoEntity; });
    add("Edit", "Group", ICON_FA_LAYER_GROUP, ctrl | ImGuiKey_G, [this] { groupSelection(); }, any);
    add("Edit", "Select all", "", ctrl | ImGuiKey_A, [this] {
        selection_ = world_.scene.pool<Info>().entities();
        std::erase_if(selection_, [this](Entity e) { return world_.scene.info(e).transient; });
    }, {}, true);
    add("Edit", "Deselect", "", 0, [this] { selection_.clear(); }, any);
    add("Edit", "Save selection as prefab", ICON_FA_CUBES, 0, [this] { savePrefab(primary()); }, any, true);
    const auto linked = [this] { return !playing() && world_.scene.instanceOf(primary()) != kNoEntity; };
    const auto editable = [this, linked] { return linked() && !AssetLibrary::isModel(world_.scene.info(world_.scene.instanceOf(primary())).prefab); };
    add("Edit", "Open prefab", ICON_FA_PEN_TO_SQUARE, 0, [this] {
        const std::string file = world_.scene.info(world_.scene.instanceOf(primary())).prefab;
        guarded([this, file] { openScene(file); });
    }, editable);
    add("Edit", "Apply to prefab", ICON_FA_FLOPPY_DISK, 0, [this] { applyInstance(primary()); }, editable);
    add("Edit", "Revert to prefab", ICON_FA_ROTATE_LEFT, 0, [this] { revertInstance(primary()); }, linked);
    add("Edit", "Unlink from prefab", ICON_FA_LINK_SLASH, 0, [this] { unlinkInstance(primary()); }, linked);

    add("Create", "Empty entity", ICON_FA_CIRCLE_DOT, ctrl | shift | ImGuiKey_N, [this] { createEntity("Entity", {}); });
    add("Create", "Empty child", "", 0, [this] { createEntity("Entity", {}, true); }, any);
    bool first = true;
    for (const char* mesh : AssetLibrary::builtinMeshes()) {
        std::string name = std::string(mesh).substr(8);
        name[0] = static_cast<char>(std::toupper(name[0]));
        actions_.push_back(Action{"Create", name, ICON_FA_CUBE, 0, [this, name, mesh] {
            createEntity(name, [&](Entity e) {
                Scene& s = world_.scene;
                s.add<MeshRenderer>(e).mesh = mesh;
                Collider& c = s.add<Collider>(e);
                if (name == "Sphere" || name == "Rock") c.shape = Collider::Sphere;
                if (name == "Capsule") c.shape = Collider::Capsule;
                if (name == "Plane") c.size = Vec3{1, 0.02f, 1};
                if (name == "Plane") s.transform(e).scale = Vec3{10, 1, 10};
                else s.transform(e).position.y += name == "Capsule" ? 1.0f : 0.5f;
            });
        }, {}, {}, first, false});
        first = false;
    }
    const auto light = [this](const char* name, int type, float intensity) {
        return [this, name, type, intensity] {
            createEntity(name, [&](Entity e) {
                Light& l = world_.scene.add<Light>(e);
                l.type = type;
                l.intensity = intensity;
                world_.scene.transform(e).position.y += 3;
                if (type != Light::Point) world_.scene.transform(e).rotation = fromEuler(Vec3{type == Light::Spot ? -90.0f : -50.0f, 30, 0});
            });
        };
    };
    add("Create", "Point light", ICON_FA_LIGHTBULB, 0, light("Point Light", Light::Point, 20), {}, true);
    add("Create", "Spot light", ICON_FA_LIGHTBULB, 0, light("Spot Light", Light::Spot, 60));
    add("Create", "Directional light", ICON_FA_SUN, 0, light("Sun", Light::Directional, 3.5f));
    add("Create", "Camera at view", ICON_FA_VIDEO, 0, [this] {
        createEntity("Camera", [&](Entity e) {
            world_.scene.add<Camera>(e).primary = world_.scene.pool<Camera>().size() == 1;
            world_.scene.transform(e).position = camera.position;
            world_.scene.transform(e).rotation = camera.rotation();
        });
    }, {}, true);
    add("Create", "Terrain", ICON_FA_MOUNTAIN, 0, [this] { showPanel("Terrain"); });
    add("Create", "Water", ICON_FA_WATER, 0, [this] {
        const Vec3 forward = rotate(camera.rotation(), Vec3{0, 0, -1});
        float distance = 0;
        const bool hit = pick(camera.position, forward, &distance) != kNoEntity && distance < 500;
        createEntity("Water", [&](Entity e) {
            world_.scene.add<Water>(e);
            if (hit) world_.scene.transform(e).position = camera.position + forward * distance + Vec3{0, 0.5f, 0};
        });
    });
    add("Create", "Scattered trees", ICON_FA_TREE, 0, [this] { createScatter("Trees"); });
    add("Create", "Scattered pines", ICON_FA_TREE, 0, [this] { createScatter("Pines"); });
    add("Create", "Scattered bushes", ICON_FA_LEAF, 0, [this] { createScatter("Bushes"); });
    add("Create", "Scattered rocks", ICON_FA_CUBES, 0, [this] { createScatter("Rocks"); });
    add("Create", "Path", ICON_FA_ROUTE, 0, [this] { createPath("Path", {}); });
    add("Create", "Road", ICON_FA_ROAD, 0, [this] {
        Path road;
        road.width = 4;
        createPath("Road", road);
    });
    add("Create", "Fence", ICON_FA_GRIP_LINES, 0, [this] { createFence(); });
    add("Create", "Decal", ICON_FA_STAMP, 0, [this] { createDecal(); });
    add("Create", "Navigation area", ICON_FA_ROUTE, 0, [this] {
        createEntity("Navigation", [&](Entity e) { world_.scene.add<NavArea>(e); });
    }, [this] { return world_.scene.pool<NavArea>().size() == 0; });
    add("Create", "Sequence", ICON_FA_FILM, 0, [this] {
        const Entity e = createEntity("Sequence", [&](Entity n) { world_.scene.add<Sequence>(n); });
        world_.scene.transform(e).position = Vec3{};
        world_.scene.markDirty(e);
        sequencePreview_ = sequencePlaying_ = false;
        sequence_ = world_.scene.info(e).uuid;
        sequenceTrack_ = sequenceKey_ = -1;
        sequenceTime_ = 0;
        showPanel("Sequencer");
    });
    add("Create", "Particle emitter", ICON_FA_FIRE, 0, [this] { createEntity("Particles", [&](Entity e) { world_.scene.add<ParticleEmitter>(e); }); });
    add("Create", "Sound", ICON_FA_VOLUME_HIGH, 0, [this] { createEntity("Sound", [&](Entity e) { world_.scene.add<AudioSource>(e); }); });
    add("Create", "Character", ICON_FA_PERSON, 0, [this] {
        const Entity root = createEntity("Character", [&](Entity e) {
            world_.scene.add<CharacterController>(e);
            const Entity body = world_.scene.create("Body", e);
            world_.scene.transform(body).position = Vec3{0, 0.9f, 0};
            world_.scene.transform(body).scale = Vec3{0.8f, 0.9f, 0.8f};
            world_.scene.add<MeshRenderer>(body).mesh = "builtin:capsule";
        });
        select(root);
    });
    add("Create", "Stress grid (10,000 objects)", ICON_FA_GAUGE_HIGH, 0, [this] {
        createEntity("Stress Grid", [&](Entity root) {
            Scene& s = world_.scene;
            s.transform(root).position = Vec3{};
            const char* meshes[] = {"builtin:rock", "builtin:sphere", "builtin:torus", "builtin:cube"};
            for (int i = 0; i < 10000; ++i) {
                const Entity e = s.create("Object", root);
                s.transform(e).position = Vec3{static_cast<float>(i % 100 - 50) * 2, 0.5f, static_cast<float>(i / 100 - 50) * 2};
                s.transform(e).rotation = fromEuler(Vec3{0, static_cast<float>(i * 37 % 360), 0});
                s.add<MeshRenderer>(e).mesh = meshes[(i * 7 + i / 100) % 4];
            }
        });
    }, {}, true);

    modelActions();

    add("Game", "Play / stop", ICON_FA_PLAY, ctrl | ImGuiKey_P, [this] { playing() ? stop() : play(); });
    add("Game", "Play together", ICON_FA_USERS, ctrl | shift | ImGuiKey_T, [this] {
        guarded([this] {
            const std::vector<int> started = playTogether();
            games_.insert(games_.end(), started.begin(), started.end());
        });
    }, [this] { return !playing() && !scenePath_.empty() && world_.scene.pool<PlayerEntity>().size() > 0; });
    add("Game", "Pause", ICON_FA_PAUSE, ctrl | shift | ImGuiKey_P, [this] { world_.paused = !world_.paused; }, [this] { return playing(); });
    add("Game", "Step one tick", ICON_FA_FORWARD_STEP, ImGuiKey_F10, [this] {
        world_.paused = true;
        world_.tick();
    }, [this] { return playing(); }).repeat = true;
    add("Game", "One tick back", ICON_FA_BACKWARD_STEP, ImGuiKey_F9, [this] { seek((seekTarget_ >= 0 ? seekTarget_ : static_cast<std::int64_t>(tape_.position())) - 1); }, [this] { return playing(); }).repeat = true;
    add("Game", "Back to the start of the session", ICON_FA_CLOCK_ROTATE_LEFT, 0, [this] { seek(0); }, [this] { return playing(); });
    add("Game", "Take over from here", ICON_FA_GAMEPAD, 0, [this] {
        tape_.takeOver(world_);
        world_.paused = false;
        gameFocused_ = !ejected_;
    }, [this] { return playing() && tape_.mode() == Tape::Replay && seekTarget_ < 0; });
    add("Game", "Save the session as a recording", ICON_FA_FLOPPY_DISK, 0, [this] { saveRecording(); }, [this] { return playing(); });
    add("Game", "Free camera while playing", ICON_FA_EJECT, ImGuiKey_F8, [this] {
        ejected_ = !ejected_;
        gameFocused_ = !ejected_;
        CameraView v;
        if (ejected_ && world_.activeCamera(v)) {
            camera.position = v.position;
            camera.pitch = toEuler(v.rotation).x;
            camera.yaw = toEuler(v.rotation).y;
        }
    }, [this] { return playing(); }).checked = [this] { return ejected_; };
    add("Game", "Forget saved progress", ICON_FA_ERASER, 0, [this] {
        world_.saves.values = Json::object();
        world_.saves.touch();
        world_.saves.flush();
        ORANGE_INFO("The game starts from the beginning again");
    }, [this] { return !playing() && !world_.saves.values.empty(); });

    toggle("View", "Grid", ImGuiKey_G, gridVisible);
    toggle("View", "Statistics", 0, showStats_);
    toggle("View", "Light and camera icons", 0, showIcons_);
    toggle("View", "Colliders", 0, showColliders_);
    toggle("View", "Navigation", 0, showNavigation_);
    add("Window", "Measure this view", ICON_FA_STOPWATCH, 0, [this] {
        showPanel("Optimizer");
        startMeasuring();
    }, [this] { return experimentStep_ < 0; });
    toggle("View", "Freeze culling", 0, app_.renderer.settings.frustumFreeze);
    add("View", "Frame selection", ICON_FA_CROSSHAIRS, ImGuiKey_F, [this] { frameSelection(); }, any, true);
    add("View", "Move camera to game camera", "", 0, [this] {
        CameraView v;
        if (!world_.activeCamera(v)) return;
        camera.position = v.position;
        camera.pitch = toEuler(v.rotation).x;
        camera.yaw = toEuler(v.rotation).y;
    });
    first = true;
    for (int i = 0; i < static_cast<int>(DebugView::Count); ++i) {
        Action a;
        a.menu = "View/Debug view";
        a.name = kDebugViewNames[i];
        a.run = [this, i] { app_.renderer.settings.view = static_cast<DebugView>(i); };
        a.checked = [this, i] { return static_cast<int>(app_.renderer.settings.view) == i; };
        actions_.push_back(std::move(a));
    }
    for (auto& [name, visible] : panels_) {
        bool* value = &visible;
        const std::string panel = name;
        actions_.push_back(Action{"Window", panel, "", 0, [this, value, panel] {
            *value = !*value;
            if (*value) focusPanel(panel);
        }, {}, [value] { return *value; }, false, false});
    }
    add("Window", "Reset layout", ICON_FA_TABLE_COLUMNS, 0, [this] {
        defaultPanels();
        layoutReset_ = true;
    }, {}, true);
    add("Window", "Fullscreen", "", ImGuiKey_F11, [this] {
        const bool full = (SDL_GetWindowFlags(app_.window) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0;
        SDL_SetWindowFullscreen(app_.window, full ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
    });
    add("Help", "Command palette", ICON_FA_MAGNIFYING_GLASS, ctrl | ImGuiKey_K, [this] {
        paletteOpen_ = paletteFocus_ = true;
        paletteText_.clear();
        paletteIndex_ = 0;
    });
    add("Help", "About and shortcuts", ICON_FA_CIRCLE_INFO, ImGuiKey_F1, [open] { open(Dialog::About); });
    add("", "Select tool", ICON_FA_ARROW_POINTER, ImGuiKey_Q, [this] { gizmo_ = 0; });
    add("", "Move tool", ICON_FA_UP_DOWN_LEFT_RIGHT, ImGuiKey_W, [this] { gizmo_ = 1; });
    add("", "Rotate tool", ICON_FA_ROTATE, ImGuiKey_E, [this] { gizmo_ = 2; });
    add("", "Scale tool", ICON_FA_UP_RIGHT_AND_DOWN_LEFT_FROM_CENTER, ImGuiKey_R, [this] { gizmo_ = 3; });
    add("", "Toggle local or world axes", ICON_FA_GLOBE, ImGuiKey_X, [this] { localSpace_ = !localSpace_; });
    add("", "Toggle snapping", ICON_FA_MAGNET, 0, [this] { snap_ = !snap_; });
    add("", "Save script", ICON_FA_FLOPPY_DISK, 0, [this] {
        std::ofstream out(world_.assets.resolve(scriptPath_), std::ios::binary);
        out << scriptText_;
        if (out.flush()) scriptSaved_ = scriptText_;
        else ORANGE_ERROR("Cannot write %s", scriptPath_.c_str());
    }, [this] { return !scriptPath_.empty(); });
}

bool Editor::runAction(const std::string& name) {
    for (Action& a : actions_) {
        if (a.name != name) continue;
        if (a.enabled && !a.enabled()) return false;
        perform(a);
        return true;
    }
    return false;
}

// While parts of a shape are edited, some actions are about those.
void Editor::perform(const Action& a) {
    if (!modelShortcut(a.name)) a.run();
}

void Editor::handleShortcuts() {
    if (hub_ || gameFocused_ || flying_ || dialog_ != Dialog::None || paletteOpen_) return;
    const ImGuiIO& io = ImGui::GetIO();
    for (std::size_t i = 0; i < actions_.size(); ++i) {
        const Action& a = actions_[i];
        if (a.shortcut == 0) continue;
        // While typing, only function keys and save, play and palette style chords go through.
        if (io.WantTextInput) {
            const ImGuiKey key = static_cast<ImGuiKey>(a.shortcut & ~ImGuiMod_Mask_);
            const bool global = key == ImGuiKey_S || key == ImGuiKey_P || key == ImGuiKey_K || (key >= ImGuiKey_F1 && key <= ImGuiKey_F12);
            if (!global) continue;
        }
        if (!ImGui::IsKeyChordPressed(a.shortcut, a.repeat ? ImGuiInputFlags_Repeat : ImGuiInputFlags_None)) continue;
        // Ctrl+S inside the script editor saves the script.
        if (a.name == "Save scene" && io.WantTextInput && scriptText_ != scriptSaved_ && runAction("Save script")) return;
        if (!io.WantTextInput && (graphShortcut(a.name) || nodesShortcut(a.name) || flowShortcut(a.name))) return;
        if (!a.enabled || a.enabled()) perform(a);
        return;
    }
    if (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !modelEscape()) selection_.clear();
}

void Editor::applyTheme() {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 4;
    s.ChildRounding = 4;
    s.FrameRounding = 4;
    s.PopupRounding = 6;
    s.GrabRounding = 3;
    s.TabRounding = 4;
    s.TabMinWidthShrink = FLT_MAX;  // Whole names. Tabs that do not fit are scrolled to.
    s.TabCloseButtonMinWidthUnselected = FLT_MAX;
    s.ScrollbarRounding = 6;
    s.ScrollbarSize = 11;
    s.WindowPadding = {8, 8};
    s.FramePadding = {7, 4};
    s.ItemSpacing = {7, 5};
    s.ItemInnerSpacing = {6, 4};
    s.IndentSpacing = 15;
    s.WindowBorderSize = 1;
    s.PopupBorderSize = 1;
    s.TabBarOverlineSize = 2;
    s.DockingSeparatorSize = 2;
    s.WindowMenuButtonPosition = ImGuiDir_None;
    s.SeparatorTextBorderSize = 1;
    const auto grey = [](float v, float a = 1.0f) { return ImVec4(v, v * 1.01f, v * 1.05f, a); };
    const auto orange = [](float a, float k = 1.0f) { return ImVec4(1.0f * k, 0.54f * k, 0.12f * k, a); };
    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = grey(0.89f);
    c[ImGuiCol_TextDisabled] = grey(0.5f);
    c[ImGuiCol_WindowBg] = grey(0.105f);
    c[ImGuiCol_ChildBg] = grey(0.0f, 0.0f);
    c[ImGuiCol_PopupBg] = grey(0.13f, 0.985f);
    c[ImGuiCol_Border] = grey(0.2f);
    c[ImGuiCol_FrameBg] = grey(0.165f);
    c[ImGuiCol_FrameBgHovered] = grey(0.21f);
    c[ImGuiCol_FrameBgActive] = grey(0.25f);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TitleBgCollapsed] = grey(0.075f);
    c[ImGuiCol_MenuBarBg] = grey(0.075f);
    c[ImGuiCol_ScrollbarBg] = grey(0.0f, 0.0f);
    c[ImGuiCol_ScrollbarGrab] = grey(0.27f);
    c[ImGuiCol_ScrollbarGrabHovered] = grey(0.35f);
    c[ImGuiCol_ScrollbarGrabActive] = grey(0.42f);
    c[ImGuiCol_CheckMark] = orange(1);
    c[ImGuiCol_SliderGrab] = orange(0.85f);
    c[ImGuiCol_SliderGrabActive] = orange(1);
    c[ImGuiCol_Button] = grey(0.19f);
    c[ImGuiCol_ButtonHovered] = grey(0.26f);
    c[ImGuiCol_ButtonActive] = orange(0.55f);
    c[ImGuiCol_Header] = orange(0.22f);
    c[ImGuiCol_HeaderHovered] = grey(1.0f, 0.075f);
    c[ImGuiCol_HeaderActive] = orange(0.34f);
    c[ImGuiCol_Separator] = grey(0.2f);
    c[ImGuiCol_SeparatorHovered] = c[ImGuiCol_SeparatorActive] = orange(0.8f);
    c[ImGuiCol_ResizeGrip] = grey(0.0f, 0.0f);
    c[ImGuiCol_ResizeGripHovered] = c[ImGuiCol_ResizeGripActive] = orange(0.6f);
    c[ImGuiCol_Tab] = c[ImGuiCol_TabDimmed] = grey(0.075f);
    c[ImGuiCol_TabHovered] = grey(0.18f);
    c[ImGuiCol_TabSelected] = c[ImGuiCol_TabDimmedSelected] = grey(0.105f);
    c[ImGuiCol_TabSelectedOverline] = orange(1);
    c[ImGuiCol_TabDimmedSelectedOverline] = grey(0.3f);
    c[ImGuiCol_DockingPreview] = orange(0.5f);
    c[ImGuiCol_DockingEmptyBg] = grey(0.06f);
    c[ImGuiCol_TableHeaderBg] = grey(0.145f);
    c[ImGuiCol_TableBorderStrong] = c[ImGuiCol_TableBorderLight] = grey(0.17f);
    c[ImGuiCol_TableRowBgAlt] = grey(1.0f, 0.018f);
    c[ImGuiCol_TextSelectedBg] = orange(0.35f);
    c[ImGuiCol_DragDropTarget] = orange(1);
    c[ImGuiCol_NavCursor] = orange(0.7f);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.55f);
    c[ImGuiCol_TreeLines] = grey(0.22f);
}

void Editor::defaultLayout(ImGuiID dockspace) {
    ImGui::DockBuilderRemoveNode(dockspace);
    ImGui::DockBuilderAddNode(dockspace, ImGuiDockNodeFlags_DockSpace);
    ImGui::DockBuilderSetNodeSize(dockspace, ImGui::GetMainViewport()->WorkSize);
    ImGuiID center = dockspace;
    ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.225f, nullptr, &center);
    ImGuiID bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.3f, nullptr, &center);
    const ImGuiID left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.19f, nullptr, &center);
    for (const char* name : {"Viewport", "Script", "Render Graph"}) ImGui::DockBuilderDockWindow(name, center);
    ImGui::DockBuilderDockWindow("Hierarchy", left);
    for (const char* name : {"Inspector", "Model", "Material", "Terrain", "Environment", "Render Settings", "Input"}) ImGui::DockBuilderDockWindow(name, right);
    for (const char* name : {"Assets", "Console", "Animation", "Nodes", "Script nodes", "Picture layout", "Clips", "Sequencer", "Profiler", "Optimizer", "Sound"}) ImGui::DockBuilderDockWindow(name, bottom);
    ImGui::DockBuilderFinish(dockspace);
}

bool Editor::beginPanel(const char* name, ImGuiWindowFlags flags) {
    bool& open = panels_[name];
    if (!open) return false;
    if (focusPanel_ == name) ImGui::SetNextWindowFocus();
    // A panel that a saved layout does not know yet joins the one it belongs with.
    const bool low = std::string(name) == "Animation" || std::string(name) == "Nodes" || std::string(name) == "Script nodes" || std::string(name) == "Picture layout" || std::string(name) == "Clips" || std::string(name) == "Sequencer" || std::string(name) == "Profiler" || std::string(name) == "Optimizer" || std::string(name) == "Sound";
    if (const ImGuiWindow* beside = ImGui::FindWindowByName(low ? "Assets" : "Inspector"); beside != nullptr && beside->DockId != 0) ImGui::SetNextWindowDockID(beside->DockId, ImGuiCond_FirstUseEver);
    const bool visible = ImGui::Begin(name, &open, flags | ImGuiWindowFlags_NoCollapse);
    if (visible) {
        // With many tabs the one that is asked for can be out of sight.
        if (const ImGuiWindow* w = ImGui::GetCurrentWindow(); focusPanel_ == name && w->DockNode != nullptr && w->DockNode->TabBar != nullptr) {
            if (ImGuiTabItem* tab = ImGui::TabBarFindTabByID(w->DockNode->TabBar, w->TabId)) ImGui::TabBarQueueFocus(w->DockNode->TabBar, tab);
        }
        return true;
    }
    ImGui::End();
    return false;
}

namespace {

bool toolButton(const char* icon, const char* tip, bool active, ImU32 color = 0) {
    if (active) ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(255, 138, 30, 70));
    else ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, color != 0 ? color : (active ? kAccent : ImGui::GetColorU32(ImGuiCol_Text)));
    ImGui::PushID(tip);
    const bool pressed = ImGui::Button(icon, ImVec2(32, 28));
    ImGui::PopID();
    ImGui::PopStyleColor(2);
    ImGui::SetItemTooltip("%s", tip);
    return pressed;
}

}  // namespace

void Editor::drawToolbar() {
    const ImGuiViewport* v = ImGui::GetMainViewport();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 4));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(3, 4));
    if (ImGui::BeginViewportSideBar("##toolbar", nullptr, ImGuiDir_Up, 36, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar)) {
        if (toolButton(ICON_FA_FLOPPY_DISK, "Save scene (Ctrl+S)", false)) runAction("Save scene");
        ImGui::SameLine();
        if (toolButton(ICON_FA_ROTATE_LEFT, "Undo (Ctrl+Z)", false, undo_.empty() ? ImGui::GetColorU32(ImGuiCol_TextDisabled) : 0)) runAction("Undo");
        ImGui::SameLine();
        if (toolButton(ICON_FA_ROTATE_RIGHT, "Redo (Ctrl+Shift+Z)", false, redo_.empty() ? ImGui::GetColorU32(ImGuiCol_TextDisabled) : 0)) runAction("Redo");
        ImGui::SameLine(0, 18);
        const std::pair<const char*, const char*> tools[] = {{ICON_FA_ARROW_POINTER, "Select (Q)"}, {ICON_FA_UP_DOWN_LEFT_RIGHT, "Move (W)"}, {ICON_FA_ROTATE, "Rotate (E)"}, {ICON_FA_UP_RIGHT_AND_DOWN_LEFT_FROM_CENTER, "Scale (R)"}};
        for (int i = 0; i < 4; ++i) {
            if (toolButton(tools[i].first, tools[i].second, gizmo_ == i)) gizmo_ = i;
            ImGui::SameLine();
        }
        ImGui::SameLine(0, 18);
        if (toolButton(localSpace_ ? ICON_FA_CUBE : ICON_FA_GLOBE, localSpace_ ? "Local axes (X)" : "World axes (X)", false)) localSpace_ = !localSpace_;
        ImGui::SameLine();
        if (toolButton(ICON_FA_MAGNET, "Snapping, or hold Ctrl. Right click for step sizes", snap_)) snap_ = !snap_;
        if (ImGui::BeginPopupContextItem("snap")) {
            ImGui::SetNextItemWidth(110);
            ImGui::DragFloat("Move", &snapMove_, 0.05f, 0.01f, 100, "%.2f m");
            ImGui::SetNextItemWidth(110);
            ImGui::DragFloat("Rotate", &snapAngle_, 0.5f, 0.5f, 180, "%.1f deg");
            ImGui::SetNextItemWidth(110);
            ImGui::DragFloat("Scale", &snapScale_, 0.01f, 0.01f, 10, "%.2f");
            ImGui::EndPopup();
        }

        ImGui::SameLine(v->WorkSize.x * 0.5f - 66);
        const ImU32 green = IM_COL32(110, 214, 120, 255);
        const ImU32 red = IM_COL32(255, 92, 78, 255);
        if (toolButton(playing() ? ICON_FA_STOP : ICON_FA_PLAY, playing() ? "Stop (Ctrl+P)" : "Play (Ctrl+P)", playing(), playing() ? red : green)) playing() ? stop() : play();
        ImGui::SameLine();
        ImGui::BeginDisabled(!playing());
        if (toolButton(ICON_FA_PAUSE, "Pause (Ctrl+Shift+P)", world_.paused)) runAction("Pause");
        ImGui::SameLine();
        if (toolButton(ICON_FA_FORWARD_STEP, "Step one tick (F10)", false)) runAction("Step one tick");
        ImGui::SameLine();
        if (toolButton(ICON_FA_EJECT, "Free camera (F8)", ejected_)) runAction("Free camera while playing");
        ImGui::EndDisabled();

        ImGui::SameLine(v->WorkSize.x - 260);
        ImGui::SetNextItemWidth(178);
        int mode = static_cast<int>(app_.renderer.settings.view);
        if (ImGui::Combo("##view", &mode, kDebugViewNames, static_cast<int>(DebugView::Count))) app_.renderer.settings.view = static_cast<DebugView>(mode);
        ImGui::SetItemTooltip("Debug view");
        ImGui::SameLine(0, 8);
        if (toolButton(ICON_FA_MAGNIFYING_GLASS, "Command palette (Ctrl+K)", false)) runAction("Command palette");
        ImGui::End();
    }
    ImGui::PopStyleVar(4);
}

void Editor::drawStatusBar(float height) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 3));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    if (ImGui::BeginViewportSideBar("##status", nullptr, ImGuiDir_Down, height, ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar)) {
        const ImVec2 p = ImGui::GetWindowPos();
        const ImVec2 s = ImGui::GetWindowSize();
        if (playing()) ImGui::GetWindowDrawList()->AddRectFilled(p, ImVec2(p.x + s.x, p.y + 2), kAccent);
        const std::vector<LogEntry> log = Log::snapshot();
        if (playing()) ImGui::TextColored(ImColor(kAccent), ICON_FA_PLAY " Playing, tick %llu%s", static_cast<unsigned long long>(world_.ticks), world_.paused ? " (paused)" : "");
        else if (!log.empty()) ImGui::TextColored(log.back().level == LogLevel::Error ? ImVec4(1, 0.45f, 0.38f, 1) : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), "%s", log.back().text.substr(0, 160).c_str());
        else ImGui::TextDisabled("Ready");
        const RenderStats& r = app_.renderer.stats();
        char text[640];
        char importing[48] = "";
        if (const int busy = world_.assets.loading(); busy > 0) std::snprintf(importing, sizeof importing, "Importing %d pictures    ", busy);
        std::snprintf(text, sizeof(text), "%s%zu entities    %.0f fps    GPU %.2f ms    %.0f MB    %s", importing, world_.scene.entityCount(), static_cast<double>(ImGui::GetIO().Framerate), r.gpuMs, static_cast<double>(r.gpuMemory) / 1048576.0,
                      app_.context.properties.deviceName);
        ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::CalcTextSize(text).x - 12);
        ImGui::TextDisabled("%s", text);
        ImGui::End();
    }
    ImGui::PopStyleVar(3);
}

void Editor::drawChrome() {
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8, 6));
    const bool bar = ImGui::BeginMainMenuBar();
    ImGui::PopStyleVar();
    if (bar) {
        ImGui::TextColored(ImColor(kAccent), ICON_FA_LEMON);
        ImGui::SameLine(0, 10);
        for (const char* menu : {"File", "Edit", "Create", "Model", "Game", "View", "Window", "Help"}) {
            if (!ImGui::BeginMenu(menu)) continue;
            const std::string sub = std::string(menu) + "/";
            std::string openSub;
            bool subVisible = false;
            for (std::size_t i = 0; i < actions_.size(); ++i) {
                const Action a = actions_[i];  // Copy: running one may rebuild things.
                const bool nested = a.menu.rfind(sub, 0) == 0;
                if (a.menu != menu && !nested) continue;
                if (nested && openSub != a.menu) {
                    if (subVisible) ImGui::EndMenu();
                    openSub = a.menu;
                    subVisible = ImGui::BeginMenu(a.menu.substr(sub.size()).c_str());
                } else if (!nested && !openSub.empty()) {
                    if (subVisible) ImGui::EndMenu();
                    subVisible = false;
                    openSub.clear();
                }
                if (nested && !subVisible) continue;
                if (a.separator) ImGui::Separator();
                const char* key = a.shortcut != 0 ? ImGui::GetKeyChordName(a.shortcut) : nullptr;
                if (ImGui::MenuItemEx(a.name.c_str(), a.icon, key, a.checked && a.checked(), !a.enabled || a.enabled())) perform(a);
            }
            if (subVisible) ImGui::EndMenu();
            ImGui::EndMenu();
        }
        const std::string title = project_.name + "   /   " + (scenePath_.empty() ? "untitled" : scenePath_) + (undo_.size() != savedAt_ ? " *" : "");
        ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::CalcTextSize(title.c_str()).x - 14);
        ImGui::TextDisabled("%s", title.c_str());
        ImGui::EndMainMenuBar();
    }
    drawToolbar();
    drawStatusBar(25);
    const ImGuiID dockspace = ImGui::DockSpaceOverViewport(ImGui::GetID("OrangeDock"), ImGui::GetMainViewport());
    if (layoutReset_) {
        defaultLayout(dockspace);
        layoutReset_ = false;
        layoutFrames_ = 0;
    }
    if (layoutFrames_ == 2) layoutReady_ = true;
    if (++layoutFrames_ == 2 && focusPanel_.empty()) {  // Front tabs, once every window exists.
        for (const char* name : {"Inspector", "Assets", "Viewport"}) ImGui::SetWindowFocus(name);
    }
}

// What is selected, or everything.
bool Editor::saveModel(const std::string& file, std::string& trouble) {
    GltfReport report;
    trouble = writeGltf(world_.scene, world_.assets, selection_.empty() ? world_.scene.roots() : selection_, world_.assets.resolve(file), &report);
    if (!trouble.empty()) return false;
    ORANGE_INFO("Saved %s: %d objects, %d meshes, %zu triangles, %d materials, %d pictures, %d clips, %.1f MB", file.c_str(), report.objects, report.meshes, report.triangles, report.materials, report.pictures, report.clips, static_cast<double>(report.bytes) / 1048576);
    for (const std::string& note : report.notes) ORANGE_WARN("%s: %s", file.c_str(), note.c_str());
    return true;
}

void Editor::drawDialogs() {
    if (dialog_ == Dialog::None) return;
    static const char* const titles[] = {"", "Open scene", "Save scene as", "Open project", "Unsaved changes", "Unsaved work was found", "Export game", "Save as model", "Rename", "Move to trash", "Orange Engine"};
    const char* title = titles[static_cast<int>(dialog_)];
    if (dialogOpening_) {
        ImGui::OpenPopup(title);
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(460, 0), ImVec2(900, 640));
    bool open = true;
    if (!ImGui::BeginPopupModal(title, &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        dialog_ = Dialog::None;
        dialogOpening_ = false;
        return;
    }
    const auto close = [&] {
        ImGui::CloseCurrentPopup();
        dialog_ = Dialog::None;
    };
    const auto accept = [&](const char* label) {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(200, 100, 16, 255));
        const bool yes = ImGui::Button(label, ImVec2(150, 0));
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) close();
        return yes;
    };
    const auto field = [&](const char* label, std::string& text) {
        ImGui::TextUnformatted(label);
        ImGui::SetNextItemWidth(520);
        if (dialogOpening_) ImGui::SetKeyboardFocusHere();
        return ImGui::InputText((std::string("##") + label).c_str(), &text, ImGuiInputTextFlags_EnterReturnsTrue);
    };
    const Dialog current = dialog_;
    switch (current) {
        case Dialog::OpenScene: {
            std::error_code ec;
            if (ImGui::BeginChild("list", ImVec2(520, 300), ImGuiChildFlags_Borders)) {
                for (fs::recursive_directory_iterator it(project_.root, fs::directory_options::skip_permission_denied, ec), end; it != end; it.increment(ec)) {
                    if (ec) break;
                    const std::string file = it->path().filename().string();
                    if (it->is_directory(ec) && (file == "build" || file[0] == '.')) {
                        it.disable_recursion_pending();
                        continue;
                    }
                    if (assetType(it->path()) != AssetType::Scene) continue;
                    const std::string name = it->path().lexically_relative(project_.root).generic_string();
                    if (ImGui::Selectable((std::string(ICON_FA_FILM "  ") + name).c_str(), name == scenePath_)) {
                        openScene(name);
                        close();
                        break;
                    }
                }
            }
            ImGui::EndChild();
            if (ImGui::Button("Cancel", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) close();
            break;
        }
        case Dialog::SaveAs: {
            const bool enter = field("Path inside the project", dialogText_);
            if (accept("Save") || enter) {
                if (assetType(dialogText_) != AssetType::Scene) dialogText_ += ".scene";
                if (dialogText_.find("..") != std::string::npos || fs::path(dialogText_).is_absolute()) {
                    dialogMessage_ = "Choose a path inside the project.";
                } else if (dialogText_ != scenePath_ && dialogMessage_ != dialogText_ && fs::exists(world_.assets.resolve(dialogText_))) {
                    dialogMessage_ = dialogText_;  // Second press confirms.
                } else if (saveScene(dialogText_)) {
                    close();
                    if (afterGuard_) std::exchange(afterGuard_, {})();
                }
            }
            if (dialogMessage_ == dialogText_ && !dialogMessage_.empty()) ImGui::TextColored(ImColor(kAccent), "That file exists. Press Save again to replace it.");
            else if (!dialogMessage_.empty()) ImGui::TextColored(ImColor(kAccent), "%s", dialogMessage_.c_str());
            break;
        }
        case Dialog::OpenProject: {
            const bool enter = field("Folder that holds project.json", dialogText_);
            for (const std::string& r : std::vector<std::string>(recent_)) {
                if (ImGui::Selectable((std::string(ICON_FA_CLOCK_ROTATE_LEFT "  ") + r).c_str())) dialogText_ = r;
            }
            if (accept("Open") || enter) {
                if (openProject(dialogText_)) close();
                else dialogMessage_ = "No project there.";
            }
            if (!dialogMessage_.empty()) ImGui::TextColored(ImColor(kAccent), "%s", dialogMessage_.c_str());
            break;
        }
        case Dialog::Unsaved: {
            ImGui::Text("%s has unsaved changes.", undo_.size() == savedAt_ ? flow_.path.c_str() : (scenePath_.empty() ? "This scene" : scenePath_.c_str()));
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(200, 100, 16, 255));
            const bool save = ImGui::Button("Save", ImVec2(120, 0));
            ImGui::PopStyleColor();
            ImGui::SameLine();
            const bool discard = ImGui::Button("Discard changes", ImVec2(150, 0));
            ImGui::SameLine();
            if (ImGui::Button("Cancel", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                afterGuard_ = {};
                app_.closeRequested = false;
                close();
            }
            if (save && scenePath_.empty()) {
                close();
                dialog_ = Dialog::SaveAs;
                dialogText_ = "scenes/untitled.scene";
                dialogMessage_.clear();
                ImGui::EndPopup();
                dialogOpening_ = true;
                return;
            }
            if ((save && saveScene(scenePath_)) || discard) {
                close();
                savedAt_ = undo_.size();
                if (afterGuard_) std::exchange(afterGuard_, {})();
            }
            break;
        }
        case Dialog::Recover: {
            ImGui::TextUnformatted("The editor was closed before everything was saved. This was kept:");
            ImGui::Spacing();
            ImGui::TextUnformatted(keptTitle().c_str());
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(200, 100, 16, 255));
            const bool restore = ImGui::Button("Restore", ImVec2(120, 0));
            ImGui::PopStyleColor();
            ImGui::SameLine();
            const bool drop = ImGui::Button("Throw away", ImVec2(150, 0));
            ImGui::TextDisabled("%s", "Restoring does not change the saved scene until you save.");
            if (restore) deferred_.push_back([this] { restoreWork(); });
            if (drop) forgetWork();
            if (restore || drop) close();
            break;
        }
        case Dialog::Export: {
            ImGui::TextUnformatted("Creates a folder with the player, shaders and this project.");
            ImGui::TextDisabled("%s", (project_.root / "build").string().c_str());
            ImGui::TextDisabled("Start scene: %s", project_.startScene.c_str());
            ImGui::Spacing();
            ImGui::TextUnformatted("Relay for playing over the internet");
            ImGui::SetNextItemWidth(-1);
            ImGui::InputTextWithHint("##relay", "none, or the address of a server that runs orange_relay", &project_.relay);
            if (ImGui::IsItemDeactivatedAfterEdit()) project_.save();
            ImGui::Spacing();
            const std::vector<fs::path> others = otherSystems();
            for (const fs::path& o : others) {
                bool also = exportFor_.count(o.string()) != 0;
                if (ImGui::Checkbox(("Also with " + o.filename().string()).c_str(), &also)) {
                    if (also) exportFor_.insert(o.string());
                    else exportFor_.erase(o.string());
                }
            }
            if (others.empty()) ImGui::TextDisabled("%s", "For other systems too: unpack their Orange into the folder \"systems\" beside this editor.");
            ImGui::Spacing();
            if (accept("Export")) {
                bool good = exportGame(dialogMessage_);
                for (const fs::path& o : others) {
                    std::string also;
                    if (!good || exportFor_.count(o.string()) == 0) continue;
                    good = exportGame(also, o);
                    dialogMessage_ += "\n" + also;
                }
            }
            if (!dialogMessage_.empty()) ImGui::TextWrapped("%s", dialogMessage_.c_str());
            break;
        }
        case Dialog::SaveModel: {
            ImGui::TextUnformatted(selection_.empty() ? "Everything in the scene, for Blender and other programs." : "What is selected and everything below it, for Blender and other programs.");
            const bool enter = field("File, inside the project or with its full path", dialogText_);
            if (accept("Save") || enter) {
                if (fs::path(dialogText_).extension() != ".glb") dialogText_ += ".glb";
                if (dialogMessage_ != dialogText_ && fs::exists(world_.assets.resolve(dialogText_))) dialogMessage_ = dialogText_;  // Second press confirms.
                else if (saveModel(dialogText_, dialogMessage_)) close();
            }
            if (dialogMessage_ == dialogText_ && !dialogMessage_.empty()) ImGui::TextColored(ImColor(kAccent), "That file exists. Press Save again to replace it.");
            else if (!dialogMessage_.empty()) ImGui::TextColored(ImColor(kAccent), "%s", dialogMessage_.c_str());
            break;
        }
        case Dialog::Rename: {
            const bool enter = field("New name", dialogText_);
            if (accept("Rename") || enter) {
                const std::string to = (fs::path(selectedAsset_).parent_path() / dialogText_).generic_string();
                if (dialogText_.empty() || dialogText_.find('/') != std::string::npos) dialogMessage_ = "That name is taken or not valid.";
                else if (renameAsset(selectedAsset_, to, dialogMessage_)) close();
            }
            ImGui::TextDisabled("Scenes, prefabs and materials that use it are updated.");
            if (!dialogMessage_.empty()) ImGui::TextColored(ImColor(kAccent), "%s", dialogMessage_.c_str());
            break;
        }
        case Dialog::Trash: {
            ImGui::Text("Move %s to the project's .trash folder?", selectedAsset_.c_str());
            if (accept("Move to trash")) {
                std::error_code ec;
                const fs::path trash = project_.root / ".trash";
                fs::create_directories(trash, ec);
                const fs::path from = project_.root / selectedAsset_;
                fs::rename(from, trash / uniqueName(trash, from.stem().string(), from.extension().string()), ec);
                if (ec) ORANGE_ERROR("Cannot move %s: %s", selectedAsset_.c_str(), ec.message().c_str());
                selectedAsset_.clear();
                close();
            }
            break;
        }
        case Dialog::About: {
            ImGui::PushFont(nullptr, 24);
            ImGui::TextColored(ImColor(kAccent), ICON_FA_LEMON "  Orange Engine 3.0");
            ImGui::PopFont();
            ImGui::TextDisabled("Every millisecond measured.");
            ImGui::Separator();
            if (ImGui::BeginTable("keys", 2, ImGuiTableFlags_SizingFixedFit)) {
                const std::pair<const char*, const char*> keys[] = {{"Right mouse + WASD, Q, E", "Fly. Wheel changes speed, Shift is faster"},
                                                                    {"Middle mouse", "Pan"},
                                                                    {"Alt + left mouse", "Orbit around the selection"},
                                                                    {"Wheel", "Move closer or away"},
                                                                    {"Click, Shift+click", "Select, add to selection"},
                                                                    {"Escape while playing", "Release the mouse"}};
                for (const auto& [key, what] : keys) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextColored(ImColor(kAccent), "%s", key);
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(what);
                }
                for (const Action& a : actions_) {
                    if (a.shortcut == 0) continue;
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextColored(ImColor(kAccent), "%s", ImGui::GetKeyChordName(a.shortcut));
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(a.name.c_str());
                }
                ImGui::EndTable();
            }
            if (ImGui::Button("Close", ImVec2(100, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) close();
            break;
        }
        case Dialog::None:
            break;
    }
    if (dialog_ == current) dialogOpening_ = false;
    ImGui::EndPopup();
    if (!open && dialog_ == current) {
        if (current == Dialog::Unsaved) app_.closeRequested = false;
        afterGuard_ = {};
        dialog_ = Dialog::None;
    }
}

void Editor::drawPalette() {
    if (!paletteOpen_) return;
    const ImGuiViewport* v = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(v->GetCenter().x, v->WorkPos.y + 90), ImGuiCond_Always, ImVec2(0.5f, 0));
    ImGui::SetNextWindowSize(ImVec2(560, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12, 12));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetStyleColorVec4(ImGuiCol_PopupBg));
    if (paletteFocus_) ImGui::SetNextWindowFocus();
    ImGui::Begin("##palette", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize);
    if (paletteFocus_) ImGui::SetKeyboardFocusHere();
    const bool focused = ImGui::IsWindowFocused() || paletteFocus_;
    paletteFocus_ = false;
    ImGui::SetNextItemWidth(-1);
    if (ImGui::InputTextWithHint("##search", "Type a command", &paletteText_)) paletteIndex_ = 0;
    std::vector<std::size_t> hits;
    const auto lower = [](std::string s) {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    };
    const std::string needle = lower(paletteText_);
    for (std::size_t i = 0; i < actions_.size(); ++i) {
        const std::string hay = lower(actions_[i].menu + " " + actions_[i].name);
        std::size_t at = 0;
        bool match = true;
        for (std::size_t p = 0; p < needle.size() && match;) {  // Every word has to appear.
            const std::size_t end = std::min(needle.find(' ', p), needle.size());
            at = hay.find(needle.substr(p, end - p));
            match = at != std::string::npos;
            p = end + 1;
        }
        if (match) hits.push_back(i);
    }
    const int count = static_cast<int>(hits.size());
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) ++paletteIndex_;
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) --paletteIndex_;
    paletteIndex_ = count > 0 ? (paletteIndex_ + count) % count : 0;
    int run = ImGui::IsKeyPressed(ImGuiKey_Enter) && count > 0 ? static_cast<int>(hits[static_cast<std::size_t>(paletteIndex_)]) : -1;
    if (ImGui::BeginChild("results", ImVec2(0, std::min(count, 11) * ImGui::GetTextLineHeightWithSpacing() + 4))) {
        for (int i = 0; i < count; ++i) {
            const Action& a = actions_[hits[static_cast<std::size_t>(i)]];
            const bool enabled = !a.enabled || a.enabled();
            ImGui::BeginDisabled(!enabled);
            ImGui::PushID(i);
            if (ImGui::Selectable("##row", i == paletteIndex_)) run = static_cast<int>(hits[static_cast<std::size_t>(i)]);
            if (i == paletteIndex_ && !ImGui::IsItemVisible()) ImGui::SetScrollHereY();
            ImGui::SameLine(6);
            ImGui::TextUnformatted(a.icon);
            ImGui::SameLine(32);
            ImGui::TextUnformatted(a.name.c_str());
            const std::string detail = a.shortcut != 0 ? ImGui::GetKeyChordName(a.shortcut) : a.menu;
            ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(detail.c_str()).x - 6);
            ImGui::TextDisabled("%s", detail.c_str());
            ImGui::PopID();
            ImGui::EndDisabled();
        }
    }
    ImGui::EndChild();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape) || !(focused || ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))) paletteOpen_ = false;
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (run >= 0) {
        paletteOpen_ = false;
        const Action a = actions_[static_cast<std::size_t>(run)];
        if (!a.enabled || a.enabled()) perform(a);
    }
}

RenderView Editor::frame(float dt) {
    std::erase_if(games_, [](int id) { return programs::ended(id); });
    if (std::exchange(world_.wish, {}).what != World::Wish::Nothing) {
        world_.sessionTrouble = "the editor plays alone, use Play Together";
        ORANGE_WARN("Game.host and Game.join do nothing in the editor. Play Together starts the game in windows of its own");
    }
    if (world_.quitRequested && playing()) stop();
    std::erase_if(selection_, [&](Entity e) { return !world_.scene.valid(e); });
    pollTimer_ += dt;
    if (pollTimer_ > 0.5f) {
        pollTimer_ = 0;
        pollBlends();
        world_.assets.pollChanges(!playing());
        if (playing()) {
            if (world_.scripts.reloadChanged() > 0) {
                tape_.forget();  // The moments that were kept still know the old scripts.
                if (world_.paused && rerunOnChange_ && tape_.position() > 0) seek(seekTarget_ >= 0 ? seekTarget_ : tape_.position(), true);
            }
        }
        else if (world_.prefabsChanged()) refreshPrefabs();
        pollShaders();
    }
    recordHistory();
    updateMeasuring();
    updatePose();
    handleShortcuts();
    drawChrome();
    drawHierarchy();
    drawInspector();
    drawEnvironment();
    drawMaterialEditor();
    drawAnimation();
    drawNodes();
    drawFlow();
    drawPictureLayout();
    drawClips(dt);
    holdPose();
    drawSequencer(dt);
    drawTerrain();
    drawModel();
    drawAssets();
    drawScriptEditor();
    drawConsole();
    drawProfiler();
    drawSound();
    drawRenderGraph();
    drawOptimizer();
    drawRenderSettings();
    drawInput();
    drawViewport(dt);
    drawDialogs();
    drawPalette();
    drawHub();
    if (layoutFrames_ > 2) focusPanel_.clear();
    for (const auto& run : std::exchange(deferred_, {})) run();
    absorbPose();
    updateEdit();
    updateSeek();
    keepWork();
    if (kept_ != nullptr && dialog_ == Dialog::None && !hub_ && deferred_.empty() && layoutFrames_ > 2) {
        dialog_ = Dialog::Recover;
        dialogOpening_ = true;
    }

    world_.aspect = viewportSize_.x / viewportSize_.y;
    world_.frame(dt);
    if (playing() && !gameFocused_) world_.input.reset();
    app_.setMouseLocked(flying_ || (playing() && gameFocused_ && !world_.paused && world_.input.wantMouseLock));
    std::erase_if(selection_, [&](Entity e) { return !world_.scene.valid(e); });
    buildLines();
    drawNavigation();

    RenderView view;
    const bool gameView = playing() && !ejected_;
    if (!gameView || !world_.activeCamera(view.camera)) view.camera = editorView();
    view.grid = gridVisible && !gameView;
    view.selection = gameView && gameFocused_ ? nullptr : &selection_;
    view.lines = &world_.debugLines;
    view.editorLines = gameView && gameFocused_ ? nullptr : &lines_;
    return view;
}

}  // namespace orange
