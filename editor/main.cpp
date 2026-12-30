#include <SDL2/SDL.h>
#include <imgui.h>
#include <ImGuizmo.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "editor/Editor.h"
#include "engine/assets/ImportCache.h"
#include "engine/core/Jobs.h"
#include "engine/core/Log.h"

using namespace orange;

int main(int argc, char** argv) {
    std::string project;
    std::string scene;
    std::string screenshot;
    std::string panel;
    std::string selectName;
    std::vector<std::string> run;
    long frames = 0;
    bool offscreen = false;
    bool selfTest = false;
    bool hub = false;
    AppOptions options;
    options.title = "Orange Editor";
    options.docking = true;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto value = [&](const char* key, std::string& out) {
            const std::size_t n = std::strlen(key);
            if (a.compare(0, n, key) != 0) return false;
            out = a.substr(n);
            return true;
        };
        std::string text;
        if (value("--scene=", scene) || value("--screenshot=", screenshot) || value("--panel=", panel) || value("--select=", selectName)) continue;
        if (value("--run=", text)) run.push_back(text);
        else if (value("--frames=", text)) frames = std::atol(text.c_str());
        else if (value("--size=", text)) std::sscanf(text.c_str(), "%ux%u", &options.width, &options.height);
        else if (a == "--hub") hub = true;
        else if (a == "--offscreen") offscreen = true;
        else if (a == "--selftest") selfTest = offscreen = true;
        else if (a[0] == '-') {
            std::puts(
                "orange_editor [project] [options]\n"
                "  --scene=FILE       open this scene\n"
                "  --hub              start with the project list. The default without a project\n"
                "  --selftest         check editing, undo, play mode and saving, then exit\n"
                "  --offscreen        render without a window (use with --frames)\n"
                "  --frames=N         exit after N frames\n"
                "  --screenshot=FILE  save the last frame as PNG\n"
                "  --panel=NAME       bring a panel to the front\n"
                "  --select=NAME      select an entity\n"
                "  --run=ACTION       run a menu action after startup, or at a frame with ACTION@N. May be repeated\n"
                "  --size=WxH         window size");
            return a == "--help" || a == "-h" ? 0 : 2;
        } else project = a;
    }
    options.offscreen = offscreen;
    options.maximized = !offscreen;

    App app;
    if (!app.initialize(options)) {
        app.shutdown();
        return 1;
    }
    if (offscreen) app.fixedDelta = 1.0f / 60.0f;
    int code = 0;
    {
        std::string settings;
        if (!offscreen) {
            char* path = SDL_GetPrefPath("Orange", "Editor");
            settings = path != nullptr ? path : "";
            SDL_free(path);
        }
        Editor editor(app, settings);
        if (project.empty() && !offscreen) hub = true;
        if (project.empty()) project = editor.lastProject();
        if (!editor.openProject(project)) {
            app.shutdown();
            return 1;
        }
        if (!scene.empty() && !editor.openScene(scene)) code = 1;
        if (hub) editor.openHub();
        if (selfTest) {
            code = editor.selfTest();
        } else {
            if (!panel.empty()) editor.showPanel(panel);
            if (!selectName.empty()) {
                editor.select(app.world.scene.find(selectName));
                editor.frameSelection();
            }
            Jobs::run([] { ImportCache::trim(std::uint64_t{8} << 30); });
            const auto onEvent = [&](const SDL_Event& e) { editor.event(e); };
            for (long frame = 0;; ++frame) {
                for (const std::string& item : run) {
                    // "Pause@200" waits for frame 200.
                    const std::size_t at = item.rfind('@');
                    if (frame == (at == std::string::npos ? 3 : std::atol(item.c_str() + at + 1))) {
                        const std::string name = item.substr(0, at);
                        if (!editor.runAction(name)) ORANGE_ERROR("No such action, or not available now: %s", name.c_str());
                    }
                }
                const bool open = app.runFrame(onEvent, [&](float dt) {
                    ImGuizmo::BeginFrame();
                    return editor.frame(dt);
                });
                if (!open && (offscreen || editor.confirmClose())) break;
                if (frames > 0 && frame + 1 >= frames) break;
            }
            if (!screenshot.empty() && !app.screenshot(screenshot)) code = 1;
        }
        if (VulkanContext::validationErrors() > 0) code = 1;
    }
    app.shutdown();
    return code;
}
