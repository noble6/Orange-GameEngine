#include <cstdio>
#include <fstream>

#include <imgui.h>
#include <ImGuizmo.h>

#include "editor/Editor.h"
#include "engine/core/Log.h"

namespace fs = std::filesystem;

namespace orange {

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

    // Prefabs, picking, export.
    select(s.find("Floor"));
    runAction("Save selection as prefab");
    check(fs::exists(root / "prefabs" / "floor.prefab"), "save a prefab");
    const std::size_t count = s.entityCount();
    const Vec3 at{0, 3, 0};
    instantiateAsset("prefabs/floor.prefab", &at);
    check(s.entityCount() == count + 1, "instantiate a prefab");
    s.updateTransforms();
    frames(1);
    check(pick(Vec3{0, 50, 0}, Vec3{0, -1, 0}) == primary(), "picking finds the closest object");
    std::string message;
    saveScene("scenes/main.scene");
    check(exportGame(message), "export");
    check(fs::exists(fs::path(message) / "project" / "project.json") && fs::exists(fs::path(message) / "Self_Test") && !fs::exists(fs::path(message) / "project" / "build"), "the export is complete");
    const std::string command = "\"" + (fs::path(message) / "Self_Test").string() + "\" --headless --frames=30 > /dev/null 2>&1";
    check(std::system(command.c_str()) == 0, "the exported game runs");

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
