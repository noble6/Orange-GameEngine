#include "engine/runtime/App.h"

#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>
#include <backends/imgui_impl_sdl2.h>
#include <backends/imgui_impl_vulkan.h>
#include <imgui.h>
#include <stb_image_write.h>

#include <stb_image.h>

#include <filesystem>

#include "engine/core/CpuProfiler.h"
#include "engine/core/Log.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace orange {

std::string App::executableDirectory() {
    char* base = SDL_GetBasePath();
    std::string path = base != nullptr ? base : "./";
    SDL_free(base);
    return path;
}

bool App::setIcon(const std::string& picture) {
    if (offscreen_ || window == nullptr) return true;
    int w = 0, h = 0, kinds = 0;
    stbi_uc* pixels = stbi_load(picture.c_str(), &w, &h, &kinds, 4);
    if (pixels == nullptr) {
        ORANGE_WARN("The icon %s cannot be read", picture.c_str());
        return false;
    }
    SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormatFrom(pixels, w, h, 32, w * 4, SDL_PIXELFORMAT_RGBA32);
    if (surface != nullptr) SDL_SetWindowIcon(window, surface);
    SDL_FreeSurface(surface);
    stbi_image_free(pixels);
    return surface != nullptr;
}

bool App::initialize(const AppOptions& options) {
    offscreen_ = options.offscreen;
    vsync = options.vsync;
    if (offscreen_) SDL_SetHint(SDL_HINT_VIDEODRIVER, "dummy");
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    SDL_SetMainReady();
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER) != 0) {
        ORANGE_ERROR("Cannot start SDL: %s", SDL_GetError());
        return false;
    }
    Uint32 flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    if (!offscreen_) flags |= SDL_WINDOW_VULKAN;
    if (options.maximized && !offscreen_) flags |= SDL_WINDOW_MAXIMIZED;
    window = SDL_CreateWindow(options.title.c_str(), SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, static_cast<int>(options.width), static_cast<int>(options.height), flags);
    if (window == nullptr) {
        ORANGE_ERROR("Cannot open a window: %s", SDL_GetError());
        return false;
    }
    if (!context.initialize(offscreen_ ? nullptr : window, options.vsync, options.width, options.height)) return false;

    const std::string base = executableDirectory();
    setIcon(base + "resources/icon/orange.png");
    if (!renderer.initialize(context, world.assets, base + "shaders")) return false;
    renderer.waitForAssets = offscreen_;
    rendererReady_ = true;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    if (options.docking) io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    const std::string fonts = base + "resources/fonts/";
    if (std::filesystem::exists(fonts + "Inter.ttf")) {
        uiFont = io.Fonts->AddFontFromFileTTF((fonts + "Inter.ttf").c_str(), 15.0f);
        ImFontConfig icons;
        icons.MergeMode = true;
        icons.GlyphMinAdvanceX = 18.0f;
        icons.GlyphOffset.y = 1.0f;
        io.Fonts->AddFontFromFileTTF((fonts + "fa-solid-900.ttf").c_str(), 13.0f, &icons);
        monoFont = io.Fonts->AddFontFromFileTTF((fonts + "JetBrainsMono-Regular.ttf").c_str(), 15.0f);
    } else {
        ORANGE_WARN("Fonts missing in %s", fonts.c_str());
        uiFont = monoFont = io.Fonts->AddFontDefault();
    }
    if (!(offscreen_ ? ImGui_ImplSDL2_InitForOther(window) : ImGui_ImplSDL2_InitForVulkan(window))) return false;
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = VK_API_VERSION_1_3;
    info.Instance = context.instance;
    info.PhysicalDevice = context.physical;
    info.Device = context.device;
    info.QueueFamily = context.queueFamily;
    info.Queue = context.queue;
    info.DescriptorPoolSize = 2048;
    info.MinImageCount = 2;
    info.ImageCount = std::max(context.backbufferCount(), 3u);
    info.UseDynamicRendering = true;
    info.PipelineInfoMain.PipelineRenderingCreateInfo = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR};
    info.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    info.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &context.backbufferFormat;
    info.MinAllocationSize = 1024 * 1024;
    if (!ImGui_ImplVulkan_Init(&info)) return false;
    uiReady_ = true;
    if (!offscreen_) world.audio.initialize();
    lastCounter_ = SDL_GetPerformanceCounter();
    return true;
}

void App::shutdown() {
    world.stopPlay();
    world.audio.shutdown();
    if (context.device != VK_NULL_HANDLE) context.waitIdle();
    if (uiReady_) {
        ImGui_ImplVulkan_Shutdown();
        ImGui_ImplSDL2_Shutdown();
        ImGui::DestroyContext();
        uiReady_ = false;
    }
    if (rendererReady_) renderer.shutdown();
    rendererReady_ = false;
    context.shutdown();
    if (window != nullptr) SDL_DestroyWindow(window);
    window = nullptr;
    SDL_Quit();
}

void App::setTitle(const std::string& title) {
    SDL_SetWindowTitle(window, title.c_str());
}

void App::setMouseLocked(bool locked) {
    if (locked == mouseLocked_) return;
    mouseLocked_ = locked;
    SDL_SetRelativeMouseMode(locked ? SDL_TRUE : SDL_FALSE);
    ImGuiIO& io = ImGui::GetIO();
    if (locked) {
        io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
    } else {
        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
    }
}

