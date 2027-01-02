#include <chrono>
#include <thread>

#include <SDL2/SDL.h>
#include <cstdio>
#include <fstream>
#include <random>

#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>
#include <stb_image.h>
#include <stb_image_write.h>

#include "editor/Editor.h"
#include "engine/core/Programs.h"
#include "engine/core/Log.h"

namespace fs = std::filesystem;

namespace orange {

namespace {

// Switches one of the reflected options, or all of them.
struct Flipper {
    int which = -1;
    int at = 0;
    void field(const char*, bool& v, const FieldInfo& = {}) {
        if (which < 0 || which == at) v = !v;
        ++at;
    }
    template <class T>
    void field(const char*, T&, const FieldInfo& = {}) {}
};

}  // namespace

// Drives the real editor through typical sessions and compares scene contents after every step.
int Editor::selfTest() {
    int failures = 0;
    int checks = 0;
    const auto check = [&](bool ok, const char* what) {
        ++checks;
        if (ok) return;
        ++failures;
        std::printf("FAILED: %s\n", what);
    };
    const auto frames = [&](int n) {
        for (int i = 0; i < n; ++i) {
            app_.runFrame({}, [&](float dt) {
                ImGuizmo::BeginFrame();
                return frame(dt);
            });
        }
    };
    Scene& s = world_.scene;
    const fs::path root = fs::temp_directory_path() / ("orange_selftest_" + std::to_string(s.newUuid()));
    check(createProject(root, "Self Test"), "create a project");
    frames(4);
    check(scenePath_ == "scenes/main.scene" && s.entityCount() == 3, "a new project opens its start scene");

    // Every edit must be undone and redone exactly.
    std::vector<Json> states{s.save()};
    const auto step = [&](const char* what, const std::function<void()>& edit) {
        edit();
        frames(2);
        check(s.save() != states.back(), what);
        check(undo_.size() == states.size(), what);
        states.push_back(s.save());
    };
    step("create a cube", [&] { runAction("Cube"); });
    const std::uint64_t cube = s.info(primary()).uuid;
    step("create a sphere", [&] { runAction("Sphere"); });
    const std::uint64_t sphere = s.info(primary()).uuid;
    step("reparent", [&] { reparent(s.findUuid(sphere), s.findUuid(cube), -1); });
    step("duplicate a subtree", [&] {
        select(s.findUuid(cube));
        runAction("Duplicate");
    });
    step("edit a transform", [&] {
        beginEdit("Transform");
        s.transform(primary()).position = Vec3{4, 2, -3};
        s.markDirty(primary());
    });
    step("edit a component", [&] {
        beginEdit("Edit MeshRenderer");
        s.get<MeshRenderer>(primary())->mesh = "builtin:torus";
        s.pool<MeshRenderer>().touch();
    });
    step("group", [&] {
        selection_ = {s.findUuid(cube), s.find("Floor")};
        runAction("Group");
    });
    step("copy and paste", [&] {
        select(s.findUuid(cube));
        runAction("Copy");
        runAction("Paste");
    });
    step("delete a parent with children", [&] {
        select(s.findUuid(cube));
        runAction("Delete");
    });
    step("reorder", [&] { reparent(s.find("Main Camera"), kNoEntity, 0); });
    step("change the environment", [&] {
        beginEnvironmentEdit();
        s.environment.exposure = 2;
    });
    for (std::size_t i = states.size() - 1; i > 0; --i) {
        runAction("Undo");
        frames(1);
        check(s.save() == states[i - 1], ("undo restores the state before step " + std::to_string(i)).c_str());
    }
    check(undo_.empty(), "the undo list is empty at the start");
    for (std::size_t i = 1; i < states.size(); ++i) {
        runAction("Redo");
        frames(1);
        check(s.save() == states[i], ("redo repeats step " + std::to_string(i)).c_str());
    }

    // Saving and loading.
    const Json before = s.save();
    check(saveScene("scenes/main.scene"), "save");
    check(undo_.size() == savedAt_, "a saved scene is not marked as changed");
    newScene();
    check(openScene("scenes/main.scene") && s.save() == before, "loading gives back what was saved");

    // Play mode must not leak into the scene.
    std::ofstream(root / "scripts" / "move.lua") << "local M = {properties = {speed = 3}}\nfunction M:update(dt) self.entity.position = self.entity.position + vec3(0, self.speed * dt, 0) end\nreturn M\n";
    step("add a script", [&] {
        states.assign(1, s.save());
        undo_.clear();
        select(s.find("Sun"));
        const Snapshot old = capture({primary()});
        s.add<Script>(primary()).file = "scripts/move.lua";
        record("Add Script", old, {});
    });
    const Json edited = s.save();
    const float height = s.transform(s.find("Sun")).position.y;
    runAction("Play / stop");
    frames(30);
    check(playing(), "play mode starts");
    check(s.transform(s.find("Sun")).position.y > height + 1, "scripts run in play mode");
    check(world_.scripts.evaluate("1 + 1") == "2", "the console evaluates Lua");
    runAction("Pause");
    const std::uint64_t ticks = world_.ticks;
    frames(5);
    check(world_.ticks == ticks, "pausing stops the simulation");
    runAction("Step one tick");
    check(world_.ticks == ticks + 1, "stepping advances one tick");
    deleteSelection();
    frames(2);
    runAction("Play / stop");
    frames(2);
    check(!playing() && s.save() == edited, "stopping restores the scene exactly");

    // Going back in time, and changing a script while standing there.
    const auto settle = [&] {
        for (int i = 0; i < 200 && seekTarget_ >= 0; ++i) frames(1);
    };
    const auto high = [&] { return s.transform(s.find("Sun")).position.y; };
    runAction("Play / stop");
    frames(40);
    runAction("Pause");
    frames(2);
    select(s.find("Sun"));
    const auto end = static_cast<std::int64_t>(tape_.position());
    const float endHeight = high();
    check(end > 20 && tape_.mode() == Tape::Record && (tape_.markCount() == 1 || !ScriptMemory::pooled), "a play session is recorded");
    seek(end / 2);
    settle();
    const float halfHeight = high();
    check(tape_.position() == static_cast<std::uint32_t>(end / 2) && halfHeight < endHeight && halfHeight > height, "the session goes back");
    check(selection_.size() == 1 && primary() == s.find("Sun"), "the selection survives going back");
    runAction("One tick back");
    settle();
    check(tape_.position() == static_cast<std::uint32_t>(end / 2) - 1 && high() < halfHeight, "one tick back");
    seek(end);
    settle();
    check(high() == endHeight && tape_.differs() < 0, "the same moment again is exactly the same");
    std::string script;
    {
        std::ifstream in(root / "scripts" / "move.lua");
        script.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    // From now on the sun rises faster, also in the past.
    std::ofstream(root / "scripts" / "move.lua") << "local M = {properties = {speed = 3}}\nfunction M:update(dt) self.entity.position = self.entity.position + vec3(0, 1, 0) end\nreturn M\n";
    pollTimer_ = 1;
    frames(2);
    settle();
    check(tape_.position() == static_cast<std::uint32_t>(end) && high() > endHeight + 10, "a changed script runs the session again");
    std::ofstream(root / "scripts" / "move.lua") << script;
    fs::last_write_time(root / "scripts" / "move.lua", fs::last_write_time(root / "scripts" / "move.lua") + std::chrono::seconds(2));
    pollTimer_ = 1;
    frames(2);
    settle();
    check(high() == endHeight, "and again with the old script");
    const std::string recording = saveRecording();
    check(fs::exists(recording), "save the session");
    seek(end / 2);
    settle();
    runAction("Take over from here");
    frames(3);
    check(tape_.mode() == Tape::Record && tape_.length() < static_cast<std::uint32_t>(end) && tape_.length() > static_cast<std::uint32_t>(end / 2), "take over in the middle");
    runAction("Play / stop");
    frames(2);
    check(!playing() && s.save() == edited, "stopping after going back restores the scene");
    check(openRecording(recording) && playing() && tape_.length() == static_cast<std::uint32_t>(end), "open a recording");
    seek(end);
    settle();
    check(high() == endHeight, "a recording ends where the session ended");
    runAction("Play / stop");
    frames(2);
    check(s.save() == edited, "closing a recording restores the scene");
    fs::remove_all(root / "recordings");

    // Prefabs, picking, export.
    select(s.find("Floor"));
    runAction("Save selection as prefab");
    check(fs::exists(root / "prefabs" / "floor.prefab"), "save a prefab");
    const std::size_t count = s.entityCount();
    const Vec3 at{0, 3, 0};
    instantiateAsset("prefabs/floor.prefab", &at);
    check(s.entityCount() == count + 1, "instantiate a prefab");

    // Animation graphs. Edits are live, undoable and followed by the scene.
    {
        check(createGraph("models/hero.anim", "") == "models/hero.anim" && openGraph("models/hero.anim"), "create an animation graph");
        select(kNoEntity);
        runAction("Cube");
        s.add<Animator>(primary()).graph = "models/hero.anim";
        idleSnapshot_ = capture({primary()});
        const std::uint64_t hero = s.info(primary()).uuid;
        showPanel("Animation");
        frames(3);
        const Json untouched = graph_.write();
        graph_.parameters.push_back({"speed", 0, false});
        graph_.layers[0].states.push_back(AnimGraph::State{"Run", {}, "speed", 1, "", true, {}, 300, 60, -1, -1});
        graph_.layers[0].transitions.push_back(AnimGraph::Transition{"Idle", "Run", {{"speed", AnimGraph::Condition::Above, 1, -1}}, 0.2f, -1, false, -1, -1});
        graphEdited();
        graphState_ = 1;
        frames(2);
        graphState_ = -1;
        graphTransition_ = 0;
        frames(2);
        check(graphProblems_.empty() && world_.assets.animGraph("models/hero.anim")->layers[0].states.size() == 2, "graph edits are live");
        graphState_ = 1;
        graphDelete();
        check(graph_.layers[0].states.size() == 1 && graph_.layers[0].transitions.empty(), "deleting a state takes its transitions along");
        graphFocused_ = true;
        graphShortcut("Undo");
        graphFocused_ = true;
        check(graph_.layers[0].transitions.size() == 1 && graph_.layers[0].transitions[0].conditions.size() == 1, "undo in the graph");
        graphShortcut("Undo");
        check(graph_.write() == untouched, "undo in the graph twice");
        graphStep(graphRedo_, graphUndo_);
        frames(2);
        std::string message;
        check(saveGraph() && renameAsset("models/hero.anim", "models/heroine.anim", message), "save and rename a graph");
        check(s.get<Animator>(s.findUuid(hero))->graph == "models/heroine.anim" && graphName_ == "models/heroine.anim" && graph_.layers[0].states.size() == 2, "the rename is followed");
        panels_["Animation"] = false;
        select(s.findUuid(hero));
        runAction("Delete");
    }

    // Terrain: generate, sculpt, paint, undo, save, throw away.
    {
        const Json start = s.save();
        const std::size_t steps = undo_.size();
        const EditorCamera eye = camera;
        showPanel("Terrain");
        TerrainRecipe recipe;
        const Entity land = createTerrain(256, 1, &recipe);
        frames(3);
        TerrainAsset* t = editedTerrain(nullptr);
        check(t != nullptr && t->meshes.size() == 16 && s.transform(land).children.size() == 16, "create a terrain");
        if (t != nullptr) {
            const std::uint64_t landId = s.info(land).uuid;
            const std::string file = t->name;
            const std::vector<float> first = t->heights;
            const std::vector<std::uint32_t> painted = t->weights;
            const float was = t->height(5, 5);
            brush_.radius = 12;
            sculpting_ = false;  // Or the viewport ends the stroke, as no button is down.
            const auto begin = std::chrono::steady_clock::now();
            beginStroke(*t);
            for (int i = 0; i < 20; ++i) {
                brushAt(*t, land, Vec3{5, 0, 5}, TerrainBrush::Raise, 0.05f);
                frames(1);
            }
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() / 20;
            endStroke(*t, "Sculpt");
            std::printf("sculpting: %.1f ms per frame\n", ms);
            check(t->height(5, 5) > was + 3 && undo_.back().terrain == file, "sculpt");
            const std::vector<float> raised = t->heights;
            undo();
            frames(1);
            check(t->heights == first, "undo sculpting");
            redo();
            check(t->heights == raised, "redo sculpting");
            brush_.layer = 3;
            beginStroke(*t);
            for (int i = 0; i < 20; ++i) brushAt(*t, land, Vec3{5, 0, 5}, TerrainBrush::Paint, 0.05f);
            endStroke(*t, "Paint");
            check(t->layerAt(5, 5) == 3 && t->heights == raised, "paint a layer");
            undo();
            check(t->weights == painted, "undo painting");
            select(s.findUuid(landId));
            runAction("Delete");
            frames(2);
            check(s.pool<MeshRenderer>().size() == 0 || s.findUuid(landId) == kNoEntity, "delete a terrain");
            for (const Entity e : s.pool<MeshRenderer>().entities()) check(!s.info(e).transient, "no chunk stays behind");
            undo();
            frames(2);
            check(s.valid(s.findUuid(landId)) && s.transform(s.findUuid(landId)).children.size() == 16, "undo deleting a terrain");
            float distance = 0;
            check(pick(Vec3{5, 200, 5}, Vec3{0, -1, 0}, &distance) == s.findUuid(landId) && std::fabs(200 - distance - t->height(5, 5)) < 0.01f, "click on a terrain");
            check(saveScene("scenes/land.scene") && dirtyTerrains_.empty(), "save a terrain");
            // Trees stand on the ground, follow it when it changes, and only the recipe is saved.
            const Entity trees = createScatter("Trees");
            s.transform(trees).position = Vec3{};
            s.get<Scatter>(trees)->layer = Scatter::Any;
            s.get<Scatter>(trees)->maxSlope = 90;
            s.get<Scatter>(trees)->clumps = 0;
            s.markDirty(trees);
            frames(20);
            const std::size_t planted = world_.scatters.planted(trees);
            check(planted > 50 && s.transform(trees).children.size() == planted * 3, "scatter trees");
            const auto floating = [&] {
                int wrong = 0;
                for (const Entity c : s.transform(trees).children) {
                    const Collider* stem = s.get<Collider>(c);
                    if (stem == nullptr) continue;
                    const Mat4& m = s.transform(c).world;
                    wrong += std::fabs(m.m[3][1] - t->height(m.m[3][0], m.m[3][2])) > 0.2f;
                }
                return wrong;
            };
            check(floating() == 0, "trees stand on the ground");
            beginStroke(*t);
            for (int i = 0; i < 10; ++i) brushAt(*t, s.findUuid(landId), Vec3{5, 0, 5}, TerrainBrush::Raise, 0.05f);
            endStroke(*t, "Sculpt");
            check(floating() > 0, "sculpting moves the ground");
            frames(20);
            check(floating() == 0, "trees follow the ground");
            check(s.save().dump().find("builtin:crown") == std::string::npos, "only the recipe is saved");
            undo();
            undo();
            frames(20);
            beginStroke(*t);
            brushAt(*t, s.findUuid(landId), Vec3{5, 0, 5}, TerrainBrush::Lower, 0.05f);
            endStroke(*t, "Sculpt");
            check(openScene("scenes/land.scene") && t->heights == raised, "unsaved sculpting is dropped with the scene");
            frames(2);
        }
        s.load(start);
        undo_.resize(std::min(steps, undo_.size()));
        redo_.clear();
        scenePath_ = "scenes/main.scene";
        camera = eye;
        showPanel("Inspector");
        frames(2);
        select(s.roots().back());
    }

    // Input actions: added by pressing, kept in the project file, undone when the game changes its own.
    {
        const Json controls = project_.input;
        showPanel("Input");
        world_.input.setActions({{"jump", {"Space"}}});
        listening_ = "jump";
        SDL_Event press{};
        press.type = SDL_CONTROLLERBUTTONDOWN;
        press.cbutton.button = SDL_CONTROLLER_BUTTON_A;
        event(press);
        frames(3);
        Project read;
        check(listening_.empty() && read.load(root) && read.input["jump"] == Json({"Space", "pad a"}), "an input action takes a pressed control");
        play();
        frames(2);
        world_.scripts.evaluate("Input.bind('jump', {'J'})");
        check(!world_.input.uses("Space"), "the game changes a control");
        stop();
        check(world_.input.uses("Space") && !world_.input.uses("J"), "stopping brings the controls back");
        world_.input.setActions(controls);
        project_.input = controls;
        project_.save();
        panels_["Input"] = false;
        showPanel("Inspector");
        frames(2);
    }

    // Navigation: the preview follows changes, and the game finds the same ground.
    {
        const Json start = s.save();
        const std::size_t steps = undo_.size();
        s.clear();
        const Entity floor = s.create("Floor");
        s.transform(floor).scale = Vec3{20, 1, 20};
        s.add<Collider>(floor);
        ++s.structureVersion;
        select(kNoEntity);
        runAction("Navigation area");
        check(s.pool<NavArea>().size() == 1, "create a navigation area");
        frames(3);
        const std::size_t cells = navPreview_.spanCount();
        check(cells > 1000 && navLines_.vertices.size() > 100, "the walkable ground is shown");
        createEntity("Block", [&](Entity e) {
            s.transform(e).position = Vec3{0, 2, 0};
            s.transform(e).scale = Vec3{6, 4, 6};
            s.add<Collider>(e);
        });
        select(s.pool<NavArea>().entities()[0]);
        frames(60);
        check(navPreview_.spanCount() != cells && !navPreview_.clear(Vec3{-8, 0.5f, 0}, Vec3{8, 0.5f, 0}), "the preview follows a change");
        const Entity agent = createEntity("Agent", [&](Entity e) {
            s.transform(e).position = Vec3{-8, 0.5f, 0};
            s.add<NavAgent>(e);
        });
        const std::uint64_t id = s.info(agent).uuid;
        saveScene("scenes/nav.scene");
        play();
        frames(2);
        check(world_.navigation.map.spanCount() == navPreview_.spanCount(), "the game finds the same ground");
        world_.navigation.send(s, s.findUuid(id), Vec3{8, 0.5f, 0});
        for (int i = 0; i < 400 && s.get<NavAgent>(s.findUuid(id))->state != NavAgent::Arrived; ++i) frames(1);
        check(length(transformPoint(s.transform(s.findUuid(id)).world, Vec3{}) - Vec3{8, 0.5f, 0}) < 0.5f, "an agent walks around the block");
        stop();
        frames(2);
        s.load(start);
        undo_.resize(std::min(steps, undo_.size()));
        redo_.clear();
        scenePath_ = "scenes/main.scene";
        frames(2);
        select(s.roots().back());
    }

    // Models stay linked to their file, which another program may write while the scene is open.
    {
        const Json start = s.save();
        const std::size_t steps = undo_.size();
        const fs::path file = root / "models" / "part.obj";
        fs::create_directories(file.parent_path());
        const auto write = [&](const char* width) {
            const bool first = !fs::exists(file);
            const auto old = first ? fs::file_time_type{} : fs::last_write_time(file);
            std::ofstream(file) << "v 0 0 0\nv " << width << " 0 0\nv " << width << " 1 0\nv 0 1 0\nvt 0 0\nvn 0 0 1\nf 1/1/1 2/1/1 3/1/1 4/1/1\n";
            if (!first) fs::last_write_time(file, old + std::chrono::seconds(2));
        };
        write("1");
        const Vec3 here{1, 2, 3};
        const Vec3 there{4, 5, 6};
        instantiateAsset("models/part.obj", &here);
        instantiateAsset("models/part.obj", &there);
        const std::uint64_t id = s.info(primary()).uuid;
        s.get<MeshRenderer>(primary())->material = "builtin:chrome";
        frames(3);
        const std::size_t placed = s.entityCount();
        const auto width = [&] { return world_.assets.meshes()[static_cast<std::size_t>(world_.assets.mesh("models/part.obj"))].boundsMax.x; };
        check(width() == 1 && s.info(primary()).prefab == "models/part.obj", "a model is linked to its file");
        write("3");
        pollTimer_ = 1;
        frames(3);
        check(width() == 3 && s.entityCount() == placed, "a changed model is read again");
        const Entity second = s.findUuid(id);
        check(second != kNoEntity && s.transform(second).position.x == 4 && s.get<MeshRenderer>(second)->material == "builtin:chrome", "what was changed in the scene stays");
        select(second);
        check(!applyInstance(second), "a model file is never written");
        runAction("Undo");
        runAction("Undo");
        check(s.entityCount() == placed - 2, "undo placing models");
        // Many changes in a row grow out of their place on the GPU, and the file may vanish.
        instantiateAsset("models/part.obj", &here);
        for (int n = 1; n < 30; n += 7) {
            std::ofstream out(file);
            for (int k = 0; k < n * n; ++k) out << "v " << k << " 0 0\nv " << k + 1 << " 0 0\nv " << k << " 1 0\nf " << k * 3 + 1 << " " << k * 3 + 2 << " " << k * 3 + 3 << "\n";
            out.close();
            fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(10 + n));
            pollTimer_ = 1;
            frames(2);
            check(width() == static_cast<float>(n * n), "a model that grows");
        }
        fs::remove(file);
        pollTimer_ = 1;
        frames(3);
        check(s.valid(primary()) && width() > 1, "a model whose file is gone stays until the scene is opened again");
        s.load(start);
        select(kNoEntity);
        undo_.resize(std::min(steps, undo_.size()));
        redo_.clear();
        frames(2);
    }

    // .blend files are converted by Blender, for which a small program stands in here. To test with the real one,
    // name a .blend file in ORANGE_TEST_BLEND.
    {
        const Json start = s.save();
        const std::size_t steps = undo_.size();
        const char* real = std::getenv("ORANGE_TEST_BLEND");
        const fs::path file = root / "models" / "thing.blend";
        const fs::path answer = root / "answer.gltf";
        #ifdef _WIN32
        const fs::path program = root / "blender.cmd";
#else
        const fs::path program = root / "blender.sh";
#endif
        const auto made = [&](const char* name) { std::ofstream(answer) << R"({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"name": ")" << name << R"("}]})"; };
        const auto later = [&](const fs::path& p) { fs::last_write_time(p, fs::last_write_time(p) + std::chrono::seconds(2)); };
        const auto until = [&](const std::function<bool()>& done) {
            for (int i = 0; i < 6000 && !done(); ++i) {
                pollTimer_ = 1;
                frames(1);
                if (i > 30) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return done();
        };
        if (real == nullptr) {
#ifdef _WIN32
            std::ofstream(program) << "@echo off\n:next\nset last=%~1\nshift\nif not \"%~1\"==\"\" goto next\nif not exist \"" << answer.string() << "\" (\necho Error: nothing there\nexit /b 1\n)\ncopy /y \"" << answer.string() << "\" \"%last%\" >nul\n";
#else
            std::ofstream(program) << "#!/bin/sh\nfor last; do :; done\n[ -f '" << answer.string() << "' ] || { echo 'Error: nothing there'; exit 1; }\ncp '" << answer.string() << "' \"$last\"\n";
            fs::permissions(program, fs::perms::owner_all);
#endif
            programs::setVariable("ORANGE_BLENDER", program.string());
            std::ofstream(file) << "a scene";
            made("First");
        } else {
            fs::copy_file(real, file);
        }
        const Vec3 here{3, 0, 0};
        const std::size_t others = s.entityCount();
        instantiateAsset("models/thing.blend", &here);
        check(until([&] { return s.entityCount() > others; }), "a .blend file is placed once it is converted");
        check(s.info(s.instanceOf(primary())).prefab == "models/thing.blend.glb" && s.info(primary()).name == "thing" && s.transform(primary()).position.x == 3, "and linked to what was made of it");
        if (real != nullptr) std::printf("the .blend file has %zu objects, %zu lights\n", s.entityCount() - others, s.pool<Light>().size());
        if (real == nullptr) {
            check(s.find("First") != kNoEntity, "its objects are there");
            made("Second");
            later(file);
            check(until([&] { return s.find("Second") != kNoEntity; }) && s.find("First") == kNoEntity, "saving it again updates the scene");
            fs::remove(answer);
            later(file);
            const int errors = Log::errorCount();
            check(until([&] { return Log::errorCount() > errors; }) && s.find("Second") != kNoEntity, "a file that cannot be converted changes nothing");
            std::string message;
            check(renameAsset("models/thing.blend", "models/other.blend", message) && fs::exists(root / "models" / "other.blend.glb") && s.info(s.instanceOf(s.find("Second"))).prefab == "models/other.blend.glb", "renaming takes the model along");
            programs::setVariable("ORANGE_BLENDER", {});
        }
        s.load(start);
        select(kNoEntity);
        undo_.resize(std::min(steps, undo_.size()));
        redo_.clear();
        frames(2);
    }

    // Linked prefabs: a lamp post with a lamp, placed twice.
    {
        const Json start = s.save();
        const std::size_t steps = undo_.size();
        select(kNoEntity);
        runAction("Cube");
        const Entity post = primary();
        s.info(post).name = "Post";
        const Entity lamp = s.create("Lamp", post);
        s.add<Light>(lamp).intensity = 5;
        s.updateTransforms();
        idleSnapshot_ = capture({post});
        savePrefab(post);
        const std::string file = s.info(post).prefab;
        const std::uint64_t postId = s.info(post).uuid;
        check(!file.empty() && s.info(lamp).source != 0 && s.instanceOf(lamp) == post, "saving a prefab links the selection");
        check(prefabVersion(lamp) != nullptr && entityChanges(s.saveEntity(lamp), *prefabVersion(lamp), false).empty(), "a new instance has no changes");
        const Vec3 there{5, 0, 0};
        instantiateAsset(file, &there);
        const std::uint64_t secondId = s.info(primary()).uuid;
        const auto light = [&](std::uint64_t id) { return s.get<Light>(s.transform(s.findUuid(id)).children.at(0)); };
        light(secondId)->range = 33;

        // Changing the first one and applying it changes the second one, which keeps its own range.
        light(postId)->intensity = 8;
        const Entity bulb = s.create("Bulb", s.findUuid(postId));
        const std::uint64_t bulbId = s.info(bulb).uuid;
        check(applyInstance(s.findUuid(postId)), "apply to the prefab");
        frames(2);
        check(light(secondId)->intensity == 8 && light(secondId)->range == 33 && light(postId)->range != 33, "other instances follow");
        check(s.transform(s.findUuid(secondId)).children.size() == 2 && s.findUuid(bulbId) != kNoEntity, "and get added parts");
        check(s.transform(s.findUuid(secondId)).position.x == 5, "but stay where they are");

        // An edit of the file from outside does the same.
        Json changed;
        std::ifstream(root / file) >> changed;
        for (Json& e : changed["entities"]) {
            if (e["name"] == "Lamp") e["components"]["Light"]["intensity"] = 12;
        }
        std::ofstream(root / file) << changed;
        fs::last_write_time(root / file, fs::last_write_time(root / file) + std::chrono::seconds(2));
        for (int i = 0; i < 200 && light(postId)->intensity != 12; ++i) {
            pollTimer_ = 1;
            frames(1);
        }
        check(light(postId)->intensity == 12 && light(secondId)->intensity == 12, "editing the file updates the scene");

        const Json linked = s.save();
        select(s.findUuid(secondId));
        frames(2);
        runAction("Revert to prefab");
        check(light(secondId)->range != 33 && s.transform(s.findUuid(secondId)).position.x == 5, "revert drops the changes");
        runAction("Undo");
        check(s.save() == linked, "undo revert");
        saveScene("scenes/linked.scene");
        openScene("scenes/linked.scene");
        check(s.save() == linked, "a scene with instances loads as it was saved");
        select(s.findUuid(secondId));
        runAction("Unlink from prefab");
        check(s.instanceOf(s.findUuid(secondId)) == kNoEntity && s.info(s.transform(s.findUuid(secondId)).children[0]).source == 0, "unlink");

        // The prefab opens like a scene, and saving it keeps it a prefab.
        check(openScene(file) && s.entityCount() == 3, "open a prefab");
        s.get<Light>(s.find("Lamp"))->intensity = 2;
        check(saveScene(file) && openScene("scenes/linked.scene") && light(postId)->intensity == 2 && s.instanceOf(s.findUuid(postId)) != kNoEntity, "edit a prefab");
        s.load(start);
        undo_.resize(std::min(steps, undo_.size()));
        redo_.clear();
        scenePath_ = "scenes/main.scene";
        select(s.roots().back());
    }
    s.updateTransforms();
    frames(1);
    check(pick(Vec3{0, 50, 0}, Vec3{0, -1, 0}) == primary(), "picking finds the closest object");
    {
        const Entity fence = createFence();
        frames(3);
        const std::size_t pieces = world_.paths.placed(fence);
        check(pieces >= 9 && pathOf(PathSystem::points(s, fence)[0]) == fence, "a fence stands along its path");
        select(PathSystem::points(s, fence).back());
        addPathPoint();
        frames(16);
        check(PathSystem::points(s, fence).size() == 5 && PathSystem::points(s, fence).back() == primary() && world_.paths.placed(fence) > pieces, "a path goes on");
        select(PathSystem::points(s, fence)[0]);
        addPathPoint();
        check(PathSystem::points(s, fence)[1] == primary(), "a point between two others");
        undo();
        undo();
        frames(16);
        check(PathSystem::points(s, fence).size() == 4 && world_.paths.placed(fence) == pieces, "undo takes the points away");
        select(fence);
        deleteSelection();
        frames(2);
    }
    std::string message;
    saveScene("scenes/main.scene");
    check(exportGame(message), "export");
    check(fs::exists(fs::path(message) / "project" / "project.json") && fs::exists(fs::path(message) / (std::string("Self_Test") + programs::kSuffix)) && !fs::exists(fs::path(message) / "project" / "build"), "the export is complete");
    std::string excuse;
    const int game = programs::start({(fs::path(message) / (std::string("Self_Test") + programs::kSuffix)).string(), "--headless", "--frames=30"}, (root / "game.log").string(), excuse);
    check(game != 0 && programs::wait(game) == 0, "the exported game runs");
    {
        // The Orange for another system, as far as it matters here.
        const fs::path other = root / ".other";
        fs::create_directories(other);
        fs::copy(fs::path(App::executableDirectory()) / "shaders", other / "shaders");
        fs::copy(fs::path(App::executableDirectory()) / "resources", other / "resources", fs::copy_options::recursive);
        std::ofstream(other / "orange_player.exe") << "a program";
        std::ofstream(other / "SDL2.dll") << "a library";
        check(exportGame(message, other) && fs::exists(fs::path(message) / "Self_Test.exe") && fs::exists(fs::path(message) / "SDL2.dll") && fs::exists(fs::path(message) / "project" / "project.json"), "export for another system");
        std::ofstream(other / "resources" / "version.txt") << "3.0.0 0123456789abcdef\n";
        const int errors = Log::errorCount();
        check(!exportGame(message, other) && Log::errorCount() == errors + 1, "but not with one of another version");
        // To try a real one, name its folder in ORANGE_TEST_SYSTEM. The game is put beside it.
        if (const char* real = std::getenv("ORANGE_TEST_SYSTEM"); real != nullptr) {
            check(exportGame(message, real), "export for a real other system");
            fs::copy(message, std::string(real) + "-game", fs::copy_options::recursive | fs::copy_options::overwrite_existing);
        }
        fs::remove_all(other);
    }
    {
        const Entity hero = s.create("Together");
        s.add<PlayerEntity>(hero);
        saveScene("scenes/main.scene");
        int good = 0;
        for (const int id : playTogether({"--headless", "--frames=180"}, {"--headless", "--frames=60"})) {
            if (programs::wait(id) == 0) ++good;
        }
        check(good == 2, "two games play together");
        s.destroy(hero);
        saveScene("scenes/main.scene");
    }

    // The scene check finds planted problems, and its fixes are ordinary undo steps.
    const auto finding = [&](const char* code) -> const Finding* {
        for (const Finding& f : audit_.findings) {
            if (f.code == code) return &f;
        }
        return nullptr;
    };
    runAudit();
    check(audit_.findings.empty(), "a clean scene has no findings");
    std::ofstream(root / "materials" / "a.mat") << R"({"albedoMap": "textures/big.png"})";
    std::ofstream(root / "materials" / "b.mat") << R"({"albedoMap": "textures/big.png"})";
    {
        std::vector<unsigned char> pixels(1024 * 1024 * 3);
        for (std::size_t i = 0; i < pixels.size(); ++i) pixels[i] = static_cast<unsigned char>((i / 3 % 1024 / 8 + i / 3 / 1024 / 8) * 2);
        stbi_write_png((root / "textures" / "big.png").string().c_str(), 1024, 1024, 3, pixels.data(), 1024 * 3);
    }
    undo_.clear();
    createEntity("Problems", [&](Entity parent) {
        for (int i = 0; i < 12; ++i) {
            const Entity e = s.create("Pebble", parent);
            s.transform(e).scale = Vec3{0.1f, 0.1f, 0.1f};
            s.add<MeshRenderer>(e).material = i % 2 == 0 ? "materials/a.mat" : "materials/b.mat";
        }
        s.add<Light>(s.create("Too wide", parent)).range = 400;
        s.add<MeshRenderer>(s.create("Lost", parent)).mesh = "models/lost.obj";
    });
    frames(2);
    runAudit();
    check(audit_.errors() == 1 && finding("missing-file") != nullptr, "a missing file is an error");
    for (const char* code : {"tiny-shadows", "light-range", "same-material"}) {
        const Finding* f = finding(code);
        check(f != nullptr && f->fix != nullptr, code);
        if (f == nullptr) continue;
        const Json broken = s.save();
        fixFinding(Finding(*f));
        const Json fixed = s.save();
        check(fixed != broken && finding(code) == nullptr, "the fix removes the finding");
        runAction("Undo");
        check(s.save() == broken, "a fix can be undone");
        runAction("Redo");
        check(s.save() == fixed, "a fix can be redone");
        runAudit();
    }

    // Only the mips that can be seen are loaded.
    {
        RenderSettings& settings = app_.renderer.settings;
        const Json scene = s.save();
        const Entity box = s.create("Poster");
        s.add<MeshRenderer>(box).material = "materials/a.mat";
        const int id = world_.assets.texture("textures/big.png", true);
        const auto place = [&](float distance) {
            const CameraView v = editorView();
            s.transform(box).position = v.position + rotate(v.rotation, Vec3{0, 0, -distance});
            s.markDirty(box);
            frames(12);
            return app_.renderer.textureTop(id);
        };
        const std::uint32_t far = place(150);
        const std::uint32_t near = place(1.2f);
        const TextureAsset& t = world_.assets.textures()[static_cast<std::size_t>(id)];
        check(t.blockFormat == 7 && t.mips == 11 && t.data.size() < 8000, "a picture is compressed on import and only its small mips are kept");
        check(far == 4 && near == 0, "a texture gets sharper when it comes closer");
        const std::uint32_t back = place(150);
        check(back == 0, "it stays while there is room");
        const int memory = settings.textureMemory;
        settings.textureMemory = 1;
        frames(4);
        const std::uint32_t tight = app_.renderer.textureTop(id);
        check(tight == 4, "it goes when the memory is needed");
        settings.textureMemory = memory;
        settings.textureStreaming = false;
        frames(4);
        check(app_.renderer.textureTop(id) == 0, "without streaming everything is loaded");
        settings.textureStreaming = true;
        // A new version of the file replaces it, also on the GPU.
        const std::vector<unsigned char> red(512 * 512 * 3, 200);
        stbi_write_png((root / "textures" / "big.png").string().c_str(), 512, 512, 3, red.data(), 512 * 3);
        fs::last_write_time(root / "textures" / "big.png", fs::last_write_time(root / "textures" / "big.png") + std::chrono::seconds(2));
        pollTimer_ = 1;
        frames(4);
        check(world_.assets.textures()[static_cast<std::size_t>(id)].width == 512, "a changed picture is imported again");
        select(kNoEntity);
        s.load(scene);
        frames(2);
    }

    // Things come, go, change and move, and only what did is redone on the GPU side.
    {
        const Json scene = s.save();
        std::mt19937 rng(7);
        std::vector<Entity> made;
        bool good = true;
        for (int round = 0; round < 30; ++round) {
            for (int k = 0; k < 6; ++k) {
                const std::uint32_t what = rng() % 6;
                const Entity some = made.empty() ? kNoEntity : made[rng() % made.size()];
                if (what < 2 || !s.valid(some)) {
                    const Entity e = s.create("Thing", rng() % 3 == 0 && s.valid(some) ? some : kNoEntity);
                    s.add<MeshRenderer>(e).material = rng() % 2 == 0 ? "materials/a.mat" : "materials/b.mat";
                    s.get<MeshRenderer>(e)->mesh = rng() % 2 == 0 ? "builtin:sphere" : "builtin:cube";
                    s.transform(e).position = Vec3{static_cast<float>(rng() % 20), 1, static_cast<float>(rng() % 20)};
                    s.markDirty(e);
                    made.push_back(e);
                } else if (what == 2) {
                    s.destroy(some);
                } else if (what == 3) {
                    s.setActive(some, !s.info(some).active);
                } else if (what == 4) {
                    s.get<MeshRenderer>(some)->castShadows = false;
                    s.pool<MeshRenderer>().touch(some);
                } else {
                    s.transform(some).position.y += 1;
                    s.markDirty(some);
                }
            }
            frames(1);
            s.updateTransforms();
            good = good && app_.renderer.instancesMatch(world_);
        }
        check(good, "instances that are updated one by one equal a fresh start");
        s.load(scene);
        frames(2);
    }

    // Renaming a folder and a file keeps every reference, in files, the open scene and undo history.
    saveScene("scenes/main.scene");
    const Json named = s.save();
    std::string trouble;
    check(!renameAsset("materials", "textures", trouble) && !trouble.empty(), "a taken name is refused");
    check(renameAsset("materials", "looks", trouble) && renameAsset("textures/big.png", "textures/large.png", trouble), "rename");
    const Json moved = s.save();
    check(moved != named && moved.dump().find("materials/a.mat") == std::string::npos && moved.dump().find("looks/a.mat") != std::string::npos, "the open scene follows");
    check(world_.scene.loadFile((root / "scenes" / "main.scene").string()) && s.save() == moved, "the saved scene follows");
    runAudit();
    check(audit_.errors() == 1, "nothing else broke");
    runAction("Undo");
    runAction("Redo");
    check(s.save() == moved, "undo history follows");
    check(renameAsset("looks", "materials", trouble), "rename back");
    check(s.save() == named, "renaming back restores the scene");

    // Cached sun shadows look like shadows that are drawn every frame, also after the camera moved.
    struct Picture {
        int w = 0;
        int h = 0;
        std::vector<unsigned char> rgb;
        // Average color of a part, given in fractions of the picture.
        std::array<double, 3> color(double x0, double y0, double x1, double y1) const {
            std::array<double, 3> sum{};
            double n = 0;
            for (int y = static_cast<int>(y0 * h); y < static_cast<int>(y1 * h); ++y) {
                for (int x = static_cast<int>(x0 * w); x < static_cast<int>(x1 * w); ++x, ++n) {
                    for (std::size_t c = 0; c < 3; ++c) sum[c] += rgb[static_cast<std::size_t>(y * w + x) * 3 + c];
                }
            }
            for (double& c : sum) c /= std::max(n, 1.0);
            return sum;
        }
        // Share of the values that are clearly different.
        double difference(const Picture& other, int tolerance = 24) const {
            if (rgb.empty() || rgb.size() != other.rgb.size()) return 1;
            // Only the inside of the viewport. Panels show times and thumbnails, which always change.
            std::size_t wrong = 0;
            std::size_t all = 0;
            for (int y = h * 11 / 100; y < h * 52 / 100; ++y) {
                for (int x = w * 16 / 100 * 3; x < w * 70 / 100 * 3; ++x, ++all) {
                    const std::size_t i = static_cast<std::size_t>(y * w * 3 + x);
                    wrong += std::abs(rgb[i] - other.rgb[i]) > tolerance;
                }
            }
            return static_cast<double>(wrong) / static_cast<double>(all);
        }
    };
    const auto shoot = [&] {
        const std::string file = (root / "picture.png").string();
        app_.screenshot(file);
        Picture p;
        int n = 0;
        unsigned char* data = stbi_load(file.c_str(), &p.w, &p.h, &n, 3);
        if (data != nullptr) p.rgb.assign(data, data + p.w * p.h * 3);
        stbi_image_free(data);
        return p;
    };
    // ORANGE_TEST_SHOTS names a folder for pictures to look at.
    const auto show = [&](const char* name) {
        if (const char* folder = std::getenv("ORANGE_TEST_SHOTS")) app_.screenshot(std::string(folder) + "/" + name + ".png");
    };
    const auto shadowed = [&](bool caching) {
        app_.renderer.settings.shadowCaching = caching;
        const Vec3 home = camera.position;
        for (int i = 0; i < 30; ++i) {
            camera.position = home + Vec3{static_cast<float>(i) * 0.05f, 0, 0};
            frames(1);
        }
        const Picture p = shoot();
        camera.position = home;
        return p;
    };
    const Json crowded = s.save();
    s.clear();
    select(kNoEntity);
    gridVisible = false;
    showStats_ = false;
    const Entity light = s.create("Sun");
    s.transform(light).rotation = fromEuler(Vec3{-45, 35, 0});
    s.add<Light>(light).type = Light::Directional;
    s.get<Light>(light)->intensity = 3;
    for (int i = 0; i < 40; ++i) {
        const Entity e = s.create("Block");
        s.transform(e).position = i == 0 ? Vec3{0, -0.5f, 0} : Vec3{static_cast<float>(i % 8) * 3 - 10, 1, static_cast<float>(i / 8) * -4.0f};
        s.transform(e).scale = i == 0 ? Vec3{80, 1, 80} : Vec3{1, 2, 1};
        s.add<MeshRenderer>(e);
    }
    s.updateTransforms();
    camera.position = Vec3{0, 6, 12};
    camera.pitch = -25;
    camera.yaw = 0;
    const Picture cached = shadowed(true);
    app_.renderer.settings.shadows = false;
    const double bare = cached.difference(shadowed(true));
    app_.renderer.settings.shadows = true;
    const Picture drawn = shadowed(false);
    const double wrong = cached.difference(drawn);
    const double noise = drawn.difference(shadowed(false));  // Two pictures without the cache are not equal either.
    app_.renderer.settings.shadowCaching = true;
    std::printf("shadow cache: %.3f%% differs, %.3f%% without it, %.1f%% is in shadow\n", wrong * 100, noise * 100, bare * 100);
    check(bare > 0.02, "the picture has shadows");
    check(wrong < noise * 1.5 + 0.001, "cached shadows match");

    // A cut-out that is all holes looks like nothing at all, also to shadows and bounced light. A surface without a
    // back can be seen from one side only, unless it is two-sided.
    {
        const std::vector<unsigned char> clear(16 * 16 * 4, 0);
        std::vector<unsigned char> half(16 * 16 * 4, 255);
        for (std::size_t i = 0; i < half.size(); i += 4) half[i + 3] = i / 4 % 16 < 8 ? 0 : 255;
        stbi_write_png((root / "textures" / "clear.png").string().c_str(), 16, 16, 4, clear.data(), 16 * 4);
        stbi_write_png((root / "textures" / "half.png").string().c_str(), 16, 16, 4, half.data(), 16 * 4);
        std::ofstream(root / "models" / "sheet.obj") << "v -4 0 0\nv 4 0 0\nv 4 5 0\nv -4 5 0\nvt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvn 0 0 1\nf 1/1/1 2/2/1 3/3/1 4/4/1\n";
        std::ofstream(root / "materials" / "clear.mat") << R"({"albedoMap": "textures/clear.png", "alphaCut": 0.5, "twoSided": true})";
        std::ofstream(root / "materials" / "half.mat") << R"({"albedoMap": "textures/half.png", "baseColor": [1, 0.05, 0.05, 1], "alphaCut": 0.5, "twoSided": true})";
        std::ofstream(root / "materials" / "full.mat") << R"({"baseColor": [1, 0.05, 0.05, 1], "twoSided": true})";
        std::ofstream(root / "materials" / "front.mat") << R"({"baseColor": [1, 0.05, 0.05, 1]})";
        const auto look = [&](const char* material, float yaw) {
            Entity e = kNoEntity;
            if (material != nullptr) {
                e = s.create("Sheet");
                s.transform(e).position = Vec3{0, 0, 2};
                s.transform(e).rotation = fromEuler(Vec3{0, yaw, 0});
                s.add<MeshRenderer>(e) = {.mesh = "models/sheet.obj", .material = material};
                s.updateTransforms();
            }
            frames(2);
            world_.assets.finish();
            frames(40);
            const Picture p = shoot();
            if (e != kNoEntity) s.destroy(e);
            return p;
        };
        const Picture none = look(nullptr, 0);
        const double holes = none.difference(look("materials/clear.mat", 0));
        const double some = none.difference(look("materials/half.mat", 0));
        const double all = none.difference(look("materials/full.mat", 0));
        const double back = none.difference(look("materials/full.mat", 180));
        const double single = none.difference(look("materials/front.mat", 180));
        std::printf("cut-outs: %.3f%% differs when all holes, %.1f%% half, %.1f%% none, %.1f%% from behind, %.1f%% without a back\n", holes * 100, some * 100, all * 100, back * 100, single * 100);
        check(holes < 0.001, "holes are holes, for shadows too");
        check(some > all * 0.25 && some < all * 0.8, "a cut-out shows its picture");
        check(back > all * 0.7 && single < back * 0.7, "two-sided surfaces can be seen from behind");

        // Materials made of nodes: the GPU gets what the CPU gets, with a shader of its own and without. The CPU paints a
        // picture of it that an ordinary material shows.
        RenderSettings& settings = app_.renderer.settings;
        const DebugView view = settings.view;
        settings.view = DebugView::Albedo;
        std::mt19937 random(11);
        double worst = 0, slow = 0, blank = 1;
        for (int round = 0; round < 16; ++round) {
            MaterialGraph g;
            const int surface = g.add("surface", {});
            const int uv = g.add("uv", {});
            const int clamp = g.add("clamp", {});
            g.connect(clamp, 0, surface, 0);
            std::vector<int> ids{uv};
            std::vector<const char*> kinds;
            for (const NodeKind& k : nodeKinds()) {
                const std::string name = k.name;
                if (!k.out.empty() && !k.in.empty() && k.picture == 0 && name != "facing" && name != "time" && name != "scroll" && name != "height" && name != "project") kinds.push_back(k.name);
            }
            // Each kind comes up at least twice.
            for (int i = 0; i < 5; ++i) {
                const int id = g.add(kinds[static_cast<std::size_t>(round * 5 + i) % kinds.size()], {});
                const NodeKind& k = *g.find(id)->kind;
                for (int pin = 0; pin < static_cast<int>(k.in.size()); ++pin) {
                    if (k.in[static_cast<std::size_t>(pin)].rest > NodePin::Color) g.connect(uv, 0, id, pin);
                    else if (pin == 0 || random() % 3 == 0) g.connect(ids[random() % ids.size()], 0, id, pin);
                }
                ids.push_back(id);
            }
            const int both = g.add("mix", {});
            g.connect(ids[ids.size() - 1], 0, both, 0);
            g.connect(ids[ids.size() - 2], 0, both, 1);
            g.connect(both, 0, clamp, 0);
            const MaterialProgram program = compileGraph(g);
            check(program.trouble.empty(), "a graph of patterns works");
            constexpr int kSide = 1024;
            std::vector<unsigned char> painted(kSide * kSide * 4, 255);
            for (int y = 0; y < kSide; ++y) {
                for (int x = 0; x < kSide; ++x) {
                    GraphPoint point;
                    point.uv = {(static_cast<float>(x) + 0.5f) / kSide, (static_cast<float>(y) + 0.5f) / kSide};
                    const Vec3 c = program.run(point, {}).color;
                    for (int k = 0; k < 3; ++k) {
                        const float f = k == 0 ? c.x : (k == 1 ? c.y : c.z);
                        painted[static_cast<std::size_t>((y * kSide + x) * 4 + k)] = static_cast<unsigned char>((f <= 0.0031308f ? f * 12.92f : 1.055f * std::pow(f, 1 / 2.4f) - 0.055f) * 255 + 0.5f);
                    }
                }
            }
            const std::string name = "painted" + std::to_string(round);
            stbi_write_png((root / "textures" / (name + ".png")).string().c_str(), kSide, kSide, 4, painted.data(), kSide * 4);
            std::ofstream(root / "materials" / (name + ".mat")) << R"({"albedoMap": "textures/)" << name << R"(.png", "baseColor": [1, 1, 1, 1]})";
            std::ofstream(root / "materials" / ("nodes" + std::to_string(round) + ".mat")) << Json{{"graph", g.save()}}.dump();
            const Picture cpu = look(("materials/" + name + ".mat").c_str(), 0);
            const Picture gpu = look(("materials/nodes" + std::to_string(round) + ".mat").c_str(), 0);
            settings.linkNodes = false;
            const Picture read = look(("materials/nodes" + std::to_string(round) + ".mat").c_str(), 0);
            settings.linkNodes = true;
            const double off = cpu.difference(gpu, 32);
            if (off > 0.02) {
                std::printf("graph %d: %.3f%% differs: %s\n", round, off * 100, g.save().dump().c_str());
                if (const char* folder = std::getenv("ORANGE_TEST_SHOTS")) {
                    stbi_write_png((std::string(folder) + "/graph_cpu.png").c_str(), cpu.w, cpu.h, 3, cpu.rgb.data(), cpu.w * 3);
                    stbi_write_png((std::string(folder) + "/graph_gpu.png").c_str(), gpu.w, gpu.h, 3, gpu.rgb.data(), gpu.w * 3);
                }
            }
            worst = std::max(worst, off);
            slow = std::max(slow, gpu.difference(read, 4));
            blank = std::min(blank, none.difference(gpu));
        }
        settings.view = view;
        std::printf("nodes: %.3f%% differs from the CPU, %.3f%% without a shader of their own, %.1f%% is covered\n", worst * 100, slow * 100, blank * 100);
        check(worst < 0.02 && blank > 0.1, "nodes look as they should");
        check(slow < 0.001, "shaders made of nodes do what their steps say");

        // An ordinary material that is turned into nodes stays as it was.
        std::vector<unsigned char> tiles(64 * 64 * 4, 255), rough(64 * 64 * 4, 255), bumps(64 * 64 * 4, 255);
        for (std::size_t i = 0; i < 64 * 64; ++i) {
            const bool edge = i % 64 < 6 || i / 64 < 6;
            tiles[i * 4] = edge ? 60 : 200;
            tiles[i * 4 + 1] = static_cast<unsigned char>(i % 64 * 4);
            rough[i * 4 + 1] = edge ? 240 : 90;
            rough[i * 4 + 2] = i / 64 < 32 ? 255 : 0;
            bumps[i * 4] = edge ? 190 : 128;
            bumps[i * 4 + 1] = 128;
        }
        stbi_write_png((root / "textures" / "tiles.png").string().c_str(), 64, 64, 4, tiles.data(), 64 * 4);
        stbi_write_png((root / "textures" / "rough.png").string().c_str(), 64, 64, 4, rough.data(), 64 * 4);
        stbi_write_png((root / "textures" / "bumps.png").string().c_str(), 64, 64, 4, bumps.data(), 64 * 4);
        const char* const plain = R"({"albedoMap": "textures/tiles.png", "ormMap": "textures/rough.png", "normalMap": "textures/bumps.png", "baseColor": [0.9, 0.7, 0.5, 1], "roughness": 0.8, "metallic": 0.5, "uvScale": 3, "emissive": [0.1, 0.4, 1], "emissiveStrength": 0.2})";
        std::ofstream(root / "materials" / "turned.mat") << plain;
        const Picture ordinary = look("materials/turned.mat", 0);
        if (const char* folder = std::getenv("ORANGE_TEST_SHOTS")) stbi_write_png((std::string(folder) + "/nodes_ordinary.png").c_str(), ordinary.w, ordinary.h, 3, ordinary.rgb.data(), ordinary.w * 3);
        materialName_ = "materials/turned.mat";
        makeNodes();
        const MaterialAsset& turned = world_.assets.materials()[static_cast<std::size_t>(world_.assets.material(materialName_))];
        check(turned.graph.nodes.size() > 8 && turned.program != nullptr && turned.program->trouble.empty(), "turn a material into nodes");
        const Picture after = look("materials/turned.mat", 0);
        const double apart = ordinary.difference(after, 12);
        std::printf("turned into nodes: %.3f%% differs\n", apart * 100);
        check(apart < 0.01, "it stays as it was");
        if (const char* folder = std::getenv("ORANGE_TEST_SHOTS")) stbi_write_png((std::string(folder) + "/nodes_turned.png").c_str(), after.w, after.h, 3, after.rgb.data(), after.w * 3);
        saveMaterial();
        materialName_.clear();
    }

    // A shape key that lifts a sheet looks exactly like the sheet lifted, and half of it does not.
    {
        const float data[] = {-3, 0, 0, 3, 0, 0, 3, 2, 0, -3, 2, 0, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 2.5f, 0, 0, 2.5f, 0, 0, 2.5f, 0, 0, 2.5f, 0};
        const std::uint32_t corners[] = {0, 1, 2, 2, 3, 0};
        {
            std::ofstream out(root / "models" / "key.bin", std::ios::binary);
            out.write(reinterpret_cast<const char*>(data), sizeof data);
            out.write(reinterpret_cast<const char*>(corners), sizeof corners);
        }
        std::ofstream(root / "models" / "key.gltf") << R"({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"name": "Sheet", "mesh": 0}],
            "buffers": [{"uri": "key.bin", "byteLength": 168}], "bufferViews": [{"buffer": 0, "byteLength": 168}],
            "accessors": [{"bufferView": 0, "componentType": 5126, "count": 4, "type": "VEC3", "min": [-3, 0, 0], "max": [3, 2, 0]},
                          {"bufferView": 0, "byteOffset": 48, "componentType": 5126, "count": 4, "type": "VEC3"},
                          {"bufferView": 0, "byteOffset": 96, "componentType": 5126, "count": 4, "type": "VEC3", "min": [0, 2.5, 0], "max": [0, 2.5, 0]},
                          {"bufferView": 0, "byteOffset": 144, "componentType": 5125, "count": 6, "type": "SCALAR"}],
            "meshes": [{"name": "Sheet", "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1}, "indices": 3, "targets": [{"POSITION": 2}]}], "extras": {"targetNames": ["Lift"]}}]})";
        const auto look = [&](float key, float up) {
            const Entity e = world_.instantiate("models/key.gltf");
            s.transform(e).position = Vec3{0, up, 3};
            s.markDirty(e);
            const Entity sheet = s.transform(e).children.at(0);
            check(s.get<ShapeKeys>(sheet) != nullptr && s.get<ShapeKeys>(sheet)->values.size() == 1, "a model brings its shape keys");
            s.get<ShapeKeys>(sheet)->values.at(0).second = key;
            frames(40);
            const Picture p = shoot();
            s.destroy(e);
            return p;
        };
        const Picture lifted = look(0, 2.5f);
        const double whole = lifted.difference(look(1, 0));
        const double partly = lifted.difference(look(0.5f, 0));
        std::printf("shape keys: %.3f%% differs from the same thing moved, %.1f%% at half\n", whole * 100, partly * 100);
        check(whole < 0.002 && partly > 0.02, "shape keys move the surface and its shadow");
    }

    // Fog without shadows looks the same from the air volume as from the formula. With shadows it does not.
    {
        const Environment was = s.environment;
        s.environment.fogDensity = 0.06f;
        s.environment.fogLight = 5;
        s.environment.fogColor = Vec3{};
        const Entity roof = s.create("Roof");
        s.transform(roof).position = Vec3{0, 9, 0};
        s.transform(roof).scale = Vec3{16, 0.5f, 16};
        s.add<MeshRenderer>(roof);
        const auto foggy = [&](bool air, bool shade) {
            app_.renderer.settings.airLight = air;
            app_.renderer.settings.shadows = shade;
            frames(40);
            return shoot();
        };
        const double open = foggy(true, false).difference(foggy(false, false), 5);
        const double shaded = foggy(true, true).difference(foggy(false, true), 5);
        app_.renderer.settings.airLight = true;
        s.environment = was;
        s.destroy(roof);
        std::printf("fog: %.3f%% differs in the open, %.3f%% with shadows\n", open * 100, shaded * 100);
        check(open < 0.005, "lit fog matches the formula");
        check(shaded > open + 0.01, "shadows show in fog");
    }

    // The camera of a game: focus blurs, a still camera has no motion blur, and eyes get used to the dark.
    {
        const Environment was = s.environment;
        const Entity eye = s.create("Eye");
        s.transform(eye).position = Vec3{0, 6, 12};
        s.transform(eye).rotation = fromEuler(Vec3{-25, 0, 0});
        s.add<Camera>(eye).motionBlur = 1;
        s.markDirty(eye);
        const std::uint64_t eyeId = s.info(eye).uuid;
        const auto lens = [&]() -> Camera& { return *s.get<Camera>(s.findUuid(eyeId)); };
        const auto played = [&] {
            play();
            frames(60);
            const Picture p = shoot();
            stop();
            frames(2);
            return p;
        };
        const Picture still = played();
        app_.renderer.settings.lens = false;
        const double blurred = still.difference(played(), 6);
        app_.renderer.settings.lens = true;
        lens().focus = 1.5f;
        lens().focusBlur = 2;
        const double focus = still.difference(played(), 6);
        lens().focus = 0;
        s.environment.skyIntensity = 0.03f;
        s.pool<Light>().data()[0].intensity = 0.05f;
        const Picture dark = played();
        s.environment.eyeAdaptation = 1;
        const Picture used = played();
        std::printf("lens: %.3f%% changes in a still view, %.1f%% out of focus, brightness %.0f to %.0f\n", blurred * 100, focus * 100, dark.color(0.3, 0.2, 0.6, 0.5)[1], used.color(0.3, 0.2, 0.6, 0.5)[1]);
        check(blurred < 0.001, "no motion blur without motion");
        check(focus > 0.05, "out of focus things blur");
        check(used.color(0.3, 0.2, 0.6, 0.5)[1] > dark.color(0.3, 0.2, 0.6, 0.5)[1] * 1.5, "eyes adapt to the dark");
        s.environment = was;
        s.pool<Light>().data()[0].intensity = 3;
        s.destroy(s.findUuid(eyeId));
    }

    // A decal colors what is in its box, can be clicked, and disappears after its time.
    {
        const Entity floor = s.create("Floor");
        s.transform(floor).position = Vec3{0, 4.9f, 0};
        s.transform(floor).scale = Vec3{12, 0.2f, 12};
        s.add<MeshRenderer>(floor);
        camera.position = Vec3{0, 10, 0.1f};
        camera.pitch = -89;
        camera.yaw = 0;
        frames(20);
        const Picture clean = shoot();
        const Entity decal = createDecal();
        s.transform(decal).scale = Vec3{6, 1, 6};
        s.markDirty(decal);
        select(kNoEntity);
        frames(20);
        const Picture dirty = shoot();
        std::printf("decal: %.2f%% of the picture changes\n", clean.difference(dirty, 10) * 100);
        check(clean.difference(dirty, 10) > 0.02, "a decal shows");
        check(std::fabs(s.transform(decal).position.y - 5) < 0.02f && decalAt(Vec3{0, 5, 0}) == decal && decalAt(Vec3{5, 5, 0}) == kNoEntity, "a decal lies where the view meets a surface");
        s.get<MeshRenderer>(floor)->decals = false;
        s.pool<MeshRenderer>().touch();
        frames(20);
        check(clean.difference(shoot(), 10) < 0.001, "an object can refuse decals");
        s.destroy(decal);
        s.destroy(floor);
    }

    // Water covers what it should and can be clicked. From below, the view is full of its color.
    {
        frames(20);
        camera.position = Vec3{0, 14, 14};
        camera.pitch = -40;
        frames(20);
        const Picture dry = shoot();
        runAction("Water");
        const Entity lake = primary();
        check(s.get<Water>(lake) != nullptr, "create water");
        s.transform(lake).position = Vec3{0, 6, 0};
        s.markDirty(lake);
        select(kNoEntity);
        frames(20);
        const double covered = dry.difference(shoot(), 10);
        check(pick(Vec3{0, 50, 0}, Vec3{0, -1, 0}) == lake, "click on water");
        camera.position = Vec3{0, 3, 14};
        camera.pitch = 0;
        frames(30);
        const Picture under = shoot();
        app_.renderer.settings.water = false;
        frames(30);
        const double murky = under.difference(shoot(), 10);
        app_.renderer.settings.water = true;
        std::printf("water: %.1f%% of the picture changes, %.1f%% below the surface\n", covered * 100, murky * 100);
        check(covered > 0.1 && murky > 0.2, "water shows from above and below");
        s.destroy(lake);
        frames(2);
    }

    // The timeline: keys, the preview, posing by hand, undo, and saving while the preview is on.
    {
        const Entity door = s.create("Door");
        s.add<MeshRenderer>(door);
        const std::uint64_t doorId = s.info(door).uuid;
        const auto place = [&]() -> Vec3& { return s.transform(s.findUuid(doorId)).position; };
        runAction("Sequence");
        frames(3);
        const Entity owner = sequenceEntity();
        const std::uint64_t ownerId = s.info(owner).uuid;
        check(owner != kNoEntity && owner == primary(), "create a sequence");
        const auto tracks = [&]() -> Json& { return s.get<Sequence>(s.findUuid(ownerId))->tracks; };
        select(door);
        frames(2);
        const Json track{{"id", uuidToString(doorId)}, {"name", "Door"}, {"component", "Transform"}, {"field", "position"}};
        addKey(track, Json{0.0f, 1.0f, 0.0f});
        sequenceTime_ = 2;
        addKey(track, Json{4.0f, 1.0f, 0.0f});
        frames(2);
        check(tracks().size() == 1 && tracks()[0]["keys"].size() == 2 && place().x == 0 && place().y == 0, "keys do not move the scene");
        sequencePreview_ = true;
        sequenceTime_ = 1;
        frames(3);
        check(std::fabs(place().x - 2) < 0.01f && std::fabs(place().y - 1) < 0.01f, "the preview shows the pose");
        place().y = 5;  // By hand, as the gizmo does.
        s.markDirty(s.findUuid(doorId));
        frames(3);
        check(tracks()[0]["keys"].size() == 3 && std::fabs(place().y - 5) < 0.01f, "posing sets a key");
        check(savedEntity(s.findUuid(doorId))["components"]["Transform"]["position"][1] == 0.0f, "undo never sees the pose");
        saveScene("scenes/film.scene");
        Scene written;
        written.loadFile((project_.root / "scenes/film.scene").string());
        check(written.transform(written.find("Door")).position.y == 0 && std::fabs(place().y - 5) < 0.01f, "saving keeps the scene as it was");
        runAction("Undo");
        frames(3);
        check(tracks()[0]["keys"].size() == 2 && std::fabs(place().y - 1) < 0.01f, "undo a pose");
        sequenceTime_ = 0;
        sequencePlaying_ = true;
        frames(60);
        check(std::fabs(sequenceTime_ - 1) < 0.05f && place().x > 1, "play a sequence in the editor");
        sequencePlaying_ = false;
        sequencePreview_ = false;
        frames(3);
        check(place().x == 0 && place().y == 0, "everything returns after the preview");
        s.get<Sequence>(s.findUuid(ownerId))->playOnStart = true;
        sequencePreview_ = true;
        frames(2);
        play();
        frames(90);
        check(place().x > 1 && s.get<Sequence>(s.findUuid(ownerId))->playing, "a sequence plays in the game");
        stop();
        frames(3);
        check(place().x == 0, "the game leaves no trace");
        s.destroy(s.findUuid(doorId));
        s.destroy(s.findUuid(ownerId));
        select(kNoEntity);
        frames(3);
        panels_["Sequencer"] = false;
    }

    // Grass grows where a layer that has some is painted, and nowhere else.
    {
        const Json blocks = s.save();
        s.clear();
        const Entity sun = s.create("Sun");
        s.transform(sun).rotation = fromEuler(Vec3{-45, 35, 0});
        s.add<Light>(sun).type = Light::Directional;
        s.get<Light>(sun)->intensity = 3;
        const Entity land = createTerrain(64, 1, nullptr);
        camera.position = Vec3{0, 1.6f, 6};
        camera.pitch = -20;
        frames(20);
        TerrainAsset* t = editedTerrain(nullptr);
        const Picture grown = shoot();
        app_.renderer.settings.grass = false;
        frames(20);
        const Picture bald = shoot();
        app_.renderer.settings.grass = true;
        brush_.radius = 60;
        brush_.layer = 1;
        sculpting_ = false;
        for (int i = 0; i < 40; ++i) brushAt(*t, land, Vec3{}, TerrainBrush::Paint, 0.1f);
        frames(20);
        const Picture soil = shoot();
        app_.renderer.settings.grass = false;
        frames(20);
        const double none = soil.difference(shoot());
        app_.renderer.settings.grass = true;
        // Every option alone, then all of them, off and on again.
        const RenderSettings usual = app_.renderer.settings;
        int options = 0;
        const auto flip = [&](int which) {
            app_.renderer.settings = usual;
            Flipper f{which};
            app_.renderer.settings.reflect(f);
            options = f.at;
            frames(2);
        };
        flip(-1);
        for (int i = 0; i < options; ++i) flip(i);
        for (int v = 0; v < static_cast<int>(DebugView::Count); ++v) {
            app_.renderer.settings = usual;
            app_.renderer.settings.view = static_cast<DebugView>(v);
            frames(2);
        }
        app_.renderer.settings = usual;
        frames(4);
        check(options >= 12 && app_.renderer.stats().instances > 0, "every render option can be switched");
        const double grass = grown.difference(bald);
        std::printf("grass: changes %.1f%% of the picture, %.3f%% on soil\n", grass * 100, none * 100);
        check(grass > 0.05, "grass grows on its layer");
        check(none < 0.002, "no grass on other layers");
        s.load(blocks);
        undo_.clear();
        dirtyTerrains_.clear();
        camera.position = Vec3{0, 6, 12};
        camera.pitch = -25;
        frames(3);
    }

    // Temporal antialiasing shows the same picture as the plain one, also right after the camera jumped.
    {
        RenderSettings& r = app_.renderer.settings;
        frames(40);
        const Picture settled = shoot();
        r.temporal = false;
        frames(3);
        const double plain = settled.difference(shoot());
        r.temporal = true;
        const Vec3 home = camera.position;
        camera.position = home + Vec3{40, 5, 0};
        frames(10);
        camera.position = home;
        frames(3);
        const double jump = settled.difference(shoot());
        r.renderScale = 0.5f;
        frames(40);
        const Picture small = shoot();
        const double half = settled.difference(small);
        std::printf("temporal: %.3f%% differs from plain, %.3f%% after a jump, %.3f%% at half scale\n", plain * 100, jump * 100, half * 100);
        check(plain < 0.02 && jump < 0.02, "temporal antialiasing matches");
        check(small.w == settled.w && half < 0.05, "temporal upscaling keeps the size and the picture");
        // Four times the pixels against the smallest budget there is. Without GPU timers it must do nothing.
        r.renderScale = 2;
        frames(8);
        const double heavy = app_.renderer.stats().gpuMs;
        r.budgetMs = 0.5f;
        r.dynamicResolution = true;
        frames(120);
        const float lowered = app_.renderer.stats().renderScale;
        std::printf("dynamic resolution: %.2f after %.2f ms, now %.2f ms\n", static_cast<double>(lowered), heavy, app_.renderer.stats().gpuMs);
        check(heavy > 0.6 ? lowered < 1.95f : heavy > 0.45 || lowered > 1.95f, "dynamic resolution follows the budget");
        r.dynamicResolution = false;
        frames(2);
        check(app_.renderer.stats().renderScale > 1.99f, "and lets go of it");
        r = RenderSettings{};
    }
    // Smoke that covers what is behind it: the near cloud has to win from both sides, so the GPU sorts right.
    {
        const Vec3 home = camera.position;
        const float yaw = camera.yaw;
        const float pitch = std::exchange(camera.pitch, 0.0f);
        s.clear();
        for (const float side : {-1.0f, 1.0f}) {
            const Entity cloud = s.create("Cloud");
            s.transform(cloud).position = Vec3{0, 0, side * 2};
            ParticleEmitter& p = s.add<ParticleEmitter>(cloud);
            p.rate = 7000;
            p.lifetime = 1;
            p.speed = p.gravity = 0;
            p.radius = 1.2f;
            p.sizeStart = p.sizeEnd = 0.8f;
            p.additive = false;
            p.glow = 1;
            p.colorStart = p.colorEnd = side < 0 ? Vec4{1, 0, 0, 0.9f} : Vec4{0, 0, 1, 0.9f};
        }
        s.updateTransforms();
        bool enough = true;
        const auto redness = [&](float z, float turn) {
            camera.position = Vec3{0, 0, z};
            camera.yaw = turn;
            frames(90);
            const Picture p = shoot();
            // Of the pixels that are clearly one or the other, inside of the viewport.
            double red = 0;
            double blue = 0;
            for (int y = p.h * 11 / 100; y < p.h * 52 / 100; ++y) {
                for (int x = p.w * 16 / 100; x < p.w * 70 / 100; ++x) {
                    const std::size_t i = static_cast<std::size_t>((y * p.w + x) * 3);
                    red += p.rgb[i] > 200 && p.rgb[i + 1] < 120 && p.rgb[i + 2] < 120;  // And not the orange icon.
                    blue += p.rgb[i + 2] > 200 && p.rgb[i] < 120;
                }
            }
            enough = enough && red + blue > 1000;
            return red / std::max(red + blue, 1.0);
        };
        const double front = redness(9, 0);
        const double back = redness(-9, 180);
        std::printf("smoke: %u particles, %.0f%% red from the blue side, %.0f%% from the red side\n", app_.renderer.stats().particles, front * 100, back * 100);
        check(app_.renderer.stats().particles > 10000 && enough && front < 0.02 && back > 0.98, "smoke is sorted by distance");

        // Above a floor that cannot be seen, looking only at what is below it. Nothing may get there.
        s.clear();
        const Entity ground = s.create("Ground");
        s.add<Collider>(ground).size = {30, 1, 30};
        const Entity eye = s.create("Eye");
        s.add<Camera>(eye);
        s.transform(eye).position = Vec3{0, -4.5f, 14};
        const Entity rain = s.create("Rain");
        s.transform(rain).position = Vec3{0, 2, 0};
        ParticleEmitter& p = s.add<ParticleEmitter>(rain);
        p.rate = 7000;
        p.lifetime = 2;
        p.gravity = 10;
        p.spread = 80;
        p.sizeStart = p.sizeEnd = 0.25f;
        p.additive = false;
        p.glow = 1;
        p.colorStart = p.colorEnd = Vec4{1, 0, 0, 1};
        const auto below = [&](bool collide) {
            s.get<ParticleEmitter>(s.find("Rain"))->collide = collide;
            play();
            frames(120);
            const Picture seen = shoot();
            show(collide ? "rain_bounce" : "rain_fall");
            stop();
            double red = 0;
            for (int y = seen.h * 30 / 100; y < seen.h * 60 / 100; ++y) {
                for (int x = seen.w * 16 / 100; x < seen.w * 70 / 100; ++x) {
                    const std::size_t i = static_cast<std::size_t>((y * seen.w + x) * 3);
                    red += seen.rgb[i] > seen.rgb[i + 2] + 25;  // The sky is blue.
                }
            }
            return red;
        };
        const double falling = below(false);
        const double bouncing = below(true);
        std::printf("rain: %.0f pixels below the ground without collisions, %.0f with\n", falling, bouncing);
        check(falling > 1000 && bouncing == 0, "particles bounce off the ground");
        camera.position = home;
        camera.yaw = yaw;
        camera.pitch = pitch;
    }
    s.load(crowded);
    gridVisible = true;
    showStats_ = true;

    // A closed room that the sun enters from one side: without bounced light its ceiling is black.
    {
        const Json opened = s.save();
        const Vec3 home = camera.position;
        const float yaw = std::exchange(camera.yaw, 0.0f);
        const float pitch = std::exchange(camera.pitch, 0.0f);
        std::ofstream(root / "materials" / "white.mat") << R"({"baseColor":[0.9,0.9,0.9,1],"roughness":1})";
        std::ofstream(root / "materials" / "red.mat") << R"({"baseColor":[0.9,0.05,0.05,1],"roughness":1})";
        const auto block = [](const char* name, const char* material, Json position, Json scale) {
            return Json{{"name", name}, {"components", {{"Transform", {{"position", position}, {"scale", scale}}}, {"MeshRenderer", {{"mesh", "builtin:cube"}, {"material", material}}}}}};
        };
        Json room{{"version", 1}, {"environment", {{"skyIntensity", 0}, {"fogDensity", 0}, {"bounceDistance", 12}, {"bloom", 0}, {"exposure", 2}}}};
        room["entities"] = {block("Floor", "materials/white.mat", {0, -0.25, 0}, {8, 0.5, 8}), block("Ceiling", "materials/white.mat", {0, 5.25, -2}, {9, 0.5, 4}),
                            block("Left", "materials/red.mat", {-4.25, 2.5, 0}, {0.5, 6, 8}), block("Right", "materials/white.mat", {4.25, 2.5, 0}, {0.5, 6, 8}),
                            block("Back", "materials/white.mat", {0, 2.5, -4.25}, {9, 6, 0.5}),
                            Json{{"name", "Sun"}, {"components", {{"Transform", {{"rotation", {-0.4617, 0, 0, 0.887}}}}, {"Light", {{"type", "Directional"}, {"intensity", 4}}}}}}};
        s.load(room);
        camera.position = {0, 2.5f, 3.5f};
        app_.renderer.settings.bounceLight = false;
        frames(6);
        const auto dark = shoot().color(0.4, 0.35, 0.6, 0.45);
        app_.renderer.settings.bounceLight = true;
        frames(300);
        const Picture lit = shoot();
        const auto wall = lit.color(0.4, 0.35, 0.6, 0.45);
        const auto left = lit.color(0.3, 0.4, 0.36, 0.5);
        std::printf("bounce light: back wall %.0f, was %.0f; next to the red wall %.0f %.0f %.0f\n", wall[1], dark[1], left[0], left[1], left[2]);
        check(dark[1] < 12 && wall[1] > 50, "light bounces into a room");
        // A lamp from far away throws the same light as the sun, so what bounces has to be the same as well.
        const Entity sun = s.find("Sun");
        const Vec3 along = rotate(s.transform(sun).rotation, Vec3{0, 0, 1});
        s.transform(sun).position = along * 200.0f;
        s.markDirty(sun);
        *s.get<Light>(sun) = {.type = Light::Spot, .intensity = 4 * 200 * 200, .range = 2000, .innerAngle = 10, .outerAngle = 12};
        s.pool<Light>().touch();
        app_.renderer.settings.bounceLight = false;
        frames(20);
        const auto unlit = shoot().color(0.4, 0.35, 0.6, 0.45);
        app_.renderer.settings.bounceLight = true;
        frames(300);
        const Picture lamp = shoot();
        show("bounce_lamp");
        const auto same = lamp.color(0.4, 0.35, 0.6, 0.45);
        const auto reddish = lamp.color(0.3, 0.4, 0.36, 0.5);
        std::printf("the same from a lamp: %.0f, was %.0f; next to the red wall %.0f %.0f %.0f\n", same[1], unlit[1], reddish[0], reddish[1], reddish[2]);
        check(unlit[1] < 12 && std::fabs(same[1] - wall[1]) < 12 && std::fabs(reddish[0] - left[0]) < 15 && std::fabs(reddish[1] - left[1]) < 15, "light of lamps bounces like that of the sun");
        // Gone with the lamp.
        s.get<Light>(sun)->intensity = 0;
        s.pool<Light>().touch();
        for (int i = 0; i < 5; ++i) {
            frames(60);
            std::printf("after %d frames without it: %.0f\n", (i + 1) * 60, shoot().color(0.4, 0.35, 0.6, 0.45)[1]);
        }
        check(shoot().color(0.4, 0.35, 0.6, 0.45)[1] < 12, "and goes out with it");
        s.transform(sun).position = {};
        s.markDirty(sun);
        *s.get<Light>(sun) = {.type = Light::Directional, .intensity = 4};
        s.pool<Light>().touch();
        frames(60);
        // A mirror for a floor shows the red wall above it, which the plain sky and the probes cannot.
        std::ofstream(root / "materials" / "mirror.mat") << R"({"baseColor":[0.9,0.9,0.9,1],"roughness":0.02,"metallic":1})";
        s.get<MeshRenderer>(s.find("Floor"))->material = "materials/mirror.mat";
        s.pool<MeshRenderer>().touch();
        frames(60);
        const auto mirrored = shoot().color(0.31, 0.58, 0.36, 0.65);
        app_.renderer.settings.reflections = false;
        frames(60);
        const auto without = shoot().color(0.31, 0.58, 0.36, 0.65);
        std::printf("reflections: %.0f %.0f %.0f, without %.0f %.0f %.0f\n", mirrored[0], mirrored[1], mirrored[2], without[0], without[1], without[2]);
        check(mirrored[0] - mirrored[1] > (without[0] - without[1]) + 10, "a mirror shows what is on screen");
        check(left[0] > left[1] * 1.1 && wall[0] < wall[1] * 1.15 + 20, "and carries the color of the walls");
        // A small red box, much smaller than what the probes know of, colors the floor in front of it.
        app_.renderer.settings.reflections = true;
        std::ofstream(root / "materials" / "small_red.mat") << R"({"baseColor":[0.8,0.05,0.04,1],"roughness":0.9})";
        std::ofstream(root / "materials" / "small_white.mat") << R"({"baseColor":[0.8,0.8,0.8,1],"roughness":0.9})";
        newScene();
        for (const char* name : {"Ground", "Box"}) {
            const bool ground = name[0] == 'G';
            const Entity e = s.create(name);
            s.add<MeshRenderer>(e) = MeshRenderer{"builtin:cube", ground ? "materials/small_white.mat" : "materials/small_red.mat"};
            s.transform(e).position = ground ? Vec3{0, -0.5f, 0} : Vec3{0, 0.2f, 0};
            s.transform(e).scale = ground ? Vec3{30, 1, 30} : Vec3{0.4f, 0.4f, 0.4f};
            s.markDirty(e);
        }
        if (const Entity above = s.find("Sun"); s.valid(above)) {
            s.transform(above).rotation = fromEuler(Vec3{-35, 15, 0});  // On the side that is seen.
            s.markDirty(above);
        }
        camera.position = Vec3{0, 0.9f, 1.3f};
        camera.yaw = 0;
        camera.pitch = -32;
        const auto redness = [&] {
            frames(90);
            const auto near = shoot().color(0.44, 0.46, 0.48, 0.48);
            return (near[0] - near[1]) / std::max(near[0], 1.0);
        };
        const double tinted = redness();
        show("fine_bounces");
        app_.renderer.settings.fineBounces = false;
        const double plain = redness();
        std::printf("floor next to a small red box: %.3f red, %.3f without fine bounces\n", tinted, plain);
        check(tinted > plain + 0.02, "small things throw their color on what is next to them");
        s.load(opened);
        camera.position = home;
        camera.yaw = yaw;
        camera.pitch = pitch;
        app_.renderer.settings = RenderSettings{};
        frames(4);
    }

    // Measuring leaves the settings alone, fitting changes them only when the budget asks for it.
    RenderSettings& settings = app_.renderer.settings;
    settings.bloom = true;
    settings.budgetMs = 100000;  // Software devices are slow.
    const Json quality = settings.save();
    showPanel("Optimizer");
    startMeasuring();
    for (int i = 0; i < 2000 && experimentStep_ >= 0; ++i) frames(1);
    check(experimentStep_ < 0 && settings.save() == quality, "measuring restores the settings");
    fitBudget();
    check(settings.save() == quality, "nothing changes when the budget is met");
    // Lavapipe and other software devices may report no usable time, so plant the numbers.
    measuredBase_ = 10;
    for (Experiment& e : experiments_) {
        e.saving = 1;
        e.noise = 0;
    }
    settings.budgetMs = 9;
    fitBudget();
    check(settings.renderScale < 0.9f && settings.lodPixelError == 2 && settings.shadowResolution > 1024 && settings.bloom && settings.shadows, "the least visible savings go first");
    project_.render = settings.save();
    check(project_.save(), "save the quality settings");
    settings = RenderSettings{};

    // Every template opens and runs.
    saveScene("scenes/main.scene");
    openHub();
    frames(3);
    check(hub_ && templates_.size() >= 4, "the hub lists the templates");
    hub_ = false;
    for (const Template& t : std::vector<Template>(templates_)) {
        if (t.id.empty()) continue;
        check(createProject(root / t.id, "Copy of " + t.id, t.id), ("create from template " + t.id).c_str());
        check(project_.name == "Copy of " + t.id && s.entityCount() > 10, "the template has contents");
        runAudit();
        check(audit_.findings.empty(), "the template passes the scene check");
        const Json fresh = s.save();
        play();
        frames(60);
        check(world_.scripts.errors() == 0, "the template runs without script errors");
        stop();
        frames(2);
        check(s.save() == fresh, "the template is unchanged after playing");
    }
    check(openProject(root) && settings.lodPixelError == 2, "quality settings come back with the project");

    // A session that ends before the panels are arranged leaves no layout, and a broken one repairs itself.
    const auto arranged = [] {
        const ImGuiWindow* w = ImGui::FindWindowByName("Viewport");
        return w != nullptr && w->DockIsActive && w->Size.x > ImGui::GetMainViewport()->Size.x * 0.4f;
    };
    for (auto& [name, open] : panels_) open = false;  // As left behind by someone who closed the pile.
    settingsDirectory_ = (root / "settings").string() + "/";
    fs::create_directories(settingsDirectory_);
    layoutReady_ = false;
    saveSettings();
    check(!fs::exists(settingsDirectory_ + "layout.ini"), "no layout is saved before there is one");
    std::ofstream(settingsDirectory_ + "layout.ini") << "[Window][Viewport]\nPos=60,60\nSize=120,50\n\n[Window][Other]\nDockId=0x00000001,0\n";
    loadSettings();
    frames(5);
    check(arranged(), "a broken layout is replaced");
    saveSettings();
    layoutReset_ = false;
    loadSettings();
    check(layoutReady_ && !layoutReset_, "a good layout is kept");
    frames(3);
    check(arranged(), "the kept layout is arranged");
    for (auto& [name, open] : panels_) open = false;
    runAction("Reset layout");
    frames(5);
    check(arranged(), "resetting the layout brings closed panels back");

    // The editor dies with unsaved work, and the next one offers it.
    {
        openScene("scenes/land.scene");
        const std::string base = recoveryBase();
        const auto written = [&](bool there) {
            for (int i = 0; i < 200 && fs::exists(base + ".json") != there; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            return fs::exists(base + ".json") == there;
        };
        // Leaves the file as it would be after a crash of that process.
        const auto crash = [&](int process) {
            { const std::lock_guard lock(keeper_->mutex); }
            std::ifstream in(base + ".json");
            Json j = Json::parse(in);
            in.close();
            j["process"] = process;
            if (process > 0) j["boot"] = programs::mark(process);
            std::ofstream(base + ".json") << j.dump();
            hasKept_ = false;
        };
        frames(2);
        check(written(false), "nothing is kept of a saved scene");
        const Json saved = s.save();
        createEntity("Unsaved", {});
        const Entity land = s.pool<Terrain>().entities()[0];
        TerrainAsset* t = world_.assets.terrain(s.get<Terrain>(land)->file);
        beginStroke(*t);
        for (int i = 0; i < 10; ++i) brushAt(*t, land, Vec3{5, 0, 5}, TerrainBrush::Raise, 0.05f);
        endStroke(*t, "Raise");
        const std::vector<float> raised = t->heights;
        frames(2);
        check(!fs::exists(base + ".json"), "unsaved work is not kept in every frame");
        play();
        check(written(true), "unsaved work is kept before the game starts");
        stop();
        std::string why;
        const int other = programs::start({(fs::path(App::executableDirectory()) / (std::string("orange_player") + programs::kSuffix)).string(), root.string(), "--headless", "--frames=2000000000"}, (root / "other.log").string(), why);
        check(other != 0 && programs::running(other) && !programs::ended(other), "another program starts");
        crash(other);
        check(openProject(root) && kept_ == nullptr, "the work of another editor that still runs is left alone");
        programs::stop(other);
        check(programs::wait(other) != 0 && !programs::running(other), "and stops");
        crash(-1);
        world_.assets.reloadTerrain(t->name);
        dirtyTerrains_.clear();
        check(t->heights != raised && openProject(root) && kept_ != nullptr, "lost work is found");
        frames(3);
        check(dialog_ == Dialog::Recover, "lost work is offered");
        dialog_ = Dialog::None;
        check(restoreWork() && s.find("Unsaved") != kNoEntity && t->heights == raised && scenePath_ == "scenes/land.scene" && undo_.size() != savedAt_, "lost work is restored");
        frames(3);
        check(fs::exists(base + ".json") && dialog_ == Dialog::None, "it stays kept until it is saved");
        saveScene("scenes/land.scene");
        frames(2);
        check(written(false) && !fs::exists(base + "-0.terrain"), "saving ends that");
        s.load(saved);
        createEntity("Again", {});
        nextKeep_ = 0;
        frames(2);
        check(written(true), "unsaved work is kept after a while");
        savedAt_ = undo_.size();
        frames(2);
        check(written(false), "discarding takes it away");
        openScene("scenes/main.scene");
    }
    settingsDirectory_.clear();

    // Modeling, with the mouse and the keys that somebody would use.
    {
        newScene();
        frames(3);
        for (const char* name : {"Light", "Floor", "Ground", "Camera"}) {
            if (const Entity e = s.find(name); e != kNoEntity && std::string(name) != "Light") s.destroy(e);
        }
        undo_.clear();
        savedAt_ = 0;
        gridVisible = showStats_ = snap_ = false;
        gizmo_ = 0;
        ImGuiIO& io = ImGui::GetIO();
        ImVec2 mouse = viewportOrigin_;
        const auto run = [&](int n) {
            for (int i = 0; i < n; ++i) {
                io.AddMousePosEvent(mouse.x, mouse.y);
                frames(1);
            }
        };
        const auto key = [&](ImGuiKey k, ImGuiKey with = ImGuiKey_None) {
            if (with != ImGuiKey_None) io.AddKeyEvent(with, true);
            io.AddKeyEvent(k, true);
            run(2);
            io.AddKeyEvent(k, false);
            if (with != ImGuiKey_None) io.AddKeyEvent(with, false);
            run(2);
        };
        const auto press = [&](bool down, int which = 0) {
            io.AddMouseButtonEvent(which, down);
            run(3);
        };
        const auto click = [&](const ImVec2& place, int times = 1) {
            mouse = place;
            run(2);
            for (int i = 0; i < times; ++i) {
                io.AddMouseButtonEvent(0, true);
                run(i + 1 < times ? 1 : 2);
                io.AddMouseButtonEvent(0, false);
                run(i + 1 < times ? 1 : 2);
            }
            // The next one is not meant as a second click of this one.
            mouse.x += 40;
            run(1);
            mouse.x -= 40;
            for (int i = 0; i < 40 && ImGui::GetTime() - io.MouseClickedTime[0] < static_cast<double>(io.MouseDoubleClickTime) + 0.02; ++i) frames(2);
        };
        const auto onScreen = [&](const Vec3& p) {
            const Vec4 c = gizmoProjection(60, viewportSize_.x / viewportSize_.y) * SceneRenderer::viewMatrix(editorView()) * Vec4{p.x, p.y, p.z, 1};
            return ImVec2(viewportOrigin_.x + (c.x / c.w * 0.5f + 0.5f) * viewportSize_.x, viewportOrigin_.y + (0.5f - c.y / c.w * 0.5f) * viewportSize_.y);
        };
        const auto look = [&] {
            camera.yaw = 30;
            camera.pitch = -30;
            camera.focus = 9;
            camera.position = Vec3{0, 1, 0} - rotate(camera.rotation(), Vec3{0, 0, -1}) * camera.focus;
            run(2);
        };
        runAction("Reset layout");
        focusPanel("Viewport");
        run(6);
        // Made, changed afterwards, undone and made again: one step.
        ModelStep making;
        making.kind = ModelStep::Make;
        const Entity box = createShape("Crate", making);
        const std::uint64_t id = s.info(box).uuid;
        s.transform(box).position = {};
        s.markDirty(box);
        run(2);
        const std::string file = s.get<MeshRenderer>(box)->mesh;
        const auto shape = [&]() -> const PolyMesh& { return world_.assets.shape(file)->mesh; };
        check(file == "shapes/crate.shape" && shape().faces.size() == 6 && undo_.size() == 1 && stepAdjustable(), "make a shape");
        modelStep_.recipe.size = {2, 3, 2};
        adjustStep();
        check(undo_.size() == 1 && std::fabs(shape().volume() - 12) < 0.01f, "change its size afterwards");
        modelStep_.recipe.size = {2, 2, 2};
        adjustStep();
        undo();
        run(2);
        check(s.findUuid(id) == kNoEntity, "undo making a shape");
        redo();
        run(2);
        check(s.valid(s.findUuid(id)) && std::fabs(shape().volume() - 8) < 0.01f, "redo making a shape");
        const Entity crate = s.findUuid(id);
        s.transform(crate).position = {};
        s.markDirty(crate);
        select(crate);
        look();

        const ImVec2 top = onScreen({0, 2, 0});
        mouse = top;
        run(2);
        key(ImGuiKey_Tab);
        check(modelActive(), "Tab starts editing parts");
        click(top);
        check(picked_.faces.size() == 1 && shape().normal(picked_.faces[0]).y > 0.99f, "pick a face");
        key(ImGuiKey_T);
        check(modelLive_, "extrude follows the mouse");
        mouse = ImVec2(top.x, top.y - 80);
        run(3);
        const float live = shape().volume();
        show("model_extrude");
        press(true);
        press(false);
        check(!modelLive_ && live > 9 && std::fabs(shape().volume() - live) < 0.01f && shape().faces.size() == 10 && shape().closed() && undo_.back().label == "Extrude", "extrude a face with the mouse");
        modelStep_.amount = 1;
        adjustStep();
        check(std::fabs(shape().volume() - 12) < 0.01f, "change the distance afterwards");
        key(ImGuiKey_Z, ImGuiMod_Ctrl);
        check(std::fabs(shape().volume() - 8) < 0.01f && modelActive() && picked_.faces.size() == 1, "undo extruding");
        key(ImGuiKey_I);
        mouse = ImVec2(mouse.x + 50, mouse.y);
        run(3);
        press(true, 1);
        press(false, 1);
        check(!modelLive_ && shape().faces.size() == 6, "right click cancels a tool");
        key(ImGuiKey_Escape);
        check(picked_.empty() && modelActive(), "Escape picks nothing");

        key(ImGuiKey_2);
        click(onScreen({0, 2, 1}));
        check(picked_.edges.size() == 1, "pick an edge");
        const ImVec2 start = mouse;
        key(ImGuiKey_B);
        mouse = ImVec2(start.x + 50, start.y);
        run(2);
        io.AddMouseWheelEvent(0, 1);
        run(2);
        io.AddMouseWheelEvent(0, 1);
        run(2);
        press(true);
        press(false);
        show("model_bevel");
        check(modelStep_.count == 3 && picked_.faces.size() == 3 && shape().closed() && shape().volume() < 7.99f, "round an edge with the wheel for more steps");
        key(ImGuiKey_Z, ImGuiMod_Ctrl);
        click(onScreen({1, 1, 1}));
        key(ImGuiKey_C);
        press(true);
        press(false);
        check(shape().faces.size() == 10 && picked_.edges.size() == 4 && std::fabs(shape().volume() - 8) < 0.01f, "cut a loop");
        key(ImGuiKey_Backspace);
        check(shape().faces.size() == 6, "and dissolve it");
        key(ImGuiKey_1);
        click(onScreen({1, 2, 1}));
        check(picked_.points.size() == 1, "pick a point");
        key(ImGuiKey_3);

        // The handles of the move tool, and Shift to grow something.
        gizmo_ = 1;
        for (const bool grow : {false, true}) {
            click(onScreen({0, 2, 0}));
            check(picked_.faces.size() == 1, "pick a face again");
            const ImVec2 c = onScreen({0, 2, 0}), up = onScreen({0, 2.5f, 0});
            const float l = std::hypot(up.x - c.x, up.y - c.y);
            const ImVec2 way((up.x - c.x) / l, (up.y - c.y) / l);
            mouse = ImVec2(c.x + way.x * 45, c.y + way.y * 45);
            run(3);
            if (grow) io.AddKeyEvent(ImGuiMod_Shift, true);
            press(true);
            for (int i = 0; i < 5; ++i) {
                mouse = ImVec2(mouse.x + way.x * 10, mouse.y + way.y * 10);
                run(1);
            }
            press(false);
            if (grow) io.AddKeyEvent(ImGuiMod_Shift, false);
            run(2);
            check(shape().volume() > 8.3f && shape().closed() && shape().faces.size() == (grow ? 10u : 6u), grow ? "Shift and drag grows a new part" : "drag a face");
            undo();
            run(2);
            check(std::fabs(shape().volume() - 8) < 0.01f, "undo dragging");
        }
        gizmo_ = 0;
        // A box around everything, seen and through.
        mouse = ImVec2(viewportOrigin_.x + 30, viewportOrigin_.y + 30);
        run(2);
        for (const bool through : {false, true}) {
            modelXray_ = through;
            mouse = ImVec2(viewportOrigin_.x + 30, viewportOrigin_.y + 30);
            run(1);
            press(true);
            mouse = ImVec2(viewportOrigin_.x + viewportSize_.x - 130, viewportOrigin_.y + viewportSize_.y - 30);
            run(3);
            press(false);
            check(picked_.faces.size() == (through ? 6u : 3u), through ? "a box picks through" : "a box picks what is seen");
        }
        modelXray_ = false;

        // A line from edge to edge.
        picked_.clear();
        runAction("Cut along a line");
        click(onScreen({0, 2, 1}));
        mouse = onScreen({0.5f, 0.6f, 1});
        run(2);
        show("model_cut");
        click(onScreen({0, 0, 1}));
        check(modelTool_ == 0 && shape().faces.size() >= 8 && shape().closed() && std::fabs(shape().volume() - 8) < 0.01f, "cut along a line");
        undo();

        // A second material becomes a part of its own, and looks like it.
        click(onScreen({0, 2, 0}));
        const Picture plain = shoot();
        std::ofstream(root / "materials/glow.mat") << R"({"baseColor": [0, 1, 0, 1], "emissive": [0, 1, 0], "emissiveStrength": 2})";
        setFaceMaterial("materials/glow.mat");
        run(3);
        check(shape().slots() == 2 && s.transform(crate).children.size() == 1 && faceMaterial() == "materials/glow.mat" && shoot().difference(plain) > 0.01, "a face with its own material");
        runAction("Select all");
        check(picked_.faces.size() == shape().faces.size() && selection_.size() == 1, "select all parts");
        key(ImGuiKey_Escape);
        key(ImGuiKey_Escape);
        check(!modelActive() && selected(crate), "Escape leaves");
        runAction("Select all");
        check(std::none_of(selection_.begin(), selection_.end(), [&](Entity e) { return s.info(e).transient; }), "select all leaves out hidden parts");
        select(crate);
        float distance = 1e9f;
        check(pick(Vec3{0, 9, 0}, Vec3{0, -1, 0}, &distance) == crate && std::fabs(distance - 7) < 0.01f, "clicking the part selects the object");

        // Objects that share a shape, and booleans.
        duplicateSelection();
        const Entity twin = primary();
        check(s.get<MeshRenderer>(twin)->mesh == file, "a copy shares the shape");
        runAction("Make shape its own");
        check(s.get<MeshRenderer>(twin)->mesh != file && world_.assets.shape(s.get<MeshRenderer>(twin)->mesh)->mesh.save() == shape().save(), "until it gets its own");
        s.transform(twin).position = {1, 1, 1};
        s.markDirty(twin);
        const std::uint64_t other = s.info(twin).uuid;
        select(twin);
        select(crate, true);
        runAction("Subtract shapes");
        run(2);
        check(s.findUuid(other) == kNoEntity && std::fabs(shape().volume() - 7) < 0.01f && shape().closed(), "subtract one object from another");
        undo();
        run(2);
        check(s.findUuid(other) != kNoEntity && std::fabs(shape().volume() - 8) < 0.01f, "undo subtracting");
        s.destroy(s.findUuid(other));

        // A mesh that is turned into a shape looks the same.
        s.destroy(s.findUuid(id));
        select(kNoEntity);
        const Entity ball = s.create("Ball");
        s.add<MeshRenderer>(ball).mesh = "builtin:sphere";
        s.transform(ball).position = {0, 1, 0};
        s.transform(ball).scale = {3, 3, 3};
        s.markDirty(ball);
        for (int i = 0; i < 20; ++i) run(1);
        const Picture smooth = shoot();
        check(turnIntoShape(ball) && AssetLibrary::isShape(s.get<MeshRenderer>(ball)->mesh), "turn a mesh into a shape");
        select(kNoEntity);
        for (int i = 0; i < 20; ++i) run(1);
        const double changed = shoot().difference(smooth);
        std::printf("a sphere as a shape: %.3f%% of the picture differs\n", changed * 100);
        check(changed < 0.002, "it looks the same");

        // Draw a footprint, and put something on it. Everything is saved with the scene.
        s.destroy(ball);
        runAction("Draw a footprint");
        for (const Vec3& p : {Vec3{-2, 0, -2}, Vec3{-2, 0, 2}, Vec3{2, 0, 2}, Vec3{2, 0, 0}, Vec3{0, 0, 0}, Vec3{0, 0, -2}, Vec3{-2, 0, -2}}) click(onScreen(p));
        const Entity block = primary();
        run(3);
        show("model_drawn");
        const std::string house = s.valid(block) && s.get<MeshRenderer>(block) != nullptr ? s.get<MeshRenderer>(block)->mesh : "";
        {
            const std::vector<Entity> picked = selection_;
            std::string why;
            check(saveModel("models/house.glb", why) && why.empty() && world_.assets.importModel("models/house.glb").is_object(), "save a shape as a model");
            selection_ = picked;
            fs::remove(root / "models" / "house.glb");
        }
        check(AssetLibrary::isShape(house) && std::fabs(world_.assets.shape(house)->mesh.volume() - 36) < 0.01f && world_.assets.shape(house)->mesh.faces.size() == 8, "draw a footprint");
        const Entity weight = s.create("Weight");
        s.transform(weight).position = {-1, 5, 0};
        s.add<Collider>(weight).shape = Collider::Sphere;
        s.add<RigidBody>(weight);
        const std::uint64_t weightId = s.info(weight).uuid;
        play();
        for (int i = 0; i < 240; ++i) world_.tick();
        check(std::fabs(s.transform(s.findUuid(weightId)).position.y - 3.5f) < 0.05f, "things rest on a shape");
        stop();
        check(!fs::exists(root / house) && saveScene("scenes/shapes.scene") && fs::exists(root / house) && dirtyShapes_.count(house) == 0 && !fs::exists(root / file), "only shapes in use are saved");
        const Json kept = world_.assets.shape(house)->save();
        check(renameAsset(house, "shapes/house.shape", trouble) && s.find("Block") != kNoEntity && s.get<MeshRenderer>(s.find("Block"))->mesh == "shapes/house.shape", "rename a shape");
        newScene();
        check(openScene("scenes/shapes.scene") && world_.assets.shape("shapes/house.shape") != nullptr && world_.assets.shape("shapes/house.shape")->save() == kept, "open it again");
        select(s.find("Block"));
        setModeling(true);
        run(2);
        check(changeShape("Round", [](ShapeState& x) { x.mesh.rounder(1); return true; }) && world_.assets.shape("shapes/house.shape")->save() != kept, "change it again");
        openScene("scenes/shapes.scene");
        check(world_.assets.shape("shapes/house.shape")->save() == kept && dirtyShapes_.empty(), "opening without saving forgets that");

        // Sculpting: a stroke is one step, whatever it goes over.
        newScene();
        s.destroy(s.find("Floor"));
        ModelStep clay;
        clay.kind = ModelStep::Make;
        const Entity lump = createShape("Clay", clay);
        const std::uint64_t lumpId = s.info(lump).uuid;
        s.transform(lump).position = {};
        s.markDirty(lump);
        for (int i = 0; i < 5; ++i) runAction("Finer everywhere");
        select(lump);
        setModeling(true);
        look();
        const std::string clayFile = s.get<MeshRenderer>(lump)->mesh;
        const auto body = [&]() -> const PolyMesh& { return world_.assets.shape(clayFile)->mesh; };
        const auto shown = [&]() -> const MeshAsset& { return world_.assets.meshes()[static_cast<std::size_t>(world_.assets.mesh(clayFile))]; };
        check(body().faces.size() == 6144 && body().closed(), "finer everywhere");
        runAction("Sculpt");
        run(2);
        check(modelTool_ == 3 && shown().lods.size() == 1, "start sculpting");
        const float unworked = body().volume();
        const std::size_t steps = undo_.size();
        sculptBrush_ = {};
        sculptBrush_.strength = 1;
        mouse = onScreen({-0.5f, 2, 0});
        run(2);
        press(true);
        for (int i = 0; i < 12; ++i) {
            mouse = onScreen({-0.5f + static_cast<float>(i) * 0.08f, 2, 0});
            run(2);
        }
        show("sculpt");
        press(false);
        const float raised = body().volume();
        check(raised > unworked + 0.005f && undo_.size() == steps + 1 && body().closed(), "a brush raises the surface");
        undo();
        run(2);
        check(std::fabs(body().volume() - unworked) < 1e-4f && modelTool_ == 3, "undo a stroke");
        redo();
        run(2);
        check(std::fabs(body().volume() - raised) < 1e-4f, "redo a stroke");
        // Shift lowers, and what is shown is what is there.
        mouse = onScreen({0.5f, 2, 0.5f});
        run(2);
        io.AddKeyEvent(ImGuiMod_Shift, true);
        press(true);
        run(20);
        press(false);
        io.AddKeyEvent(ImGuiMod_Shift, false);
        run(2);
        check(body().volume() < raised - 0.001f && undo_.size() == steps + 2, "Shift lowers it");
        sculptBrush_.mode = SculptBrush::Grab;
        const float lowered = body().volume();
        const ImVec2 corner = onScreen({-0.9f, 1.95f, 0.9f});
        mouse = corner;
        run(2);
        press(true);
        mouse = ImVec2(corner.x - 60, corner.y - 40);
        run(3);
        press(false);
        check(std::fabs(body().volume() - lowered) > 0.005f && undo_.size() == steps + 3, "pull at it");
        sculptRefine_ = true;
        const std::size_t few = body().faces.size();
        mouse = onScreen({0, 2, 0});
        run(2);
        press(true);
        press(false);
        check(body().faces.size() > few + 50 && body().faces.size() < few * 2 && body().closed() && undo_.size() == steps + 4, "finer with the brush");
        undo();
        run(2);
        check(body().faces.size() == few, "undo making it finer");
        sculptRefine_ = false;
        show("sculpted");
        key(ImGuiKey_V);
        check(modelTool_ == 0 && shown().lods.size() > 1, "detail levels come back afterwards");
        runAction("Unwrap");
        run(2);
        const auto laid = [&] { return std::all_of(body().faces.begin(), body().faces.end(), [](const PolyFace& f) { return f.uv.size() == f.points.size(); }); };
        check(laid() && undo_.size() == steps + 4, "unwrap it");
        // The pieces, by hand.
        showPanel("Picture layout");
        picked_.clear();
        modeling_ = false;
        mouse = ImVec2(-1, -1);
        run(6);
        {
            const auto there = [&](const Vec2& p) { return ImVec2(picture_.origin.x + picture_.room.x * 0.5f + (p.x - picture_.center.x) * picture_.zoom, picture_.origin.y + picture_.room.y * 0.5f + (p.y - picture_.center.y) * picture_.zoom); };
            const auto boxOf = [&](const std::vector<int>& which) {
                Vec2 lo{9, 9}, hi{-9, -9};
                for (const int f : which) {
                    for (const Vec2& uv : body().faces[static_cast<std::size_t>(f)].uv) {
                        lo = {std::min(lo.x, uv.x), std::min(lo.y, uv.y)};
                        hi = {std::max(hi.x, uv.x), std::max(hi.y, uv.y)};
                    }
                }
                return std::make_pair(lo, hi);
            };
            const auto dragTo = [&](const Vec2& from, const Vec2& to) {
                mouse = there(from);
                run(2);
                press(true);
                mouse = ImVec2((there(from).x + there(to).x) * 0.5f, (there(from).y + there(to).y) * 0.5f);
                run(2);
                mouse = there(to);
                run(2);
                press(false);
                run(2);
            };
            check(picture_.zoom > 0 && picture_.room.y > 60, "the picture layout is there");
            const std::vector<std::vector<int>> pieces = body().pieces();
            const std::vector<int> piece = *std::max_element(pieces.begin(), pieces.end(), [](const auto& a, const auto& b) { return a.size() < b.size(); });
            Vec2 on{};
            for (const Vec2& uv : body().faces[static_cast<std::size_t>(piece[0])].uv) on = {on.x + uv.x, on.y + uv.y};
            const float corners = static_cast<float>(body().faces[static_cast<std::size_t>(piece[0])].uv.size());
            on = {on.x / corners, on.y / corners};
            const std::size_t done = undo_.size();
            const auto [low1, high1] = boxOf(piece);
            dragTo(on, {on.x + 0.25f, on.y - 0.125f});
            check(picked_.mode == PolySelection::Faces && picked_.faces == piece, "click a piece of the picture");
            const auto [low2, high2] = boxOf(piece);
            check(std::fabs(low2.x - low1.x - 0.25f) < 0.01f && std::fabs(low2.y - low1.y + 0.125f) < 0.01f && undo_.size() == done + 1, "move it");
            dragTo(high2, {high2.x + (high2.x - low2.x), high2.y});
            const auto [low3, high3] = boxOf(piece);
            check(std::fabs(high3.x - low3.x - 2 * (high1.x - low1.x)) < 0.03f && std::fabs(low3.x - low2.x) < 0.001f && undo_.size() == done + 2, "make it larger");
            show("picture_layout");
            runAction("Undo");
            runAction("Undo");
            run(2);
            check(std::fabs(boxOf(piece).first.x - low1.x) < 1e-5f && undo_.size() == done, "undo both");
            picture_.strain = picture_.points = true;
            run(3);
            const Vec2 point = body().faces[static_cast<std::size_t>(piece[0])].uv[0];
            picture_.center = point;  // These faces are small.
            picture_.zoom = 2000;
            run(2);
            dragTo(point, {point.x + 0.05f, point.y});
            check(std::fabs(body().faces[static_cast<std::size_t>(piece[0])].uv[0].x - point.x - 0.05f) < 0.004f && undo_.size() == done + 1, "move a point of it");
            show("picture_strain");
            undo();
            picture_.strain = picture_.points = false;
            check(saveLayout(s.get<MeshRenderer>(primary())->mesh, "textures/layout.png", 256) && fs::file_size(root / "textures" / "layout.png") > 300, "save its lines");
            fs::remove(root / "textures" / "layout.png");
            panels_["Picture layout"] = false;
            mouse = ImVec2(-1, -1);
            run(2);
        }
        runAction("Lay everything by size");
        check(!laid(), "lay it by size again");
        undo();
        check(laid() && s.valid(s.findUuid(lumpId)), "undo that");

        // Somebody with bones, by hand.
        {
            setModeling(false);
            s.destroy(s.findUuid(lumpId));
            const auto cubeOf = [](const Vec3& lo, const Vec3& hi) {
                PolyMesh m = make(PolyRecipe{});
                Vec3 a = m.points[0], b = a;
                for (const Vec3& p : m.points) a = minVec(a, p), b = maxVec(b, p);
                for (Vec3& p : m.points) p = lo + Vec3{(p.x - a.x) / (b.x - a.x) * (hi.x - lo.x), (p.y - a.y) / (b.y - a.y) * (hi.y - lo.y), (p.z - a.z) / (b.z - a.z) * (hi.z - lo.z)};
                PolySelection every;
                for (int f = 0; f < 6; ++f) every.faces.push_back(f);
                m.subdivide(every, 3);
                return m;
            };
            PolyMesh figure = cubeOf({-0.22f, 0.9f, -0.12f}, {0.22f, 1.5f, 0.12f});
            for (const auto& [lo, hi] : {std::pair{Vec3{-0.85f, 1.38f, -0.06f}, Vec3{-0.2f, 1.49f, 0.06f}}, std::pair{Vec3{0.2f, 1.38f, -0.06f}, Vec3{0.85f, 1.49f, 0.06f}}, std::pair{Vec3{-0.19f, 0, -0.08f}, Vec3{-0.03f, 0.95f, 0.08f}},
                                         std::pair{Vec3{0.03f, 0, -0.08f}, Vec3{0.19f, 0.95f, 0.08f}}, std::pair{Vec3{-0.13f, 1.46f, -0.13f}, Vec3{0.13f, 1.8f, 0.13f}}}) figure = combine(figure, cubeOf(lo, hi), Combine::Add);
            const Entity man = createShape("Man", ModelStep{.kind = ModelStep::Make, .recipe = {}, .outline = {}});
            const std::uint64_t manId = s.info(man).uuid;
            const std::string manFile = s.get<MeshRenderer>(man)->mesh;
            s.transform(man).position = {};
            s.markDirty(man);
            select(man);
            changeShape("Figure", [&](ShapeState& now) { return now.mesh = figure, true; });
            camera.yaw = 150;
            camera.pitch = -8;
            camera.focus = 4.2f;
            camera.position = Vec3{0, 1, 0} - rotate(camera.rotation(), Vec3{0, 0, -1}) * camera.focus;
            const auto bones = [&]() -> const ShapeBones& { return world_.assets.shape(manFile)->bones; };
            const auto mesh = [&]() -> const MeshAsset& { return world_.assets.meshes()[static_cast<std::size_t>(world_.assets.mesh(manFile))]; };
            const auto startOf = [&](const char* name) { return bones().bones[static_cast<std::size_t>(bones().find(name))].from; };
            const auto endAt = [&](const char* name) { return bones().bones[static_cast<std::size_t>(bones().find(name))].to; };
            const auto pull = [&](const ImVec2& from, const ImVec2& to) {
                mouse = from;
                run(3);
                press(true);
                mouse = ImVec2((from.x + to.x) * 0.5f, (from.y + to.y) * 0.5f);
                run(2);
                mouse = to;
                run(3);
                press(false);
                run(3);
            };
            gizmo_ = 0;
            const std::size_t first = undo_.size();
            runAction("Add a skeleton");
            run(4);
            check(bones().bones.size() == 21 && s.get<Animator>(man) != nullptr && s.get<Animator>(man)->rig == manFile && !mesh().skin.empty() && undo_.size() == first + 1, "add a skeleton");
            check(modelTool_ == kPlaceBones && world_.assets.rig(manFile) != nullptr, "and place it");
            runAction("Undo");
            run(3);
            check(bones().empty() && s.get<Animator>(s.findUuid(manId)) == nullptr && mesh().skin.empty() && modelTool_ == 0, "undo it");
            runAction("Redo");
            run(3);
            check(bones().bones.size() == 21 && s.get<Animator>(s.findUuid(manId)) != nullptr, "redo it");
            runAction("Place bones");
            gizmo_ = 0;
            run(3);
            show("bones_place");

            // An elbow goes down, and the other one with it.
            const Vec3 elbow = endAt("LeftUpperArm");
            const ImVec2 was = onScreen(elbow);
            pull(was, ImVec2(was.x, was.y + 20));
            check(endAt("LeftUpperArm").y < elbow.y - 0.02f && std::fabs(startOf("LeftLowerArm").y - endAt("LeftUpperArm").y) < 1e-5f, "drag the end of a bone");
            check(std::fabs(endAt("RightUpperArm").y - endAt("LeftUpperArm").y) < 1e-4f && std::fabs(endAt("RightUpperArm").x + endAt("LeftUpperArm").x) < 1e-4f && undo_.size() == first + 2, "the other side follows");
            runAction("Undo");
            run(2);
            check(std::fabs(endAt("LeftUpperArm").y - elbow.y) < 1e-5f, "undo moving it");
            // A new one, out of the hand.
            io.AddKeyEvent(ImGuiMod_Shift, true);
            const ImVec2 tip = onScreen(endAt("LeftHand"));
            pull(tip, ImVec2(tip.x, tip.y + 30));
            io.AddKeyEvent(ImGuiMod_Shift, false);
            run(2);
            check(bones().bones.size() == 23 && bones().find("LeftHand2") > 0 && bones().find("RightHand2") > 0 && bones().bones[static_cast<std::size_t>(rig_.bone)].name == "LeftHand2", "grow a bone");
            runAction("Undo");
            run(2);
            check(bones().bones.size() == 21, "undo that as one step");

            // A wrist is pulled up, and becomes a key.
            showPanel("Clips");
            runAction("Pose");
            gizmo_ = 0;
            run(4);
            changeBones("New clip", [](ShapeState& now) { return now.bones.clips.push_back({"Wave", 1, true, true, {}}), true; });
            rig_.clip = 0;
            rig_.time = 0.5f;
            run(3);
            const ImVec2 palm = onScreen((startOf("LeftHand") + endAt("LeftHand")) * 0.5f);
            const Vec3 rest = startOf("LeftHand");
            pull(palm, ImVec2(palm.x, palm.y - 90));
            std::vector<Mat4> nodes;
            bones().place(rig_.pose, nodes);
            const Vec3 lifted = translationOf(nodes[static_cast<std::size_t>(bones().find("LeftHand"))]);
            check(lifted.y > rest.y + 0.2f && bones().clips[0].tracks.size() >= 2, "pull a hand");
            check(world_.animation.held.size() == 1, "and see it");
            show("bones_pose");
            rig_.time = 0;
            run(3);
            bones().place(rig_.pose, nodes);
            keyPose("Set key", {bones().find("LeftUpperArm"), bones().find("LeftLowerArm"), bones().find("LeftHand")});
            check(bones().clips[0].tracks[0].keys.size() == 2, "a key for the beginning");
            rig_.playing = true;
            run(8);
            check(rig_.time > 0, "play the clip");
            rig_.playing = false;

            runAction("Paint skin");
            rig_.bone = bones().find("Head");
            rig_.radius = 0.12f;
            rig_.strength = 1;
            run(3);
            const auto much = [&] {
                float sum = 0;
                for (const PolyWeights& pw : world_.assets.shape(manFile)->mesh.weights) sum += pw.of(rig_.bone);
                return sum;
            };
            const float had = much();
            const ImVec2 chest = onScreen({0, 1.2f, -0.12f});
            pull(chest, ImVec2(chest.x + 20, chest.y));
            show("bones_skin");
            check(much() > had + 0.2f && undo_.back().label == "Paint skin", "paint which bone holds the chest");
            runAction("Undo");
            run(2);
            check(std::fabs(much() - had) < 1e-3f, "undo painting");

            // Modeling goes on after that.
            rig_.bone = -1;
            runAction("Paint skin");
            check(modelTool_ == 0, "back to parts");
            const std::size_t points = world_.assets.shape(manFile)->mesh.points.size();
            changeShape("Finer", [](ShapeState& now) {
                PolySelection every;
                for (int f = 0; f < static_cast<int>(now.mesh.faces.size()); ++f) every.faces.push_back(f);
                return now.mesh.subdivide(every, 1);
            });
            check(world_.assets.shape(manFile)->mesh.weights.size() == world_.assets.shape(manFile)->mesh.points.size() && world_.assets.shape(manFile)->mesh.points.size() > points * 2, "finer, with its skin");
            s.get<Animator>(s.findUuid(manId))->clip = "Wave";
            play();
            frames(20);
            Mat4 now;
            check(world_.animation.held.empty() && world_.animation.boneTransform(s, world_.assets, s.findUuid(manId), "LeftHand", now) && translationOf(now).y > rest.y + 0.03f, "it waves in the game");
            stop();
            run(3);
            select(s.findUuid(manId));
            run(2);
            setModeling(true);
            setRigTool(kPlaceBones);
            run(2);
            runAction("Remove all bones");
            run(2);
            check(bones().empty() && world_.assets.shape(manFile)->mesh.weights.empty() && s.get<Animator>(s.findUuid(manId)) == nullptr, "take all bones away");
            panels_["Clips"] = false;
            run(2);
        }
        sculptBrush_ = {};
        openScene("scenes/shapes.scene");
        mouse = ImVec2(-1, -1);
        run(2);
        openScene("scenes/main.scene");
    }

    // Nodes, by hand.
    {
        newScene();
        frames(3);
        std::ofstream(root / "materials" / "hand.mat") << "{}";
        ImGuiIO& io = ImGui::GetIO();
        ImVec2 mouse(-1, -1);
        const auto run = [&](int n) {
            for (int i = 0; i < n; ++i) {
                io.AddMousePosEvent(mouse.x, mouse.y);
                frames(1);
            }
        };
        const auto press = [&](bool down, int which = 0) {
            io.AddMouseButtonEvent(which, down);
            run(2);
        };
        const auto key = [&](ImGuiKey k, ImGuiKey with = ImGuiKey_None) {
            if (with != ImGuiKey_None) io.AddKeyEvent(with, true);
            io.AddKeyEvent(k, true);
            run(2);
            io.AddKeyEvent(k, false);
            if (with != ImGuiKey_None) io.AddKeyEvent(with, false);
            run(2);
        };
        const Entity box = createEntity("Box", [&](Entity e) { s.add<MeshRenderer>(e).material = "materials/hand.mat"; });
        select(box);
        materialName_.clear();
        runAction("Reset layout");
        showPanel("Nodes");
        run(6);
        check(materialName_ == "materials/hand.mat", "the nodes panel shows the material of the selected object");
        makeNodes();
        run(3);
        const auto graph = [&]() -> const MaterialGraph& { return world_.assets.materials()[static_cast<std::size_t>(world_.assets.material("materials/hand.mat"))].graph; };
        const auto place = [&](float x, float y) { return ImVec2(nodesOrigin_.x + nodesPan_.x + x * nodesZoom_, nodesOrigin_.y + nodesPan_.y + y * nodesZoom_); };
        const auto input = [&](int node, int pin) {
            const MaterialGraph::Node& n = *graph().find(node);
            return place(n.at.x, n.at.y + 28 + (static_cast<float>(pin + static_cast<int>(n.kind->out.size())) + 0.5f) * 20);
        };
        const auto output = [&](int node, int pin) {
            const MaterialGraph::Node& n = *graph().find(node);
            return place(n.at.x + 156, n.at.y + 28 + (static_cast<float>(pin) + 0.5f) * 20);
        };
        check(graph().nodes.size() == 1 && materialUndo_.size() == 1, "make it of nodes");
        const int surface = graph().nodes[0].id;
        // Room to the left of it.
        nodesZoom_ = 1;
        nodesPan_ = ImVec2(-100, 20);
        mouse = place(130, 60);
        run(2);
        press(true, 1);
        press(false, 1);
        run(2);
        io.AddInputCharactersUTF8("noise");
        run(3);
        key(ImGuiKey_Enter);
        check(graph().nodes.size() == 2 && graph().nodes[1].kind == nodeKind("noise"), "add a node by its name");
        const int pattern = graph().nodes.size() == 2 ? graph().nodes[1].id : surface;
        // Pull a wire.
        mouse = output(pattern, 0);
        run(2);
        press(true);
        mouse = input(surface, 2);
        run(3);
        press(false);
        check(graph().into(surface, 2) != nullptr && graph().into(surface, 2)->from == pattern, "connect two nodes");
        // Take it off and let go in the open. That offers a list, which is closed.
        mouse = input(surface, 2);
        run(2);
        press(true);
        mouse = place(700, 90);
        run(3);
        check(graph().into(surface, 2) == nullptr, "take a wire off");
        press(false);
        io.AddInputCharactersUTF8("ramp");
        run(3);
        key(ImGuiKey_Enter);
        check(graph().nodes.size() == 3 && graph().links.size() == 1 && graph().links[0].from == pattern, "let go in the open to add what comes next");
        // Turn a number, as one step.
        const std::size_t steps = materialUndo_.size();
        const float was = graph().find(pattern)->values[1].x;
        mouse = ImVec2(input(pattern, 1).x + 130, input(pattern, 1).y);
        run(2);
        press(true);
        for (int i = 0; i < 10; ++i) {
            mouse.x += 6;
            run(1);
        }
        press(false);
        check(graph().find(pattern)->values[1].x > was && materialUndo_.size() == steps + 1, "drag a number");
        show("nodes_hand");
        key(ImGuiKey_Z, ImGuiMod_Ctrl);
        check(graph().find(pattern)->values[1].x == was, "undo that");
        key(ImGuiKey_Z, ImGuiMod_Ctrl);
        key(ImGuiKey_Z, ImGuiMod_Ctrl);
        check(graph().nodes.size() == 2 && graph().links.size() == 1 && s.valid(box), "undo means the material here");
        // Move one, copy it, and delete the copy.
        const Vec2 from = graph().find(pattern)->at;
        mouse = place(from.x + 60, from.y + 10);
        run(2);
        press(true);
        mouse = ImVec2(mouse.x + 30, mouse.y + 20);
        run(3);
        press(false);
        check(graph().find(pattern)->at.x > from.x + 20 && nodesPicked_ == std::vector<int>{pattern}, "move a node");
        key(ImGuiKey_D, ImGuiMod_Ctrl);
        check(graph().nodes.size() == 3, "copy a node");
        key(ImGuiKey_Delete);
        check(graph().nodes.size() == 2 && graph().find(pattern) != nullptr && s.valid(box), "delete a node");
        key(ImGuiKey_S, ImGuiMod_Ctrl);
        const Json kept = graph().save();
        check(!materialDirty_, "save a material");
        std::ifstream written(root / "materials" / "hand.mat");
        const Json read = Json::parse(written, nullptr, false);
        MaterialGraph again;
        check(read.is_object() && read.contains("graph") && again.load(read["graph"]) && again.save() == kept, "its file has the nodes");
        mouse = ImVec2(-1, -1);
        run(2);
        panels_["Nodes"] = false;
        materialName_.clear();

        // A script of nodes, by hand as well: what an object does, seen while it does it.
        newScene();
        const Entity door = s.create("Door");
        std::ofstream(root / "scripts" / "door.flow") << R"({"variables": [{"name": "height", "type": "number", "value": 2, "shown": true}], "nodes": []})";
        s.add<Script>(door).file = "scripts/door.flow";
        select(door);
        const std::uint64_t doorId = s.info(door).uuid;
        run(2);
        openScript("scripts/door.flow");
        run(4);
        const auto flowAt = [&](float x, float y) { return ImVec2(flow_.origin.x + flow_.pan.x + x * flow_.zoom, flow_.origin.y + flow_.pan.y + y * flow_.zoom); };
        const auto choose = [&](const char* what) {
            io.AddInputCharactersUTF8(what);
            run(3);
            key(ImGuiKey_Enter);
            run(1);
            return flow_.picked.empty() ? 0 : flow_.picked[0];
        };
        const auto pull = [&](const ImVec2& start, const ImVec2& to) {
            mouse = start;
            run(2);
            press(true);
            mouse = to;
            run(3);
            press(false);
        };
        mouse = flowAt(0, 0);
        run(2);
        key(ImGuiKey_Space);
        run(2);
        const int begins = choose("When it starts");
        check(flow_.graph.find(begins) != nullptr && std::string(flow_.graph.find(begins)->kind->name) == "start", "add an event");
        pull(flowAt(184, 12), flowAt(260, 12));
        const int over = choose("Over time");
        check(flow_.graph.outOf(begins, 0) != nullptr && flow_.graph.outOf(begins, 0)->to == over, "what comes next joins the wire");
        pull(flowAt(260 + 184, 12 + 36), flowAt(700, 0));
        const int place_ = choose("Set position");
        check(flow_.graph.outOf(over, 0) != nullptr && flow_.graph.outOf(over, 0)->to == place_, "a step for each tick");
        const ImVec2 position(flowAt(700, 0).x, flowAt(0, flow_.graph.find(place_)->at.y + 24 + 4 + 30).y);
        pull(position, flowAt(560, 190));
        const int vector_ = choose("Vector");
        check(flow_.graph.into(place_, 2) != nullptr && flow_.graph.into(place_, 2)->from == vector_, "backwards from an input");
        const int wanted = addFlowNode("get", {60, 200}, "height"), times = addFlowNode("multiply", {200, 120});
        check(editFlow([&](ScriptGraph& g) { return g.connect(over, 2, times, 0) && g.connect(wanted, 0, times, 1) && g.connect(times, 0, vector_, 1); }), "values");
        check(flow_.code.trouble.empty() && flow_.code.idle == 0 && flowDirty(), "it becomes Lua");
        const std::size_t many = flow_.graph.nodes.size();
        flow_.picked = {vector_, times};
        flow_.fit = false;
        mouse = flowAt(30, 120);
        run(1);
        key(ImGuiKey_C, ImGuiMod_Ctrl);
        key(ImGuiKey_V, ImGuiMod_Ctrl);
        check(flow_.graph.nodes.size() == many + 2 && flow_.graph.links.size() == 7, "copy and paste nodes");
        key(ImGuiKey_Delete);
        key(ImGuiKey_Z, ImGuiMod_Ctrl);
        key(ImGuiKey_Z, ImGuiMod_Ctrl);
        check(flow_.graph.nodes.size() == many && s.valid(s.findUuid(doorId)), "undo means the script here");
        flow_.picked.clear();
        flow_.fit = true;
        run(2);
        play();
        check(!flowDirty(), "saved before it runs");
        run(50);
        show("flow");
        const Entity moving = s.findUuid(doorId);
        check(world_.scripts.errors() == 0 && s.transform(moving).position.y > 0.3f && world_.scripts.watchedNodes().count(times) == 1, "it runs, and shows what it does");
        run(40);
        check(std::fabs(s.transform(moving).position.y - 2) < 1e-3f, "all the way");
        // Changed while the game runs.
        editFlow([&](ScriptGraph& g) {
            const int tick = g.add("update", {0, 320}), turn = g.add("turn", {260, 320});
            g.find(turn)->values[2] = Json::array({0, 1, 0});
            return tick != 0 && g.connect(tick, 0, turn, 0);
        });
        saveFlow();
        fs::last_write_time(root / "scripts" / "door.flow", fs::last_write_time(root / "scripts" / "door.flow") + std::chrono::seconds(2));
        run(70);
        check(std::fabs(s.transform(moving).rotation.w) < 0.999f || std::fabs(s.transform(moving).rotation.y) > 0.01f, "a running game takes the new version");
        stop();
        std::string said;
        check(renameAsset("scripts/door.flow", "scripts/gate.flow", said) && flow_.path == "scripts/gate.flow" && s.get<Script>(s.findUuid(doorId))->file == "scripts/gate.flow", "rename a script of nodes");
        flow_.lua = true;
        flow_.picked = {over};
        run(3);
        show("flow_lua");
        flow_ = {};
        panels_["Script nodes"] = false;
        openScene("scenes/main.scene");
    }

    // Open every panel and debug view once.
    for (auto& [name, visible] : panels_) visible = true;
    openScript("scripts/move.lua");
    for (int i = 0; i < static_cast<int>(DebugView::Count); ++i) {
        app_.renderer.settings.view = static_cast<DebugView>(i);
        frames(2);
    }
    for (const auto& [name, visible] : panels_) {
        focusPanel(name);
        frames(2);
    }
    check(VulkanContext::validationErrors() == 0, "no Vulkan validation errors");

    std::error_code ec;
    fs::remove_all(root, ec);
    std::printf("editor self test: %d checks, %d failed\n", checks, failures);
    return failures == 0 ? 0 : 1;
}

}  // namespace orange
