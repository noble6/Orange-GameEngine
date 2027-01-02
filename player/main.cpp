#include <SDL2/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <thread>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "engine/core/CpuProfiler.h"
#include "engine/core/Log.h"
#include "engine/net/Session.h"
#include "engine/runtime/App.h"
#include "engine/runtime/Project.h"
#include "engine/runtime/SceneAudit.h"

using namespace orange;

namespace {

struct Options {
    std::string project;
    std::string scene;
    std::string screenshot;
    std::string record;
    std::string replay;
    bool streaming = true;
    bool liveLoading = false;
    int textureMemory = 0;
    long frames = 0;
    bool headless = false;
    bool offscreen = false;
    bool stats = false;
    bool benchmark = false;
    bool fly = false;
    bool cacheShadows = true;
    bool temporal = true;
    bool bounce = true;
    bool fineBounces = true;
    bool reflections = true;
    bool grass = true;
    bool air = true;
    float scale = 0;
    float dynamicMs = 0;
    bool audit = false;
    double budgetMs = 0;
    bool vsync = true;
    int stress = 0;
    int width = 1280;
    int height = 720;
    int view = 0;
    unsigned seed = 1234;
    std::vector<std::string> overrides;
    int host = 0;
    int delay = 2;
    bool predict = true;
    double lag = 0;
    std::string join;
    std::string password;
    std::string relay;
    Session::Online online = Session::Offline;
};

void usage() {
    std::puts(
        "orange_player [project] [options]\n"
        "  --scene=FILE       scene to run instead of the project's start scene\n"
        "  --headless         simulate without a GPU or window (use with --frames)\n"
        "  --offscreen        render without a window\n"
        "  --frames=N         stop after N frames\n"
        "  --screenshot=FILE  save the last frame as PNG (needs --frames)\n"
        "  --benchmark        vsync off, print a timing report at the end\n"
        "  --fly              move the camera along a fixed path, for benchmarks that are not a still picture\n"
        "  --no-bounce        without bounced sunlight\n"
        "  --no-fine-bounces  without bounced light from small things\n"
        "  --no-reflections   without screen reflections\n"
        "  --no-air           without light shafts in fog\n"
        "  --no-grass         without grass on terrain\n"
        "  --no-streaming     load every texture in full size\n"
        "  --live-loading     offscreen, but without waiting for what is still loading, as in a window\n"
        "  --texture-memory=N stay below this many MB of textures\n"
        "  --no-temporal      old edge filter instead of temporal anti-aliasing\n"
        "  --dynamic=MS       lower the resolution as far as needed to stay under this GPU time\n"
        "  --scale=X          draw the scene at this fraction of the output size\n"
        "  --no-shadow-cache  draw every sun shadow cascade every frame, to compare\n"
        "  --budget-ms=X      benchmark, and exit with code 3 if the GPU needs longer (95th percentile)\n"
        "  --audit            list broken references and wasted work in the scene, code 1 on errors\n"
        "  --stress=N         ignore scenes and draw N objects\n"
        "  --size=WxH         window size\n"
        "  --record=FILE      keep every input of this session, to see it again\n"
        "  --host[=PORT]      let others join, on port 27650 unless you name one\n"
        "  --join=ADDRESS[:PORT]  play along with a host\n"
        "  --online           for --host: also through the relay of the project. Prints a code for --join=CODE\n"
        "  --online=list      the same, and everybody can find the game\n"
        "  --relay=ADDRESS    another relay than that of the project\n"
        "  --password=TEXT    for --host: who joins has to know it, for --join: the one of the host.\n"
        "                     Others on this computer can see it in the list of programs. ORANGE_PASSWORD hides it\n"
        "  --delay=N          ticks between a key of the host and its effect, 2 if you do not say. Guests adapt\n"
        "  --no-prediction    as a guest, see your own keys act only when the host knows of them\n"
        "  --lag=MS           as a guest, pretend that the connection takes this long there and back\n"
        "  --replay=FILE      run a recorded session. Says whether everything went the same way\n"
        "  --view=N           debug view (0 lit .. 8 overdraw)\n"
        "  --set=ENTITY.PROPERTY=VALUE  change a script property before the scene starts\n"
        "  --stats            show frame statistics\n"
        "  --no-vsync         do not wait for the display");
}

void buildStress(World& world, int count) {
    Scene& s = world.scene;
    s.clear();
    s.seedUuids(1);
    const Entity sun = s.create("Sun");
    s.transform(sun).rotation = fromEuler(Vec3{-48, 35, 0});
    Light& l = s.add<Light>(sun);
    l.type = Light::Directional;
    l.intensity = 3.5f;
    const int side = static_cast<int>(std::ceil(std::sqrt(static_cast<double>(count))));
    const char* meshes[] = {"builtin:rock", "builtin:sphere", "builtin:torus", "builtin:cube", "builtin:cone", "builtin:capsule"};
    for (int i = 0; i < count; ++i) {
        const Entity e = s.create("Object");
        Transform& t = s.transform(e);
        const int x = i % side;
        const int z = i / side;
        const unsigned h = static_cast<unsigned>(i) * 2654435761u;
        t.position = Vec3{static_cast<float>(x - side / 2) * 2.2f, 0.4f + static_cast<float>((h >> 8) % 100) * 0.012f, static_cast<float>(z - side / 2) * 2.2f};
        t.rotation = fromEuler(Vec3{0, static_cast<float>(h % 360), 0});
        const float k = 0.7f + static_cast<float>((h >> 16) % 100) * 0.012f;
        t.scale = Vec3{k, k, k};
        s.add<MeshRenderer>(e).mesh = meshes[(h >> 20) % 6];
    }
    const Entity floor = s.create("Floor");
    s.transform(floor).scale = Vec3{static_cast<float>(side) * 2.4f, 1, static_cast<float>(side) * 2.4f};
    MeshRenderer& f = s.add<MeshRenderer>(floor);
    f.mesh = "builtin:plane";
    f.material = "builtin:grid";
    const Entity cam = s.create("Camera");
    s.add<Camera>(cam);
    s.transform(cam).position = Vec3{0, 5, static_cast<float>(side) * 0.6f};
    s.transform(cam).rotation = fromEuler(Vec3{-12, 0, 0});
}

bool applyOverrides(World& world, const std::vector<std::string>& list) {
    for (const std::string& item : list) {
        const std::size_t dot = item.find('.');
        const std::size_t equals = item.find('=', dot == std::string::npos ? 0 : dot);
        Script* s = dot == std::string::npos || equals == std::string::npos ? nullptr : world.scene.get<Script>(world.scene.find(item.substr(0, dot)));
        if (s == nullptr) {
            ORANGE_ERROR("--set=%s: expected ENTITY.PROPERTY=VALUE naming an entity with a script", item.c_str());
            return false;
        }
        const std::string text = item.substr(equals + 1);
        Json value = Json::parse(text, nullptr, false);
        s->properties[item.substr(dot + 1, equals - dot - 1)] = value.is_discarded() ? Json(text) : value;
    }
    return true;
}

double percentile(std::vector<double> v, double p) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, static_cast<std::size_t>(p * static_cast<double>(v.size())))];
}

}  // namespace

