#pragma once

#include <functional>
#include <string>
#include <unordered_map>

#include "engine/render/SceneRenderer.h"
#include "engine/render/VulkanContext.h"
#include "engine/runtime/World.h"

struct SDL_Window;
struct ImDrawList;
struct ImVec2;
struct ImFont;
union SDL_Event;

namespace orange {

struct AppOptions {
    std::string title = "Orange Engine";
    std::uint32_t width = 1600;
    std::uint32_t height = 900;
    bool offscreen = false;  // No window: render into an image. For tests and screenshots.
    bool vsync = true;
    bool maximized = false;
    bool docking = false;
};

// Window, device, renderer and UI plumbing shared by the editor and the standalone player.
class App {
public:
    bool initialize(const AppOptions& options);
    void shutdown();

    // Pumps events, runs frame(), then draws. Returns false once the user closed the window.
    bool runFrame(const std::function<void(const SDL_Event&)>& onEvent, const std::function<RenderView(float dt)>& frame);
    bool screenshot(const std::string& path);
    void setTitle(const std::string& title);
    void setMouseLocked(bool locked);
    bool mouseLocked() const { return mouseLocked_; }
    void setVsync(bool on) {
        vsync = on;
        context.setVsync(on);
    }

    // Views for ImGui::Image.
    std::uint64_t sceneTexture();
    std::uint64_t assetTexture(int id);

    static std::string executableDirectory();
    bool setIcon(const std::string& picture);  // Of the window. At first it is that of the engine.
    void drawHud(ImDrawList* list, const std::vector<UiItem>& items, const ImVec2& origin, const ImVec2& size);

    VulkanContext context;
    SceneRenderer renderer;
    World world;
    SDL_Window* window = nullptr;
    ImFont* uiFont = nullptr;
    ImFont* monoFont = nullptr;
    bool closeRequested = false;
    bool vsync = true;
    float frameMs = 0.0f;
    float fixedDelta = 0.0f;  // When set, every frame advances by exactly this much.

private:
    bool offscreen_ = false;
    bool mouseLocked_ = false;
    bool uiReady_ = false;
    bool rendererReady_ = false;
    std::uint64_t lastCounter_ = 0;
    std::uint64_t sceneTexture_ = 0;
    std::uint32_t textureVersion_ = 0;
    std::unordered_map<int, std::uint64_t> assetTextures_;
};

}  // namespace orange