bool App::runFrame(const std::function<void(const SDL_Event&)>& onEvent, const std::function<RenderView(float dt)>& frame) {
    CpuProfiler::get().beginFrame();
    if (world.input.wantText && SDL_IsTextInputActive() == SDL_FALSE) SDL_StartTextInput();
    SDL_Event event;
    while (SDL_PollEvent(&event) != 0) {
        ImGui_ImplSDL2_ProcessEvent(&event);
        if (event.type == SDL_QUIT) closeRequested = true;
        if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
            context.requestResize(static_cast<std::uint32_t>(event.window.data1), static_cast<std::uint32_t>(event.window.data2));
        }
        if (onEvent) onEvent(event);
    }
    if ((SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) != 0) {
        SDL_Delay(30);
        lastCounter_ = SDL_GetPerformanceCounter();
        return true;
    }
    const std::uint64_t now = SDL_GetPerformanceCounter();
    const float real = static_cast<float>(static_cast<double>(now - lastCounter_) / static_cast<double>(SDL_GetPerformanceFrequency()));
    lastCounter_ = now;
    frameMs = real * 1000.0f;

    VkCommandBuffer cmd;
    {
        ORANGE_PROFILE("wait for GPU / display");
        cmd = context.beginFrame();
    }
    if (cmd == VK_NULL_HANDLE) return true;

    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    if (fixedDelta > 0) ImGui::GetIO().DeltaTime = fixedDelta;
    ImGui::NewFrame();
    RenderView view;
    {
        ORANGE_PROFILE("update");
        view = frame(fixedDelta > 0 ? fixedDelta : real);
    }
    ImGui::Render();
    {
        ORANGE_PROFILE("record scene");
        renderer.render(cmd, world, view);
    }
    {
        ORANGE_PROFILE("record UI");
        imageBarrier(cmd, context.backbuffer(), VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT);
        VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        color.imageView = context.backbufferView();
        color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        color.clearValue.color = {{0.05f, 0.05f, 0.055f, 1.0f}};
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea.extent = context.extent;
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &color;
        vkCmdBeginRendering(cmd, &ri);
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
        vkCmdEndRendering(cmd);
        imageBarrier(cmd, context.backbuffer(), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, context.backbufferFinalLayout(), VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0);
    }
    {
        ORANGE_PROFILE("submit");
        context.endFrame();
    }
    return !closeRequested;
}

std::uint64_t App::sceneTexture() {
    const auto release = [&](std::uint64_t id) {
        if (id != 0) context.deferred([id] { ImGui_ImplVulkan_RemoveTexture(reinterpret_cast<VkDescriptorSet>(id)); });
    };
    if (textureVersion_ != renderer.outputVersion() || sceneTexture_ == 0) {
        release(sceneTexture_);
        for (const auto& [asset, id] : assetTextures_) release(id);
        assetTextures_.clear();
        sceneTexture_ = reinterpret_cast<std::uint64_t>(ImGui_ImplVulkan_AddTexture(renderer.output(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
        textureVersion_ = renderer.outputVersion();
    }
    return sceneTexture_;
}

std::uint64_t App::assetTexture(int id) {
    sceneTexture();  // Drops views of replaced textures first.
    if (const auto it = assetTextures_.find(id); it != assetTextures_.end()) return it->second;
    const VkImageView v = renderer.textureView(id);
    if (v == VK_NULL_HANDLE) return 0;
    const std::uint64_t set = reinterpret_cast<std::uint64_t>(ImGui_ImplVulkan_AddTexture(v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL));
    assetTextures_[id] = set;
    return set;
}

bool App::screenshot(const std::string& path) {
    std::vector<std::uint8_t> pixels;
    if (!context.readImage(context.backbuffer(), context.backbufferFormat, context.extent.width, context.extent.height, context.backbufferFinalLayout(), pixels)) return false;
    return stbi_write_png(path.c_str(), static_cast<int>(context.extent.width), static_cast<int>(context.extent.height), 4, pixels.data(), static_cast<int>(context.extent.width) * 4) != 0;
}

void App::drawHud(ImDrawList* list, const std::vector<UiItem>& items, const ImVec2& origin, const ImVec2& size) {
    const float k = size.y / 720.0f;
    if (size.y > 0) {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        world.input.cursor = Vec2{(mouse.x - origin.x) / k, (mouse.y - origin.y) / k};
    }
    list->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
    for (const UiItem& i : items) {
        ImVec2 p(origin.x + i.position.x * k, origin.y + i.position.y * k);
        if (i.type == UiItem::Rect) {
            list->AddRectFilled(p, ImVec2(p.x + i.size.x * k, p.y + i.size.y * k), i.color, i.rounding * k);
            continue;
        }
        if (i.type == UiItem::Image) {
            const std::uint64_t texture = assetTexture(world.assets.texture(i.text, true));
            if (texture != 0) list->AddImageRounded(ImTextureRef(static_cast<ImTextureID>(texture)), p, ImVec2(p.x + i.size.x * k, p.y + i.size.y * k), ImVec2(0, 0), ImVec2(1, 1), i.color, i.rounding * k);
            continue;
        }
        ImFont* font = ImGui::GetFont();
        const float fs = i.fontSize * k;
        const ImVec2 ts = font->CalcTextSizeA(fs, 1e9f, 0.0f, i.text.c_str());
        p.x -= ts.x * 0.5f * static_cast<float>(i.align);
        // Dark text has no use for a dark shadow.
        const bool dark = (i.color & 0xFF) + (i.color >> 8 & 0xFF) + (i.color >> 16 & 0xFF) < 200;
        const ImU32 shadow = IM_COL32(0, 0, 0, dark ? 0 : (i.color >> 24) * 160 / 255);
        list->AddText(font, fs, ImVec2(p.x + 1.5f * k, p.y + 1.5f * k), shadow, i.text.c_str());
        list->AddText(font, fs, p, i.color, i.text.c_str());
    }
    list->PopClipRect();
}

}  // namespace orange