int main(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const auto value = [&](const char* key) -> const char* {
            const std::size_t n = std::strlen(key);
            return a.compare(0, n, key) == 0 ? a.c_str() + n : nullptr;
        };
        if (const char* v = value("--scene=")) o.scene = v;
        else if (const char* v2 = value("--screenshot=")) o.screenshot = v2;
        else if (const char* v3 = value("--frames=")) o.frames = std::atol(v3);
        else if (const char* v4 = value("--stress=")) o.stress = std::atoi(v4);
        else if (const char* v5 = value("--view=")) o.view = std::clamp(std::atoi(v5), 0, static_cast<int>(DebugView::Count) - 1);
        else if (const char* v11 = value("--record=")) o.record = v11;
        else if (const char* v12 = value("--replay=")) o.replay = v12;
        else if (a == "--host") o.host = Session::kPort;
        else if (const char* v14 = value("--host=")) o.host = std::clamp(std::atoi(v14), 1, 65535);
        else if (const char* v15 = value("--join=")) o.join = v15;
        else if (a == "--online") o.online = Session::WithCode;
        else if (a == "--online=list") o.online = Session::Listed;
        else if (const char* v19 = value("--relay=")) o.relay = v19;
        else if (const char* v18 = value("--password=")) o.password = v18;
        else if (const char* v16 = value("--delay=")) o.delay = std::atoi(v16);
        else if (const char* v17 = value("--lag=")) o.lag = std::atof(v17);
        else if (a == "--no-prediction") o.predict = false;
        else if (const char* v7 = value("--set=")) o.overrides.push_back(v7);
        else if (const char* v6 = value("--size=")) {
            if (std::sscanf(v6, "%dx%d", &o.width, &o.height) != 2 || o.width < 64 || o.height < 64) {
                std::fputs("bad --size\n", stderr);
                return 2;
            }
        }
        else if (const char* v8 = value("--budget-ms=")) {
            o.budgetMs = std::atof(v8);
            o.benchmark = true;
        }
        else if (a == "--audit") o.audit = true;
        else if (a == "--headless") o.headless = true;
        else if (a == "--offscreen") o.offscreen = true;
        else if (a == "--stats") o.stats = true;
        else if (a == "--benchmark") o.benchmark = true;
        else if (a == "--fly") o.fly = true;
        else if (a == "--no-shadow-cache") o.cacheShadows = false;
        else if (a == "--no-temporal") o.temporal = false;
        else if (a == "--no-bounce") o.bounce = false;
        else if (a == "--no-fine-bounces") o.fineBounces = false;
        else if (a == "--no-reflections") o.reflections = false;
        else if (a == "--no-grass") o.grass = false;
        else if (a == "--live-loading") o.liveLoading = true;
        else if (a == "--no-streaming") o.streaming = false;
        else if (const char* v13 = value("--texture-memory=")) o.textureMemory = std::atoi(v13);
        else if (a == "--no-air") o.air = false;
        else if (const char* v10 = value("--dynamic=")) o.dynamicMs = static_cast<float>(std::atof(v10));
        else if (const char* v9 = value("--scale=")) o.scale = static_cast<float>(std::atof(v9));
        else if (a == "--no-vsync") o.vsync = false;
        else if (a == "--help" || a == "-h") {
            usage();
            return 0;
        } else if (a[0] == '-') {
            std::fprintf(stderr, "unknown option %s\n", a.c_str());
            usage();
            return 2;
        } else o.project = a;
    }
    if (const char* s = std::getenv("TPS_RANDOM_SEED"); s != nullptr && s[0] != '\0') o.seed = static_cast<unsigned>(std::atoi(s));
    if ((o.headless || !o.screenshot.empty()) && o.frames <= 0 && o.replay.empty()) {
        std::fputs("--headless and --screenshot need --frames=N\n", stderr);
        return 2;
    }
    if (o.benchmark && o.frames <= 0 && o.replay.empty()) o.frames = 600;

    Project project;
    if (o.stress == 0) {
        std::filesystem::path root = o.project;
        if (root.empty()) {
            root = App::executableDirectory() + "project";
            if (!std::filesystem::exists(root)) root = App::executableDirectory() + "samples";
            if (!std::filesystem::exists(root)) root = ORANGE_DEFAULT_PROJECT;
        }
        if (!project.load(root)) return 1;
        if (!o.scene.empty()) project.startScene = o.scene;
    }
    Tape tape;
    Session session;
    session.returns = o.join.empty();
    const char* hidden = std::getenv("ORANGE_PASSWORD");
    session.password = o.password.empty() && hidden != nullptr ? hidden : o.password;
    session.relay = o.relay.empty() ? project.relay : o.relay;
    session.online = o.online;
    session.predict = o.predict;
    session.lag = std::clamp(o.lag, 0.0, 2000.0) / 1000;
    session.jitter = session.lag * 0.1;
    // False if there is nobody to play with.
    const auto start = [&](World& world) {
        if (o.host > 0) return session.host(world, o.host, o.seed, o.delay);
        if (!o.join.empty()) {
            // An IPv6 address with a port is written in brackets.
            std::string address = o.join;
            int port = Session::kPort;
            const std::size_t bracket = address.find(']');
            const std::size_t colon = address.rfind(':');
            const bool numbered = bracket != std::string::npos ? colon == bracket + 1 : (colon != std::string::npos && address.find(':') == colon);
            if (numbered) {
                port = std::atoi(address.c_str() + colon + 1);
                address.resize(colon);
            }
            if (address.size() > 2 && address.front() == '[' && address.back() == ']') address = address.substr(1, address.size() - 2);
            // The host may still be starting.
            for (int i = 0; i < 40; ++i) {
                if (session.join(world, address, port)) return true;
                if (session.trouble() != "nobody answers") return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
            }
            return false;
        }
        if (!o.replay.empty()) {
            tape.rewind(world);
        } else if (!o.record.empty()) {
            tape.record(world, o.seed);
            tape.stream(o.record);
        } else {
            world.startPlay(o.seed);
        }
        return true;
    };
    // Code 4 when a replay went another way than the recording.
    const auto verdict = [&] {
        if (o.replay.empty()) return 0;
        if (tape.differs() < 0) std::printf("replay            the same for all %u ticks\n", tape.position());
        else std::printf("replay            DIFFERENT, first seen after tick %lld\n", static_cast<long long>(tape.differs()));
        return tape.differs() < 0 ? 0 : 4;
    };
    const auto over = [&] { return !o.replay.empty() && tape.position() >= tape.length(); };
    const auto loadWorld = [&](World& world) {
        if (o.stress > 0) {
            buildStress(world, o.stress);
            return true;
        }
        world.assets.setRoot(project.root);
        world.audio.setRoot(project.root);
        world.relay = session.relay;
        world.audio.load(project.audio);
        if (!o.replay.empty()) return tape.load(o.replay);
        // A recording and the others who play along need the whole scene.
        if (!o.audit && o.record.empty() && o.host == 0 && o.join.empty() && o.overrides.empty()) return world.loadScene(project.startScene);
        return world.scene.loadFile(world.assets.resolve(project.startScene).string()) && applyOverrides(world, o.overrides);
    };

    if (o.audit) {
        // One scene if it was named, otherwise all of them.
        std::vector<std::string> scenes{project.startScene};
        std::error_code ec;
        if (o.scene.empty()) {
            scenes.clear();
            for (const auto& e : std::filesystem::directory_iterator(project.root / "scenes", ec)) {
                if (e.path().extension() == ".scene") scenes.push_back("scenes/" + e.path().filename().string());
            }
            if (std::find(scenes.begin(), scenes.end(), project.startScene) == scenes.end()) scenes.push_back(project.startScene);
            std::sort(scenes.begin(), scenes.end());
        }
        int errors = 0;
        for (const std::string& name : scenes) {
            project.startScene = name;
            World world;
            std::printf("%s\n", name.c_str());
            if (!loadWorld(world)) {
                ++errors;
                continue;
            }
            const SceneAudit audit = auditScene(world.scene, world.assets, true);
            static const char* const levels[] = {"error", "warning", "hint"};
            for (const Finding& f : audit.findings) {
                std::printf("  %-8s %-17s %s\n           %s\n", levels[f.level], f.code.c_str(), f.title.c_str(), f.detail.c_str());
                if (!f.entities.empty() && world.scene.valid(f.entities[0])) std::printf("           on \"%s\"%s\n", world.scene.info(f.entities[0]).name.c_str(), f.entities.size() > 1 ? " and others" : "");
            }
            std::printf("  %zu findings, %d errors. %zu meshes with %.1f MB, textures %.1f MB\n", audit.findings.size(), audit.errors(), audit.meshes.size(), static_cast<double>(audit.meshBytes) / 1048576.0,
                        static_cast<double>(audit.textureBytes) / 1048576.0);
            errors += audit.errors();
        }
        return errors == 0 ? 0 : 1;
    }
    if (o.headless) {
        World world;
        if (!loadWorld(world)) return 1;
        world.input.setActions(project.input);
        if (!start(world)) return 1;
        long ticks = 0;
        int delay = 0;
        for (auto next = std::chrono::steady_clock::now(); (o.frames <= 0 || ticks < o.frames) && !world.quitRequested && !over();) {
            session.serve(world, project.startScene, o.seed);
            if (session.active()) {
                // In real time, as somebody else may be playing.
                session.pump(world);
                if (!session.ready(world) || ((session.hosting() || session.guesses()) && std::chrono::steady_clock::now() < next)) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    continue;
                }
                if (!session.hosting() && !session.guesses()) next = std::chrono::steady_clock::now();
                next += std::chrono::microseconds(16667);
            }
            world.tick();
            world.scene.consumeMoved();
            ++ticks;
            if (session.active()) delay = session.ahead();
        }
        if (o.host > 0 || !o.join.empty()) std::printf("players=%zu me=%d tick=%u compared=%u sent=%zu waited=%.2f delay=%d corrected=%u repeated=%u\n", world.players.size(), world.localPlayer, session.tick(), session.compared(), session.sent(), session.waited(), delay, session.corrected(), session.repeated());
        const int errors = world.scripts.errors();
        std::printf("ticks=%ld entities=%zu bodies=%d contacts=%d script_errors=%d state=%016llx\n", ticks, world.scene.entityCount(), world.physics.stats().bodies,
                    world.physics.stats().contacts, errors, static_cast<unsigned long long>(world.fingerprint()));
        const int same = verdict();
        return errors == 0 ? same : 1;
    }

    App app;
    AppOptions options;
    options.title = o.stress > 0 ? "Orange stress test" : project.name;
    options.width = static_cast<std::uint32_t>(o.width);
    options.height = static_cast<std::uint32_t>(o.height);
    options.offscreen = o.offscreen;
    options.vsync = o.vsync && !o.benchmark;
    if (!app.initialize(options) || !loadWorld(app.world)) {
        app.shutdown();
        return 1;
    }
    app.renderer.settings.load(project.render);
    app.world.input.setActions(project.input);
    if (const std::filesystem::path own = project.root / "icon.png"; std::filesystem::exists(own)) app.setIcon(own.string());
    if (!o.offscreen && o.stress == 0 && o.replay.empty() && o.join.empty()) {  // Automated runs neither read nor change what the player saved.
        char* home = SDL_GetPrefPath("Orange", "Games");
        if (home != nullptr) app.world.saves.open(std::string(home) + project.fileName() + ".json");
        SDL_free(home);
    }
    app.renderer.settings.loadEnvironment();
    app.renderer.settings.shadowCaching = o.cacheShadows;
    if (!o.reflections) app.renderer.settings.reflections = false;
    if (!o.air) app.renderer.settings.airLight = false;
    if (o.liveLoading) app.renderer.waitForAssets = false;
    if (!o.streaming) app.renderer.settings.textureStreaming = false;
    if (o.textureMemory > 0) app.renderer.settings.textureMemory = o.textureMemory;
    if (!o.grass) app.renderer.settings.grass = false;
    if (!o.bounce) app.renderer.settings.bounceLight = false;
    if (!o.fineBounces) app.renderer.settings.fineBounces = false;
    if (!o.temporal) app.renderer.settings.temporal = false;
    if (o.dynamicMs > 0) {
        app.renderer.settings.dynamicResolution = true;
        app.renderer.settings.budgetMs = o.dynamicMs;
    }
    if (o.scale > 0) app.renderer.settings.renderScale = std::clamp(o.scale, 0.25f, 2.0f);
    app.renderer.settings.view = static_cast<DebugView>(o.view);
    if (o.offscreen || !o.replay.empty()) app.fixedDelta = 1.0f / 60.0f;
    if (!start(app.world)) {
        app.shutdown();
        return 1;
    }

    bool captured = true;
    long frame = 0;
    std::vector<double> gpu;
    std::vector<double> cpu;
    std::vector<double> total;
    std::vector<CpuScope> scopes;  // Sums over all measured frames.
    const auto onEvent = [&](const SDL_Event& e) {
        if (e.type == SDL_KEYDOWN && e.key.keysym.scancode == SDL_SCANCODE_ESCAPE) {
            if (app.world.input.uses("Escape")) app.world.input.handleEvent(e);  // The game has its own menu.
            else if (app.mouseLocked()) captured = false;
            else app.closeRequested = true;
        }
        if (e.type == SDL_KEYDOWN && e.key.keysym.scancode == SDL_SCANCODE_F3 && e.key.repeat == 0) o.stats = !o.stats;
        if (e.type == SDL_KEYDOWN && e.key.keysym.scancode == SDL_SCANCODE_F11 && e.key.repeat == 0) {
            const bool full = (SDL_GetWindowFlags(app.window) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0;
            SDL_SetWindowFullscreen(app.window, full ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
        }
        if (e.type == SDL_MOUSEBUTTONDOWN) captured = true;
        if (e.type != SDL_KEYDOWN || e.key.keysym.scancode != SDL_SCANCODE_ESCAPE) app.world.input.handleEvent(e);
    };
    bool running = true;
    while (running) {
        session.serve(app.world, project.startScene, o.seed);
        running = app.runFrame(onEvent, [&](float dt) {
            const ImVec2 size = ImGui::GetIO().DisplaySize;
            app.world.aspect = size.x / size.y;
            app.renderer.resize(static_cast<std::uint32_t>(size.x), static_cast<std::uint32_t>(size.y));
            app.world.frame(dt);
            ImGui::GetBackgroundDrawList()->AddImage(ImTextureRef(static_cast<ImTextureID>(app.sceneTexture())), ImVec2(0, 0), size);
            if (app.world.quitRequested) app.closeRequested = true;
            if (!o.offscreen) app.setMouseLocked(captured && app.world.input.wantMouseLock);
            RenderView view;
            app.world.activeCamera(view.camera);
            if (o.fly) {
                // Forward at running speed while looking around. The same for every run.
                const float t = static_cast<float>(frame) / 60.0f;
                view.camera.rotation = fromEuler(Vec3{0, 30 * std::sin(t * 0.9f), 0}) * view.camera.rotation;
                view.camera.position = view.camera.position + Vec3{2 * std::sin(t * 0.5f), 0, -6 * t};
            }
            view.lines = &app.world.debugLines;
            app.drawHud(ImGui::GetBackgroundDrawList(), app.world.ui, ImVec2(0, 0), size);
            if (o.stats) {
                const RenderStats& s = app.renderer.stats();
                char text[512];
                std::snprintf(text, sizeof(text), "%.2f ms   GPU %.2f ms\n%u / %u objects   %.2f M of %.2f M triangles\n%u outside view   %u hidden   %d mesh batches", static_cast<double>(app.frameMs), s.gpuMs,
                              s.drawnEarly + s.drawnLate, s.instances, s.triangles / 1e6, static_cast<double>(s.sceneTriangles) / 1e6, s.frustumCulled, s.occluded, static_cast<int>(s.meshBatches));
                ImGui::GetForegroundDrawList()->AddText(ImVec2(12, 10), IM_COL32(255, 255, 255, 230), text);
            }
            return view;
        });
        ++frame;
        if (o.benchmark && frame > 60) {
            gpu.push_back(app.renderer.stats().gpuMs);
            cpu.push_back(app.renderer.stats().recordMs);
            total.push_back(static_cast<double>(app.frameMs));
            for (const CpuScope& c : CpuProfiler::get().lastFrame()) {
                auto it = std::find_if(scopes.begin(), scopes.end(), [&](const CpuScope& have) { return std::strcmp(have.name, c.name) == 0 && have.depth == c.depth; });
                if (it == scopes.end()) it = scopes.insert(scopes.end(), CpuScope{c.name, c.depth, 0, 0});
                it->durationMs += c.durationMs;
            }
        }
        if ((o.frames > 0 && frame >= o.frames) || over()) running = false;
    }
    if (o.benchmark) {
        const RenderStats& s = app.renderer.stats();
        std::printf("device            %s\n", app.context.properties.deviceName);
        std::printf("resolution        %dx%d, scene at %.0f%%, %zu frames measured\n", o.width, o.height, static_cast<double>(s.renderScale) * 100, total.size());
        std::printf("frame ms          p50 %.3f   p99 %.3f\n", percentile(total, 0.5), percentile(total, 0.99));
        double mean = 0;
        for (const double g : gpu) mean += g / static_cast<double>(gpu.size());
        std::printf("GPU ms            p50 %.3f   p99 %.3f   mean %.3f\n", percentile(gpu, 0.5), percentile(gpu, 0.99), mean);
        std::printf("CPU record ms     p50 %.3f   p99 %.3f\n", percentile(cpu, 0.5), percentile(cpu, 0.99));
        std::printf("objects           %u total, %u drawn, %u outside view, %u hidden\n", s.instances, s.drawnEarly + s.drawnLate, s.frustumCulled, s.occluded);
        std::printf("triangles         %.2f M drawn of %.2f M in scene\n", s.triangles / 1e6, static_cast<double>(s.sceneTriangles) / 1e6);
        std::printf("textures          %.1f MB loaded, %.1f MB in view, %.1f MB in all, budget %.0f MB%s\n", static_cast<double>(s.textureBytes) / 1048576.0, static_cast<double>(s.textureBytesWanted) / 1048576.0,
                    static_cast<double>(s.textureBytesAll) / 1048576.0, static_cast<double>(s.textureBudget) / 1048576.0, s.textureBias > 0 ? ", over budget" : "");
        if (s.screenPixels > 0) std::printf("shading           %.3f fragment runs per screen pixel\n", static_cast<double>(s.shadedPixels) / static_cast<double>(s.screenPixels));
        for (const PassTiming& t : app.renderer.timings()) std::printf("  %-18s %.3f ms\n", t.name.c_str(), t.smoothMs);
        std::puts("CPU, mean");
        for (const CpuScope& c : scopes) {
            const double ms = c.durationMs / static_cast<double>(std::max<std::size_t>(total.size(), 1));
            if (ms >= 0.002) std::printf("  %*s%-*s %.3f ms\n", c.depth * 2, "", 24 - c.depth * 2, c.name, ms);
        }
    }
    int code = 0;
    if (o.budgetMs > 0) {
        const double p95 = percentile(gpu, 0.95);
        const bool over = gpu.empty() || p95 > o.budgetMs;
        std::printf("budget            %s: GPU p95 %.3f ms, allowed %.3f ms\n", over ? "EXCEEDED" : "ok", p95, o.budgetMs);
        if (over) code = 3;
    }
    if (!o.screenshot.empty() && !app.screenshot(o.screenshot)) {
        ORANGE_ERROR("Cannot write %s", o.screenshot.c_str());
        code = 1;
    }
    if (const int same = verdict(); same != 0) code = same;
    if (app.world.scripts.errors() > 0 || VulkanContext::validationErrors() > 0) code = 1;
    app.shutdown();
    return code;
}
