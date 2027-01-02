// Engine tests that need no GPU. Run one with "orange_tests <name>", all of them without arguments.
#include <meshoptimizer.h>

#include <SDL2/SDL.h>
#include <stb_image_write.h>

#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <set>

#include <array>
#include <atomic>
#include <chrono>
#include <thread>

#include "engine/geometry/Sculpt.h"
#include "engine/assets/GltfWriter.h"
#include "engine/assets/ImportCache.h"
#include "engine/core/Jobs.h"
#include "engine/core/Log.h"
#include "engine/graphics/RenderGraph.h"
#include "engine/physics/BodyTree.h"
#include "engine/runtime/Project.h"
#include "engine/runtime/SceneAudit.h"
#include "engine/net/Finder.h"
#include "engine/net/Relay.h"
#include "engine/core/Calc.h"
#include "engine/net/Session.h"
#include "engine/net/Sockets.h"
#include "engine/runtime/World.h"
#include "engine/runtime/WorldState.h"
#include "engine/script/ScriptGraph.h"
#include "engine/water/Water.h"

namespace fs = std::filesystem;
using namespace orange;

namespace {

int failures = 0;

#define CHECK(condition)                                                          \
    do {                                                                          \
        if (!(condition)) {                                                       \
            ++failures;                                                           \
            std::printf("  %s:%d: failed: %s\n", __FILE__, __LINE__, #condition); \
        }                                                                         \
    } while (false)


struct TempFolder {
    fs::path path;
    explicit TempFolder(const char* name) : path(fs::temp_directory_path() / (std::string("orange_test_") + name + "_" + std::to_string(std::random_device{}()))) { fs::create_directories(path); }
    ~TempFolder() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    void write(const char* name, const std::string& text) const {
        fs::create_directories((path / name).parent_path());
        std::ofstream(path / name, std::ios::binary) << text;
    }
};

bool near(float a, float b, float tolerance = 1e-3f) { return std::fabs(a - b) <= tolerance; }

// Somebody who does not play by the rules: calls a port of this computer, and waits for answers as long as it likes.
int call(int port) {
    const int s = net::open(AF_INET, SOCK_STREAM);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(static_cast<std::uint16_t>(port));
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    pollfd ready{};
    ready.fd = s;
    ready.events = POLLOUT;
    return s >= 0 && net::connect(s, reinterpret_cast<sockaddr*>(&at), sizeof at) && net::wait(&ready, 1, 5000) == 1 && !net::failed(s) ? s : -1;
}
long hear(int s, void* out, std::size_t size, int milliseconds) {
    pollfd ready{};
    ready.fd = s;
    ready.events = POLLIN;
    net::wait(&ready, 1, milliseconds);
    return net::receive(s, out, size);
}
bool say(int s, const std::string& text) { return net::send(s, text.data(), text.size()) == static_cast<long>(text.size()); }
#ifdef _WIN32
constexpr int kDone = SD_SEND;
#else
constexpr int kDone = SHUT_WR;
#endif

Entity box(Scene& s, const Vec3& position, const Vec3& scale, bool dynamic) {
    const Entity e = s.create("Box");
    s.transform(e).position = position;
    s.transform(e).scale = scale;
    s.add<Collider>(e);
    if (dynamic) s.add<RigidBody>(e);
    s.markDirty(e);
    return e;
}

void testPrefabs() {
    TempFolder folder("prefabs");
    folder.write("wheel.prefab", R"({"entities":[{"id":"a1","name":"Wheel","components":{"Collider":{"shape":"Sphere"}}},{"id":"a2","name":"Hub","parent":"a1","components":{}}]})");
    folder.write("cart.prefab", R"({"entities":[{"id":"b1","name":"Cart","components":{"RigidBody":{"mass":5}}},{"id":"b2","name":"Bed","parent":"b1","components":{"Light":{"intensity":3,"range":4}}},
        {"id":"b3","name":"Lamp","parent":"b2","components":{}},{"id":"b4","prefab":"wheel.prefab","parent":"b1","changes":{"a1":{"name":"Front wheel","components":{"Transform":{"position":[1,0,0],"rotation":[0,0,0,1]}}}}}]})");
    World w;
    w.assets.setRoot(folder.path);
    Scene& s = w.scene;
    const Vec3 at{7, 0, 0};
    const Entity cart = w.instantiate("cart.prefab", &at, nullptr, true);
    const Entity other = w.instantiate("cart.prefab", nullptr, nullptr, true);
    CHECK(s.valid(cart) && s.valid(other) && s.entityCount() == 10);
    const auto child = [&](Entity top, const char* name) {
        std::vector<Entity> stack{top};
        while (!stack.empty()) {
            const Entity e = stack.back();
            stack.pop_back();
            if (s.info(e).name == name) return e;
            for (const Entity c : s.transform(e).children) stack.push_back(c);
        }
        return kNoEntity;
    };
    CHECK(s.valid(child(cart, "Front wheel")) && s.valid(child(cart, "Hub")));
    // Change a field, remove a part, add a part and move one.
    s.get<Light>(child(cart, "Bed"))->intensity = 9;
    s.destroy(child(cart, "Hub"));
    const Entity flag = s.create("Flag", child(cart, "Bed"));
    s.setParent(child(cart, "Lamp"), cart, false);
    s.updateTransforms();
    const Json before = s.save();
    const fs::path file = folder.path / "test.scene";
    CHECK(s.saveFile(file.string()));
    std::ifstream in(file);
    const Json packed = Json::parse(in);
    in.close();
    CHECK(packed["entities"].size() == 3);  // Two instances and the flag.
    CHECK(packed["entities"][0].dump().size() < 700);
    CHECK(packed["entities"][2].contains("changes") || packed["entities"][1].contains("changes"));
    CHECK(s.valid(flag) && s.loadFile(file.string()));
    const auto byId = [](const Json& scene) {
        std::map<std::string, Json> out;
        for (const Json& e : scene["entities"]) out[e["id"].get<std::string>()] = e;
        return out;
    };
    CHECK(byId(s.save()) == byId(before));

    // An edit of the prefab reaches both, except where an instance has its own value.
    folder.write("cart.prefab", R"({"entities":[{"id":"b1","name":"Cart","components":{"RigidBody":{"mass":8}}},{"id":"b2","name":"Bed","parent":"b1","components":{"Light":{"intensity":4,"range":6}}},
        {"id":"b3","name":"Lamp","parent":"b2","components":{}},{"id":"b4","prefab":"wheel.prefab","parent":"b1","changes":{"a1":{"name":"Front wheel"}}},{"id":"b5","name":"Horn","parent":"b1","components":{}}]})");
    w.clearPrefabCache();
    CHECK(s.loadFile(file.string()));
    int carts = 0;
    for (const Entity e : std::vector<Entity>(s.roots())) {
        if (s.info(e).prefab.empty()) continue;
        ++carts;
        const bool edited = s.transform(e).position.x == 7;
        CHECK(s.get<RigidBody>(e)->mass == 8);
        CHECK(s.get<Light>(child(e, "Bed"))->intensity == (edited ? 9.0f : 4.0f));
        CHECK(s.get<Light>(child(e, "Bed"))->range == 6);
        CHECK(s.valid(child(e, "Horn")));
        CHECK(s.valid(child(e, "Hub")) != edited);
        CHECK(s.transform(child(e, "Lamp")).parent == (edited ? e : child(e, "Bed")));
        CHECK(s.valid(child(e, "Flag")) == edited);
        // A copy is linked too, and has the ids that loading gives it.
        const Entity copy = s.duplicate(e);
        CHECK(s.info(copy).prefab == "cart.prefab" && s.info(child(copy, "Horn")).uuid == prefabId(s.info(copy).uuid, 0xb5));
        s.destroy(copy);
        // A part copied on its own is not.
        const Entity part = s.duplicate(child(e, "Horn"));
        CHECK(s.info(part).source == 0);
        s.destroy(part);
    }
    CHECK(carts == 2);

    // Without its prefab an instance is empty, but saving keeps all of it.
    CHECK(s.saveFile(file.string()));
    std::ifstream full(file);
    const Json kept = Json::parse(full);
    full.close();
    fs::rename(folder.path / "cart.prefab", folder.path / "away.prefab");
    w.clearPrefabCache();
    CHECK(s.loadFile(file.string()) && s.saveFile(file.string()));
    std::ifstream again(file);
    CHECK(byId(Json::parse(again)) == byId(kept));
    fs::rename(folder.path / "away.prefab", folder.path / "cart.prefab");

    // A prefab inside itself is an error, not an endless loop.
    folder.write("wheel.prefab", R"({"entities":[{"id":"a1","name":"Wheel","components":{}},{"id":"a2","prefab":"cart.prefab","parent":"a1"}]})");
    w.clearPrefabCache();
    CHECK(s.loadFile(file.string()));
}

void testScene() {
    Scene s;
    const Entity a = s.create("A");
    const Entity b = s.create("B", a);
    const Entity c = s.create("C", b);
    s.transform(a).position = Vec3{1, 0, 0};
    s.transform(a).rotation = fromEuler(Vec3{0, 90, 0});
    s.transform(b).position = Vec3{0, 0, -2};
    s.markDirty(a);
    s.markDirty(b);
    s.updateTransforms();
    CHECK(near(s.transform(c).world.m[3][0], -1));  // 90 degrees left turns forward into -X.
    CHECK(near(s.transform(c).world.m[3][2], 0));
    s.setParent(c, kNoEntity, true);
    CHECK(near(s.transform(c).position.x, -1));
    s.setParent(a, b);  // A cycle must be refused.
    CHECK(!s.valid(s.transform(a).parent));
    s.setActive(a, false);
    CHECK(!s.activeInHierarchy(b) && s.activeInHierarchy(c));
    s.destroy(a);
    CHECK(!s.valid(a) && !s.valid(b) && s.valid(c) && s.entityCount() == 1);
    const Entity reused = s.create("D");
    CHECK(!s.valid(a) && s.valid(reused));  // Old handles stay invalid when the slot is reused.
}

void testSerialization() {
    int scenes = 0;
    for (const fs::directory_entry& e : fs::directory_iterator(fs::path(ORANGE_DEFAULT_PROJECT) / "scenes")) {
        Scene a;
        Scene b;
        CHECK(a.loadFile(e.path().string()));
        const Json saved = a.save();
        CHECK(b.load(saved));
        CHECK(a.entityCount() > 1 && b.save() == saved);
        ++scenes;
    }
    CHECK(scenes == 4);
    // Hostile or damaged input must not crash.
    Scene s;
    for (const char* text : {"[]", "{}", "{\"entities\": 5}", "{\"entities\": [1, null, {}]}", "{\"entities\": [{\"id\": 7, \"name\": [], \"components\": {\"Transform\": {\"position\": \"x\"}}}]}",
                             "{\"entities\": [{\"id\": \"a\", \"parent\": \"a\"}]}", "{\"entities\": [{\"id\": \"a\", \"parent\": \"b\"}, {\"id\": \"b\", \"parent\": \"a\"}]}"}) {
        s.load(Json::parse(text));
        s.updateTransforms();
        s.save();
    }
}

void testPhysics() {
    // A stack stays up and falls asleep.
    World w;
    box(w.scene, Vec3{0, -0.5f, 0}, Vec3{50, 1, 50}, false);
    std::vector<Entity> stack;
    for (int i = 0; i < 8; ++i) stack.push_back(box(w.scene, Vec3{0, 0.5f + static_cast<float>(i) * 1.01f, 0}, Vec3{1, 1, 1}, true));
    const Entity fast = box(w.scene, Vec3{10, 30, 0}, Vec3{0.2f, 0.2f, 0.2f}, true);
    w.scene.get<RigidBody>(fast)->initialVelocity = Vec3{0, -60, 0};
    w.startPlay();
    for (int i = 0; i < 600; ++i) w.tick();
    for (int i = 0; i < 8; ++i) {
        const Vec3 p = w.scene.transform(stack[static_cast<std::size_t>(i)]).position;
        CHECK(near(p.x, 0, 0.05f) && near(p.z, 0, 0.05f) && near(p.y, 0.5f + static_cast<float>(i), 0.08f));
    }
    CHECK(w.scene.transform(fast).position.y > 0);  // Did not tunnel through the floor.
    if (w.physics.stats().awake != 0) {
        for (const Entity e : w.scene.pool<RigidBody>().entities()) {
            const Vec3 v = w.physics.velocity(e);
            const Vec3 p = w.scene.transform(e).position;
            std::printf("  at %g %g %g velocity %g %g %g\n", p.x, p.y, p.z, v.x, v.y, v.z);
        }
    }
    CHECK(w.physics.stats().awake == 0);
    RayHit hit;
    CHECK(w.physics.raycast(Vec3{0, 20, 0}, Vec3{0, -1, 0}, 100, hit) && hit.entity == stack.back() && near(hit.normal.y, 1, 0.01f));
    CHECK(!w.physics.raycast(Vec3{0, 20, 0}, Vec3{0, 1, 0}, 100, hit));
}

void testCharacters() {
    // A crowd squeezed into one spot must spread out, never sink into the ground.
    World w;
    box(w.scene, Vec3{0, -0.5f, 0}, Vec3{30, 1, 30}, false);
    std::vector<Entity> crowd;
    for (int i = 0; i < 24; ++i) {
        const Entity e = w.scene.create("Walker");
        w.scene.transform(e).position = Vec3{static_cast<float>(i % 5) * 0.2f, 0.2f, static_cast<float>(i / 5) * 0.2f};
        w.scene.add<CharacterController>(e);
        w.scene.markDirty(e);
        crowd.push_back(e);
    }
    w.startPlay();
    for (int i = 0; i < 600; ++i) w.tick();
    for (const Entity e : crowd) CHECK(w.scene.transform(e).position.y > -0.05f && w.scene.transform(e).position.y < 0.5f);
}

void testScripts() {
    const TempFolder folder("scripts");
    folder.write("mover.lua", "local M = {properties = {speed = 2, label = 'x', on = true, offset = vec3(1, 2, 3)}}\n"
                              "function M:start() self.count = 0 end\n"
                              "function M:update(dt) self.count = self.count + 1; self.entity.position = self.entity.position + vec3(self.speed * dt, 0, 0) end\nreturn M\n");
    folder.write("broken.lua", "local M = {}\nfunction M:update(dt) error('on purpose') end\nreturn M\n");
    folder.write("endless.lua", "while true do end\n");
    const Json p = ScriptEngine::readProperties(folder.path / "mover.lua");
    CHECK(p.value("speed", 0.0f) == 2.0f && p.value("on", false) && p["offset"].size() == 3);
    World w;
    w.assets.setRoot(folder.path);
    const Entity a = w.scene.create("A");
    w.scene.add<Script>(a).file = "mover.lua";
    w.scene.get<Script>(a)->properties["speed"] = 4;
    const Entity b = w.scene.create("B");
    w.scene.add<Script>(b).file = "broken.lua";
    w.startPlay();
    for (int i = 0; i < 60; ++i) w.tick();
    CHECK(near(w.scene.transform(a).position.x, 4, 0.01f));
    CHECK(w.scripts.errors() == 1 && w.scene.get<Script>(b)->failed);  // Reported once, then left alone.
    CHECK(w.scripts.evaluate("Scene.find('A').name") == "A");
    CHECK(w.scripts.evaluate("os == nil and io == nil") == "true");  // Projects cannot touch the system.
    w.stopPlay();
}

// Whatever a script does, it comes to an end, and after the same number of steps each time.
void testScriptBudget() {
    const TempFolder folder("budget");
    const char* const endless[] = {
        "local n = 0 while true do n = n + 1 Reached = n end",
        "for i = 1, math.huge do Reached = i end",
        "local n = 0 ::again:: n = n + 1 Reached = n goto again",
        "local n = 0 local function f(k) n = n + 1 Reached = n if k > 0 then f(k - 1) f(k - 1) end end f(90)",
        "local n = 0 local function f() n = n + 1 Reached = n return f() end f()",
        "local n = 0 while true do pcall(function() while true do n = n + 1 Reached = n end end) end",
        "local n = 0 local w = coroutine.wrap(function() while true do n = n + 1 Reached = n end end) w()",
        "local n = 0 for _ in function() return 1 end do n = n + 1 Reached = n end",
        "local n = 0 local t = setmetatable({}, {__index = function() n = n + 1 Reached = n return nil end}) while not t.x do end",
    };
    for (std::size_t k = 0; k < std::size(endless); ++k) {
        std::string reached[2];
        for (std::string& r : reached) {
            const std::string file = "endless" + std::to_string(k) + ".lua";
            folder.write(file.c_str(), std::string("local M = {}\nfunction M:update() Reached = 0 ") + endless[k] + " end\nreturn M\n");
            World w;
            w.assets.setRoot(folder.path);
            const Entity a = w.scene.create("A");
            w.scene.add<Script>(a).file = file;
            w.startPlay();
            w.tick();
            CHECK(w.scripts.errors() == 1 && w.scene.get<Script>(a)->failed);
            r = w.scripts.evaluate("Reached");
        }
        CHECK(reached[0] == reached[1] && std::atof(reached[0].c_str()) > 1000);
    }
    // One script makes another one start, and then does not end.
    folder.write("inner.lua", "return { start = function(self) self.fine = true end }");
    folder.write("outer.lua", "return { update = function() local e = Scene.create('B') e:add('Script').file = 'inner.lua' if e:script().fine then Fine = true end while true do end end }");
    {
        World w;
        w.assets.setRoot(folder.path);
        const Entity a = w.scene.create("A");
        w.scene.add<Script>(a).file = "outer.lua";
        w.startPlay();
        w.tick();
        CHECK(w.scripts.errors() == 1 && w.scene.get<Script>(a)->failed && w.scripts.evaluate("Fine") == "true");
    }
    // The next call has the whole budget again, also in tasks that go on for long.
    folder.write("long.lua", "local M = {}\nfunction M:start() Task.run(function() for i = 1, 40 do for k = 1, 1000000 do end Task.wait(0) end Done = true end) end\n"
                             "function M:update() for i = 1, 1000000 do end end\nreturn M\n");
    World w;
    w.assets.setRoot(folder.path);
    w.scene.add<Script>(w.scene.create("A")).file = "long.lua";
    w.startPlay();
    for (int i = 0; i < 45; ++i) w.tick();
    CHECK(w.scripts.errors() == 0 && w.scripts.evaluate("Done") == "true");
}

void testScriptKit() {
    const TempFolder folder("script_kit");
    folder.write("game.lua", R"lua(
local G = {}
function G:start()
  self.log = {}
  self.volume, self.on = 0.5, false
  self.task = Task.run(function()
    self.log[#self.log + 1] = "a"
    Task.wait(0.5)
    self.log[#self.log + 1] = "b"
    Task.tween(0.25, function(t) self.t = t end)
    Task.wait_until(function() return self.go end)
    self.log[#self.log + 1] = "c"
  end)
  Task.run(function() Task.wait(0.1) error("on purpose") end)
  Task.run(function() Task.wait(0.1) while true do end end)
end
function G:update(dt) self.ticks = (self.ticks or 0) + 1 end
function G:gui(dt)
  self.drawn = (self.drawn or 0) + 1
  if UI.button(100, 100, 200, 40, "Start") then self.started = (self.started or 0) + 1 end
  self.on = UI.toggle(100, 150, 200, 40, "Music", self.on)
  self.volume = UI.slider(100, 200, 200, 40, "Volume", self.volume)
end
return G
)lua");
    folder.write("short.lua", "local S = {}\nfunction S:start() Task.run(function() Task.wait(0.2) Scene.find('Main').name = 'Wrong' end) end\nreturn S\n");
    const std::string file = (folder.path / "saves" / "game.json").string();
    World w;
    w.assets.setRoot(folder.path);
    w.saves.open(file);
    w.input.setActions({{"jump", {"Space", "pad a"}}, {"fire", {"mouse 1", "pad rt", "no such key"}}, {"empty", Json::array()}});
    CHECK(w.input.actions["fire"].size() == 2 && w.input.uses("pad a") && !w.input.uses("pad b"));
    const Entity main = w.scene.create("Main");
    w.scene.add<Script>(main).file = "game.lua";
    const Entity brief = w.scene.create("Brief");
    w.scene.add<Script>(brief).file = "short.lua";
    w.startPlay();
    const auto ask = [&](const char* code) { return w.scripts.evaluate(code); };
    const auto of = [&](const std::string& field) { return w.scripts.evaluate("Scene.find('Main'):script()." + field); };
    w.tick();
    CHECK(ask("#Scene.find('Main'):script().log") == "1");
    w.requestDestroy(brief);
    for (int i = 0; i < 28; ++i) w.tick();
    CHECK(ask("#Scene.find('Main'):script().log") == "1");
    CHECK(w.scripts.errors() == 2 && !w.scene.get<Script>(main)->failed);  // The task stops, the script goes on.
    for (int i = 0; i < 4; ++i) w.tick();
    CHECK(ask("#Scene.find('Main'):script().log") == "2");
    for (int i = 0; i < 20; ++i) w.tick();
    CHECK(of("t") == "1.0" && ask("Task.running(Scene.find('Main'):script().task)") == "true");
    ask("Scene.find('Main'):script().go = true");
    w.tick();
    CHECK(ask("#Scene.find('Main'):script().log") == "3" && ask("Task.running(Scene.find('Main'):script().task)") == "false");

    // Pausing stops the game but not its menu.
    const std::string ticks = of("ticks");
    const std::string drawn = of("drawn");
    ask("Game.pause(true)");
    for (int i = 0; i < 10; ++i) w.tick();
    CHECK(of("ticks") == ticks && of("drawn") != drawn && !w.ui.empty());
    // The mouse clicks what is under it. Arrow keys and the gamepad move a focus.
    const auto press = [&](const std::function<void(bool)>& set) {
        set(true);
        w.tick();
        set(false);
        w.tick();
    };
    w.input.cursor = {150, 120};
    w.tick();
    press([&](bool down) { w.input.setButton(1, down); });
    CHECK(of("started") == "1");
    w.input.cursor = {250, 220};
    press([&](bool down) { w.input.setButton(1, down); });
    CHECK(of("volume") == "0.75" && of("started") == "1" && ask("UI.hovered()") == "true");
    w.input.cursor = {600, 600};
    press([&](bool down) { w.input.setPad(11, down); });
    press([&](bool down) { w.input.setPad(0, down); });
    CHECK(of("on") == "true" && ask("Input.pad_used()") == "true" && ask("UI.hovered()") == "false");
    press([&](bool down) { w.input.setKey(Input::scancode("Up"), down); });
    press([&](bool down) { w.input.setKey(Input::scancode("Return"), down); });
    CHECK(of("started") == "2");
    ask("Game.pause(false)");
    w.tick();
    CHECK(of("ticks") != ticks);

    // Actions.
    CHECK(ask("Input.action('jump')") == "false");
    w.input.setPad(0, true);
    CHECK(ask("Input.action('jump')") == "true" && ask("Input.action_pressed('jump')") == "true" && ask("Input.last_pressed()") == "pad a");
    w.tick();
    CHECK(ask("Input.action('jump')") == "true" && ask("Input.action_pressed('jump')") == "false");
    w.input.setPadAxis(5, 0.4f);
    CHECK(ask("Input.action('fire')") == "false" && ask("select(2, Input.action('fire')) > 0.35") == "true");
    w.input.setPadAxis(5, 0.9f);
    CHECK(ask("Input.action_pressed('fire')") == "true");
    CHECK(ask("#Input.bind('jump', {'J', 'nothing'})") == "1");
    w.input.setKey(Input::scancode("J"), true);
    CHECK(ask("Input.action('jump')") == "true");

    // What is saved comes back, also from the file. A broken file does no harm.
    ask("Save.set('level', 3)");
    ask("Save.set('place', vec3(1, 2.5, 3))");
    ask("Save.set('items', {{name = 'key', count = 2}, {name = 'rope'}})");
    ask("Save.set('gone', 1)");
    ask("Save.set('gone', nil)");
    CHECK(ask("Save.get('level') + 1") == "4" && ask("Save.get('nothing', 'x')") == "x" && ask("Save.get('gone')") == "ok");
    const int errors = w.scripts.errors();
    ask("Save.set('bad', {1, a = 2})");
    ask("Save.set('bad', print)");
    ask("local t = {} t.t = t Save.set('bad', t)");
    CHECK(w.scripts.errors() == errors + 3);
    w.stopPlay();
    World again;
    again.saves.open(file);
    again.startPlay();
    CHECK(again.scripts.evaluate("Save.get('place').y == 2.5 and Save.get('items')[1].count == 2 and math.type(Save.get('level')) == 'integer'") == "true");
    CHECK(again.scripts.evaluate("Save.get('place') + vec3(1, 0, 0)") == "(2.000, 2.500, 3.000)");
    again.stopPlay();
    std::ofstream(file) << "{ broken";
    again.saves.open(file);
    CHECK(again.saves.values.empty() && std::filesystem::exists(file + ".broken"));
}

void testAssets() {
    const TempFolder folder("assets");
    folder.write("quad.obj", "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nvt 0 0\nvn 0 0 1\nf 1/1/1 2/1/1 3/1/1 4/1/1\n");
    folder.write("bad.obj", "v 0 0 0\nf 1 2 900\nf -7 x 2\n");
    folder.write("bad.glb", std::string("glTF\2\0\0\0\xff\xff\xff\x7f", 12));
    folder.write("bad.ogt", "OGT1....");
    AssetLibrary assets;
    assets.setRoot(folder.path);
    const Json prefab = assets.importModel("quad.obj");
    CHECK(prefab.is_object() && !prefab["entities"].empty());
    Scene s;
    CHECK(s.valid(s.loadSubtree(prefab)));
    CHECK(s.pool<MeshRenderer>().size() == 1);
    const MeshAsset& quad = assets.meshes()[static_cast<std::size_t>(assets.mesh(s.pool<MeshRenderer>().data()[0].mesh))];
    CHECK(quad.lods.at(0).indexCount == 6);
    float distance = 100;
    CHECK(AssetLibrary::rayMesh(quad, Vec3{0.5f, 0.5f, 5}, Vec3{0, 0, -1}, distance) && near(distance, 5));
    distance = 100;
    CHECK(!AssetLibrary::rayMesh(quad, Vec3{1.5f, 0.5f, 5}, Vec3{0, 0, -1}, distance));
    assets.importModel("bad.obj");
    assets.importModel("bad.glb");
    assets.importModel("missing.gltf");
    assets.texture("bad.ogt", true);
    for (const char* name : AssetLibrary::builtinMeshes()) {
        const MeshAsset& m = assets.meshes()[static_cast<std::size_t>(assets.mesh(name))];
        CHECK(!m.vertices.empty() && !m.lods.empty() && m.radius > 0);
        for (std::size_t i = 1; i < m.lods.size(); ++i) CHECK(m.lods[i].indexCount < m.lods[i - 1].indexCount && m.lods[i].error >= m.lods[i - 1].error);
        for (const std::uint32_t i : m.indices) CHECK(i < m.vertices.size());
    }
}

void testTextures() {
#ifdef ORANGE_TEXCOMP
    const TempFolder folder("textures");
    const int w = 100;  // Not a multiple of four on purpose.
    const int h = 37;
    std::vector<unsigned char> pixels;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) pixels.insert(pixels.end(), {static_cast<unsigned char>(x * 2), static_cast<unsigned char>(y * 6), 128, 255});
    }
    CHECK(stbi_write_png((folder.path / "in.png").string().c_str(), w, h, 4, pixels.data(), w * 4) != 0);
    AssetLibrary assets;
    assets.setRoot(folder.path);
    const std::pair<const char*, unsigned> modes[] = {{"--color", 7}, {"--normal", 5}, {"--mask", 4}};
    for (const auto& [mode, format] : modes) {
        const std::string name = std::string("out") + std::to_string(format) + ".ogt";
        const std::string command = std::string("\"") + ORANGE_TEXCOMP + "\" \"" + (folder.path / "in.png").string() + "\" \"" + (folder.path / name).string() + "\" " + mode;
        CHECK(std::system(command.c_str()) == 0);
        const TextureAsset& t = assets.textures()[static_cast<std::size_t>(assets.texture(name, format == 7))];
        CHECK(t.blockFormat == format && t.width == 100 && t.height == 37 && t.mips == 7);
    }
#endif
}

// Imports: compressed in the background, kept on disk, found again, and shipped with a game.
void testImport() {
    const TempFolder folder("import");
    const auto picture = [&](const char* name, int size, int seed) {
        std::vector<unsigned char> p;
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) p.insert(p.end(), {static_cast<unsigned char>((x * 3 + seed) & 255), static_cast<unsigned char>(y & 255), 90, static_cast<unsigned char>(x < size / 2 ? 255 : 0)});
        }
        CHECK(stbi_write_png((folder.path / name).string().c_str(), size, size, 4, p.data(), size * 4) != 0);
    };
    const int seed = static_cast<int>(std::chrono::steady_clock::now().time_since_epoch().count() & 0xFFFF);  // Not in the cache yet.
    picture("a.png", 256, seed);
    picture("small.png", 32, seed);
    folder.write("broken.png", "not a picture");
    const auto of = [](AssetLibrary& a, int id) -> const TextureAsset& { return a.textures()[static_cast<std::size_t>(id)]; };
    AssetLibrary first;
    first.setRoot(folder.path);
    const int color = first.texture("a.png", true);
    const int normal = first.texture("a.png", false, true);
    const int small = first.texture("small.png", true);
    const int broken = first.texture("broken.png", true);
    const int thumb = first.thumbnail("a.png");
    CHECK(color > 0 && normal > 0 && color != normal && of(first, color).pending && first.texture("a.png", true) == color);
    CHECK(first.texture("nothing.png", true) == 0);
    const std::uint64_t version = first.materialVersion;
    first.finish();
    CHECK(first.materialVersion != version);
    const TextureAsset& t = of(first, color);
    CHECK(!t.pending && t.blockFormat == 7 && t.width == 256 && t.mips == 9 && t.top == 2 && t.file != nullptr && t.data.size() == 64 * 64 + 32 * 32 + 256 + 64 + 16 * 3);
    CHECK(of(first, normal).blockFormat == 5 && of(first, small).blockFormat == 0 && of(first, small).file == nullptr && of(first, small).mips == 6);
    CHECK(of(first, thumb).width == 128 && of(first, thumb).blockFormat == 0);
    CHECK(first.texture("broken.png", true) == 0 && !of(first, broken).pending);
    std::vector<std::uint8_t> top;
    CHECK(t.file->read(0, 1, top) && top.size() == 256 * 256);
    CHECK(first.textureBytes(color) == 256 * 256 + 128 * 128 + t.data.size());

    // The next start has it at once.
    AssetLibrary second;
    second.setRoot(folder.path);
    const int again = second.texture("a.png", true);
    CHECK(!of(second, again).pending && second.loading() == 0 && of(second, again).data == t.data);

    // A copy elsewhere is recognized by its contents, a changed file is not mistaken for the old one.
    fs::copy_file(folder.path / "a.png", folder.path / "b.png");
    const int copy = second.texture("b.png", true);
    second.finish();
    CHECK(of(second, copy).file->path == t.file->path);
    picture("a.png", 128, seed + 1);
    fs::last_write_time(folder.path / "a.png", fs::last_write_time(folder.path / "a.png") + std::chrono::seconds(3));
    CHECK(second.pollChanges());
    second.finish();
    CHECK(of(second, again).width == 128);

    // Meshes come back exactly as they were built.
    const fs::path model = fs::path(ORANGE_PROJECTS) / "templates" / "third_person" / "models" / "character.glb";
    fs::copy_file(model, folder.path / "c.glb");
    AssetLibrary third;
    third.setRoot(folder.path);
    third.importModel("c.glb");
    AssetLibrary fourth;
    fourth.setRoot(folder.path);
    fourth.importModel("c.glb");
    CHECK(third.meshes().size() == fourth.meshes().size() && third.meshes().size() > 1);
    for (std::size_t i = 0; i < third.meshes().size(); ++i) {
        const MeshAsset& a = third.meshes()[i];
        const MeshAsset& b = fourth.meshes()[i];
        CHECK(a.name == b.name && a.indices == b.indices && a.vertices.size() == b.vertices.size() && a.skin.size() == b.skin.size() && a.lods.size() == b.lods.size());
        CHECK(std::memcmp(a.vertices.data(), b.vertices.data(), a.vertices.size() * sizeof(PackedVertex)) == 0 && a.radius == b.radius && a.uvDensity == b.uvDensity);
    }

    // An exported game brings its own.
    second.importModel("c.glb");
    const fs::path game = folder.path / "game";
    CHECK(second.shipCache(game) >= 3);
    fs::copy_file(folder.path / "b.png", game / "b.png");
    fs::last_write_time(game / "b.png", fs::file_time_type::clock::now() - std::chrono::hours(999));
    AssetLibrary player;
    player.setRoot(game);
    const int shipped = player.texture("b.png", true);
    CHECK(!of(player, shipped).pending && of(player, shipped).file->path.parent_path().filename() == "cache" && of(player, shipped).data == t.data);
}

// Changes the description in a .glb file, its data stays.
void editGlb(const fs::path& file, const std::function<void(Json&)>& edit) {
    std::ifstream in(file, std::ios::binary);
    std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::uint32_t size = 0;
    std::memcpy(&size, all.data() + 12, 4);
    Json j = Json::parse(all.substr(20, size));
    edit(j);
    std::string text = j.dump();
    text.resize((text.size() + 3) / 4 * 4, ' ');
    const std::string rest = all.substr(20 + size);
    const std::uint32_t total = static_cast<std::uint32_t>(20 + text.size() + rest.size());
    const std::uint32_t length = static_cast<std::uint32_t>(text.size());
    std::string out = all.substr(0, 8);
    out.append(reinterpret_cast<const char*>(&total), 4).append(reinterpret_cast<const char*>(&length), 4).append("JSON").append(text).append(rest);
    const auto before = fs::last_write_time(file);
    std::ofstream(file, std::ios::binary) << out;
    fs::last_write_time(file, before + std::chrono::seconds(2));
}

// tests/data/import.glb comes from Blender, made by tools/make_import_test.py.
// What is written as a model comes back as the same one.
void testModelExport() {
    const TempFolder folder("export");
    fs::create_directories(folder.path / "materials");
    std::vector<std::uint8_t> pixels(8 * 8 * 4, 255);
    for (std::size_t i = 0; i < pixels.size(); i += 4) pixels[i] = static_cast<std::uint8_t>(i);
    stbi_write_png((folder.path / "spots.png").string().c_str(), 8, 8, 4, pixels.data(), 32);
    stbi_write_tga((folder.path / "rough.tga").string().c_str(), 8, 8, 4, pixels.data());
    folder.write("materials/spots.mat", R"({"baseColor": [0.5, 0.25, 1, 1], "roughness": 0.3, "albedoMap": "spots.png", "ormMap": "rough.tga", "uvScale": 2, "alphaCut": 0.5, "twoSided": true})");
    folder.write("materials/lamp.mat", R"({"emissive": [2, 1, 0], "emissiveStrength": 5})");
    ShapeAsset shape;
    PolyRecipe recipe;
    recipe.kind = PolyRecipe::Stairs;
    shape.mesh = make(recipe);
    shape.mesh.faces[0].slot = 1;
    shape.materials = {"materials/lamp.mat"};
    CHECK(shape.write(folder.path / "steps.shape"));
    World w;
    w.assets.setRoot(folder.path);
    Scene& s = w.scene;
    const Entity top = s.create("Top");
    s.transform(top).position = Vec3{1, 2, 3};
    s.transform(top).rotation = fromEuler(Vec3{0, 30, 0});
    s.transform(top).scale = Vec3{2, 2, 2};
    const Entity steps = s.create("Steps");
    s.setParent(steps, top);
    s.transform(steps).position = Vec3{1, 0, 0};
    s.add<MeshRenderer>(steps) = MeshRenderer{"steps.shape", "materials/spots.mat"};
    for (int i = 0; i < 3; ++i) {
        const Entity ball = s.create("Ball " + std::to_string(i));
        s.setParent(ball, steps);
        s.transform(ball).position = Vec3{0, static_cast<float>(i), 4};
        s.add<MeshRenderer>(ball) = MeshRenderer{"builtin:sphere", "materials/lamp.mat"};
    }
    const Entity hidden = s.create("Hidden");
    s.add<MeshRenderer>(hidden).visible = false;
    w.frame(0.01f);
    const auto measure = [](World& of) {
        of.scene.updateTransforms();
        Vec3 lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f}, middle{};
        std::size_t triangles = 0;
        float normals = 0;
        for (const Entity e : of.scene.pool<MeshRenderer>().entities()) {
            if (!of.scene.get<MeshRenderer>(e)->visible) continue;
            const MeshAsset& m = of.assets.meshes()[static_cast<std::size_t>(of.assets.mesh(of.scene.get<MeshRenderer>(e)->mesh))];
            triangles += m.lods[0].indexCount / 3;
            for (std::size_t i = 0; i < m.lods[0].indexCount; ++i) {
                const PackedVertex& v = m.vertices[m.indices[m.lods[0].firstIndex + i]];
                const Vec3 p = transformPoint(of.scene.transform(e).world, v.position);
                lo = minVec(lo, p);
                hi = maxVec(hi, p);
                middle = middle + p * 0.001f;
                // How far the normals agree with the face, which is turned the right way then.
                const Vec2 n{static_cast<float>(v.normal[0]) / 32767.0f, static_cast<float>(v.normal[1]) / 32767.0f};
                const float z = 1 - std::fabs(n.x) - std::fabs(n.y);
                const float fold = std::max(-z, 0.0f);
                const auto corner = [&](std::size_t k) { return m.vertices[m.indices[m.lods[0].firstIndex + i / 3 * 3 + k]].position; };
                normals += dot(normalizedOrZero(Vec3{n.x + (n.x >= 0 ? -fold : fold), n.y + (n.y >= 0 ? -fold : fold), z}), normalizedOrZero(cross(corner(1) - corner(0), corner(2) - corner(0))));
            }
        }
        return std::make_tuple(lo, hi, middle, triangles, normals);
    };
    GltfReport report;
    CHECK(writeGltf(s, w.assets, {hidden}, folder.path / "none.glb") != "" && !fs::exists(folder.path / "none.glb"));
    const std::string trouble = writeGltf(s, w.assets, {top, steps, hidden}, folder.path / "out.glb", &report);
    CHECK(trouble.empty() && report.objects == 5 && report.meshes == 3 && report.materials == 2 && report.pictures == 2 && report.notes.empty());
    World back;
    back.assets.setRoot(folder.path);
    const Entity copy = back.instantiate("out.glb");
    CHECK(back.scene.valid(copy) && back.scene.find("Ball 2") != kNoEntity && back.scene.find("Hidden") == kNoEntity);
    const auto [lo, hi, middle, triangles, normals] = measure(w);
    const auto [lo2, hi2, middle2, triangles2, normals2] = measure(back);
    CHECK(triangles == triangles2 && triangles == report.triangles && length(lo - lo2) < 1e-4f && length(hi - hi2) < 1e-4f && length(middle - middle2) < 1e-3f && near(normals, normals2, 1) && normals > 0.95f * 3 * static_cast<float>(triangles));
    int spots = 0;
    int lamps = 0;
    for (const MaterialAsset& m : back.assets.materials()) {
        if (m.name.ends_with("mat:spots")) {
            ++spots;
            CHECK(near(m.baseColor.y, 0.25f) && near(m.roughness, 0.3f) && near(m.uvScale, 2) && near(m.alphaCut, 0.5f) && m.twoSided);
            CHECK(back.assets.texture(m.albedoMap, true) != 0 && back.assets.texture(m.ormMap, false) != 0);
        }
        if (m.name.ends_with("mat:lamp")) {
            ++lamps;
            CHECK(near(m.emissive.x * m.emissiveStrength, 10, 0.001f) && near(m.emissive.y * m.emissiveStrength, 5, 0.001f));
        }
    }
    CHECK(spots == 1 && lamps == 1);

    // Somebody with bones, from a model and from a shape: every point is in the same place in every clip afterwards.
    fs::copy_file(fs::path(ORANGE_PROJECTS) / "templates" / "third_person" / "models" / "character.glb", folder.path / "character.glb");
    ShapeAsset worm;
    recipe.kind = PolyRecipe::Cylinder;
    recipe.size = {0.5f, 2, 0.5f};
    worm.mesh = make(recipe);
    PolySelection all;
    for (int f = 0; f < static_cast<int>(worm.mesh.faces.size()); ++f) all.faces.push_back(f);
    CHECK(worm.mesh.subdivide(all, 2));
    Vec3 low = worm.mesh.points[0];
    for (const Vec3& p : worm.mesh.points) low = minVec(low, p);
    worm.bones.add("Low", -1, {0, low.y, 0}, {0, low.y + 1, 0});
    worm.bones.add("High", 0, {0, low.y + 1, 0}, {0, low.y + 2, 0});
    worm.bones.clips.push_back({"Bow", 1, true, true, {}});
    worm.bones.setKey(0, 1, 0, {});
    worm.bones.setKey(0, 1, 0.5f, {{0, 0.1f, 0}, axisAngle({1, 0, 0}, 1.2f), {1, 1, 1}});
    CHECK(worm.bones.share(worm.mesh) && worm.write(folder.path / "worm.shape"));
    World moving;
    moving.assets.setRoot(folder.path);
    const Entity man = moving.instantiate("character.glb");
    moving.scene.transform(man).position = Vec3{3, 0, 1};
    moving.scene.markDirty(man);
    std::vector<Entity> saved{man};
    for (int i = 0; i < 2; ++i) {
        const Entity one = moving.scene.create("Worm " + std::to_string(i));
        moving.scene.transform(one).position = Vec3{0, 0, static_cast<float>(i) * 2};
        moving.scene.markDirty(one);
        moving.scene.add<MeshRenderer>(one).mesh = "worm.shape";
        moving.scene.add<Animator>(one).rig = "worm.shape";
        saved.push_back(one);
    }
    moving.scene.updateTransforms();
    CHECK(writeGltf(moving.scene, moving.assets, saved, folder.path / "moving.glb", &report).empty() && report.notes.empty());
    // Every clip sets the same bones, or what one clip leaves behind would be seen in the next one.
    editGlb(folder.path / "moving.glb", [&](Json& j) {
        std::map<std::string, std::set<std::pair<int, std::string>>> sets;
        for (const Json& a : j["animations"]) {
            for (const Json& c : a["channels"]) sets[a["name"]].insert({c["target"]["node"].get<int>(), c["target"]["path"].get<std::string>()});
        }
        CHECK(sets.size() == static_cast<std::size_t>(report.clips) && sets["Idle"].size() > 10);
        for (const auto& [name, set] : sets) CHECK(name == "Bow" || set == sets["Idle"]);
    });
    World after;
    after.assets.setRoot(folder.path);
    after.instantiate("moving.glb");
    after.scene.updateTransforms();
    const Rig* rig = after.assets.rig("moving.glb");
    const Rig* was = moving.assets.rig("character.glb");
    CHECK(rig != nullptr && was != nullptr && report.clips == static_cast<int>(was->clips.size()) + 1 && rig->clips.size() == was->clips.size() + 1);
    // Where the skin is: sums that do not depend on the order of the points.
    const auto skinned = [](World& of, const std::string& clip, float time) {
        std::vector<Vec3> out;
        std::vector<Mat4> nodes;
        for (const Entity e : of.scene.pool<MeshRenderer>().entities()) {
            const MeshAsset& m = of.assets.meshes()[static_cast<std::size_t>(of.assets.mesh(of.scene.get<MeshRenderer>(e)->mesh))];
            const Entity owner = AnimationSystem::animatorOf(of.scene, e);
            const Rig* r = owner != kNoEntity ? of.assets.rig(of.scene.get<Animator>(owner)->rig) : nullptr;
            if (r == nullptr || m.skin.empty()) continue;
            r->pose(r->findClip(clip), time, -1, 0, 1, nodes);
            for (std::size_t i = 0; i < m.lods[0].indexCount; ++i) {
                const std::uint32_t v = m.indices[m.lods[0].firstIndex + i];
                Vec3 p{};
                for (std::size_t k = 0; k < 4; ++k) {
                    if (m.skin[v].weights[k] == 0) continue;
                    const Rig::Joint& j = r->joints[m.skin[v].joints[k]];
                    p += transformPoint(nodes[static_cast<std::size_t>(j.node)] * j.inverseBind, m.vertices[v].position) * (static_cast<float>(m.skin[v].weights[k]) / 255.0f);
                }
                out.push_back(transformPoint(of.scene.transform(e).world, p));
            }
        }
        Vec3 lower{1e9f, 1e9f, 1e9f}, upper{-1e9f, -1e9f, -1e9f}, sum{};
        for (const Vec3& p : out) {
            lower = minVec(lower, p);
            upper = maxVec(upper, p);
            sum += p * (1.0f / static_cast<float>(out.size()));
        }
        return std::make_tuple(lower, upper, sum, out.size());
    };
    for (const std::string& clip : {std::string("Bow"), was->clips[0].name, was->clips.back().name}) {
        for (const float time : {0.0f, 0.21f, 0.5f, 0.77f}) {
            const auto [a, b, c, n] = skinned(moving, clip, time);
            const auto [a2, b2, c2, n2] = skinned(after, clip, time);
            CHECK(n == n2 && n > 1000 && length(a - a2) < 3e-3f && length(b - b2) < 3e-3f && length(c - c2) < 1e-3f);
        }
    }
}

void testBlenderImport() {
    const TempFolder folder("blender");
    const fs::path file = folder.path / "a.glb";
    fs::copy_file(fs::path(ORANGE_TEST_DATA) / "import.glb", file);
    World w;
    AssetLibrary& assets = w.assets;
    assets.setRoot(folder.path);
    const Entity top = w.instantiate("a.glb", nullptr, nullptr, true);
    CHECK(w.scene.valid(top) && w.scene.info(top).prefab == "a.glb" && w.scene.info(top).name == "a");
    const auto of = [&](const char* name) -> Entity {
        for (const Entity e : w.scene.pool<MeshRenderer>().entities()) {
            for (Entity p = e; w.scene.valid(p); p = w.scene.transform(p).parent) {
                if (w.scene.info(p).name == name) return e;
            }
        }
        return kNoEntity;
    };
    const auto material = [&](const char* name) { return assets.materials()[static_cast<std::size_t>(assets.material(w.scene.get<MeshRenderer>(of(name))->material))]; };
    CHECK(w.scene.valid(of("Leaf")) && w.scene.valid(of("Glow")) && w.scene.valid(of("Crate")));
    CHECK(material("Leaf").alphaCut > 0.3f && material("Leaf").twoSided && !material("Leaf").transparent);
    CHECK(material("Crate").alphaCut == 0);
    CHECK(!material("Glow").emissiveMap.empty() && assets.texture(material("Glow").emissiveMap, true) != 0);

    // Lights and cameras. Blender's watts come back: 300 W over the whole sphere, and a sun of strength 3.
    int lights[3] = {};
    for (const Light& l : w.scene.pool<Light>().data()) {
        ++lights[l.type];
        CHECK(l.type == Light::Directional ? near(l.intensity, 3, 0.01f) : near(l.intensity, 300 / (4 * 3.14159265f), 0.05f));
        if (l.type == Light::Spot) CHECK(l.outerAngle > l.innerAngle && near(l.outerAngle, 22.5f, 0.1f));
    }
    CHECK(lights[0] == 1 && lights[1] == 1 && lights[2] == 1);
    CHECK(w.scene.pool<Camera>().size() == 1 && near(w.scene.pool<Camera>().data()[0].fov, 32.3f, 0.1f) && !w.scene.pool<Camera>().data()[0].primary);

    // Numbers keep working for scenes that were made when parts had no names.
    const std::string leafMesh = w.scene.get<MeshRenderer>(of("Leaf"))->mesh;
    const std::string leafMaterial = w.scene.get<MeshRenderer>(of("Leaf"))->material;
    CHECK(leafMesh.find("#mesh") == std::string::npos && leafMaterial.find("#mat:") != std::string::npos);
    int numbered = 0;
    for (int i = 0; i < 8; ++i) numbered += assets.mesh("a.glb#mesh" + std::to_string(i) + ".0") == assets.mesh(leafMesh) ? 1 : 0;
    CHECK(numbered == 1);

    // The file changes: another object in front, so every number is different, the leaf twice as wide and no glow.
    const int leafId = assets.mesh(leafMesh);
    const float radius = assets.meshes()[static_cast<std::size_t>(leafId)].radius;
    const Json before = *w.prefabEntities("a.glb");
    const std::size_t clips = assets.rig("a.glb")->clips.size();
    const Rig* rig = assets.rig("a.glb");
    CHECK(clips == 2 && assets.collision(leafMesh) != nullptr);
    CHECK(!assets.pollChanges() && !w.prefabsChanged());
    editGlb(file, [](Json& j) {
        Json extra = j["meshes"][0];
        extra["name"] = "Extra";
        j["meshes"].insert(j["meshes"].begin(), extra);
        for (Json& n : j["nodes"]) {
            if (n.contains("mesh")) n["mesh"] = n["mesh"].get<int>() + 1;
        }
        j["nodes"].push_back({{"name", "Extra"}, {"mesh", 0}});
        j["scenes"][0]["nodes"].push_back(j["nodes"].size() - 1);
        for (Json& m : j["materials"]) {
            if (m["name"] == "Holes") m["alphaCutoff"] = 0.9;
            m.erase("emissiveTexture");
        }
        j["animations"].erase(1);
        j["meshes"].erase(0);
        j["meshes"].insert(j["meshes"].begin(), extra);
        for (Json& m : j["meshes"]) {
            if (m["name"] == "Plane") m["primitives"] = extra["primitives"];
        }
    });
    CHECK(!assets.pollChanges(false));
    CHECK(assets.pollChanges() && w.prefabsChanged());
    CHECK(assets.mesh(leafMesh) == leafId && assets.meshes()[static_cast<std::size_t>(leafId)].radius != radius);
    CHECK(assets.materials()[static_cast<std::size_t>(assets.material(leafMaterial))].alphaCut > 0.8f && material("Glow").emissiveMap.empty());
    CHECK(assets.rig("a.glb") == rig && rig->clips.size() == 1 && rig->version == 2);
    w.clearPrefabCache();
    const Json after = *w.prefabEntities("a.glb");
    // The same objects have the same ids, whatever was added.
    std::unordered_map<std::string, std::string> names;
    for (const Json& e : after["entities"]) names[e["id"]] = e["name"];
    for (const Json& e : before["entities"]) CHECK(names[e["id"]] == e["name"].get<std::string>());
    CHECK(names.size() > before["entities"].size());

    // Caught while it is being written: what was there stays, and the finished file is read.
    std::ifstream in(file, std::ios::binary);
    const std::string whole((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::ofstream(file, std::ios::binary) << whole.substr(0, whole.size() / 2);
    fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(4));
    CHECK(!assets.pollChanges() && *w.prefabEntities("a.glb") == after && !assets.meshes()[static_cast<std::size_t>(leafId)].indices.empty());
    std::ofstream(file, std::ios::binary) << whole;
    fs::last_write_time(file, fs::last_write_time(file) + std::chrono::seconds(8));
    CHECK(assets.pollChanges());

    // An object that is gone takes its shape with it.
    editGlb(file, [](Json& j) {
        for (Json& m : j["meshes"]) {
            if (m["name"] == "Plane") m["name"] = "Petal";
        }
    });
    CHECK(assets.pollChanges() && assets.meshes()[static_cast<std::size_t>(leafId)].indices.empty() && assets.collision(leafMesh) == nullptr);
}

std::string base64(const void* data, std::size_t size) {
    static const char kLetters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const auto* p = static_cast<const unsigned char*>(data);
    std::string out;
    for (std::size_t i = 0; i < size; i += 3) {
        const std::uint32_t v = static_cast<std::uint32_t>(p[i] << 16 | (i + 1 < size ? p[i + 1] << 8 : 0) | (i + 2 < size ? p[i + 2] : 0));
        for (std::size_t k = 0; k < 4; ++k) out += i + k > size ? '=' : kLetters[v >> (18 - 6 * k) & 63];
    }
    return out;
}

void testShapeKeys() {
    const TempFolder folder("shapes");
    const fs::path file = folder.path / "a.glb";
    fs::copy_file(fs::path(ORANGE_TEST_DATA) / "import.glb", file);
    // A clip that opens the smile within a second and the other key half as far. Before, the smile rests at a quarter.
    const float clip[] = {0, 1, 0, 0, 1, 0.5f};
    editGlb(file, [&](Json& j) {
        int node = 0;
        while (j["nodes"][static_cast<std::size_t>(node)]["name"] != "Face") ++node;
        const std::size_t buffer = j["buffers"].size();
        const std::size_t view = j["bufferViews"].size();
        const std::size_t accessor = j["accessors"].size();
        j["buffers"].push_back({{"byteLength", sizeof clip}, {"uri", "data:application/octet-stream;base64," + base64(clip, sizeof clip)}});
        j["bufferViews"].push_back({{"buffer", buffer}, {"byteLength", sizeof clip}});
        j["accessors"].push_back({{"bufferView", view}, {"componentType", 5126}, {"count", 2}, {"type", "SCALAR"}, {"min", {0}}, {"max", {1}}});
        j["accessors"].push_back({{"bufferView", view}, {"byteOffset", 8}, {"componentType", 5126}, {"count", 4}, {"type", "SCALAR"}});
        j["animations"].push_back({{"name", "Laugh"}, {"samplers", {{{"input", accessor}, {"output", accessor + 1}}}}, {"channels", {{{"sampler", 0}, {"target", {{"node", node}, {"path", "weights"}}}}}}});
    });
    World w;
    w.assets.setRoot(folder.path);
    const Entity top = w.instantiate("a.glb");
    const Entity face = w.scene.find("Face");
    CHECK(w.scene.valid(top) && w.scene.valid(face) && w.scene.get<ShapeKeys>(face) != nullptr);
    const MeshAsset& mesh = w.assets.meshes()[static_cast<std::size_t>(w.assets.mesh(w.scene.get<MeshRenderer>(face)->mesh))];
    CHECK(mesh.shapes.names == std::vector<std::string>({"Smile", "Wide"}) && near(mesh.shapes.rest[0], 0.25f) && mesh.shapes.deltas.size() == 2 * mesh.vertices.size());
    // The second key makes it 1.8 times as wide, and as it was made on top of the first one, 1.6 times as high. Culling knows how far that goes.
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        const Vec3 d = mesh.shapes.deltas[mesh.vertices.size() + i].position;
        CHECK(near(d.x, mesh.vertices[i].position.x * 0.8f, 0.001f) && near(d.y, mesh.vertices[i].position.y * 0.6f, 0.001f) && near(d.z, 0, 0.001f));
        if (length(mesh.vertices[i].position + d - mesh.center) > mesh.radius) CHECK(false);
    }

    // What the GPU gets: pairs of key and share.
    Animator& a = *w.scene.get<Animator>(top);
    const auto shares = [&](float& smile, float& wide) {
        w.scene.updateTransforms();
        w.animation.buildPalettes(w.scene, w.assets, Vec3{}, 0);
        bool shaped = false;
        const std::uint32_t at = w.animation.paletteFor(w.scene, face, shaped);
        CHECK(shaped && at > 0);
        const float* rows = w.animation.palettes()[at - 1].rows;
        CHECK(rows[1] == 0);  // It hangs below a skeleton, but has no joints itself.
        smile = wide = 0;
        for (int n = 0; n < static_cast<int>(rows[0]); ++n) (rows[2 + n * 2] == 0 ? smile : wide) = rows[3 + n * 2];
    };
    float smile = 0;
    float wide = 0;
    a.fade = 0;
    a.clip = "Wave";
    w.animation.advance(w.scene, w.assets, 0.0f);
    shares(smile, wide);
    CHECK(near(smile, 0.25f) && near(wide, 0));
    a.clip = "Laugh";
    w.animation.advance(w.scene, w.assets, 0.0f);
    w.animation.advance(w.scene, w.assets, 0.5f);
    shares(smile, wide);
    CHECK(near(smile, 0.5f, 0.01f) && near(wide, 0.25f, 0.01f));
    // What a script or the Inspector changes is added to the clip.
    for (auto& [name, value] : w.scene.get<ShapeKeys>(face)->values) value += name == "Wide" ? 0.5f : 0.0f;
    shares(smile, wide);
    CHECK(near(smile, 0.5f, 0.01f) && near(wide, 0.75f, 0.01f));
    // Halfway from one clip to another.
    a.fade = 1;
    a.clip = "Wave";
    w.animation.advance(w.scene, w.assets, 0.25f);
    shares(smile, wide);
    CHECK(smile > 0.5f && smile < 0.74f);

    // Saved and loaded, and removed.
    Scene again;
    CHECK(again.load(w.scene.save()) && again.save() == w.scene.save());
    CHECK(again.get<ShapeKeys>(again.find("Face"))->values == w.scene.get<ShapeKeys>(face)->values);
    CHECK(w.assets.shapeKeys(w.scene, face).values[0] == std::make_pair(std::string("Smile"), 0.25f));
    w.scene.remove<ShapeKeys>(face);
    w.animation.buildPalettes(w.scene, w.assets, Vec3{}, 0);
    bool shaped = true;
    w.animation.paletteFor(w.scene, face, shaped);
    CHECK(!shaped);

    // By script.
    folder.write("s.lua", "return {update = function(self) local k = self.entity:get('ShapeKeys') k.Wide = k.Smile + 0.125 end}");
    World scripted;
    scripted.assets.setRoot(folder.path);
    scripted.instantiate("a.glb");
    const Entity other = scripted.scene.find("Face");
    scripted.scene.add<Script>(other).file = "s.lua";
    scripted.startPlay();
    scripted.tick();
    CHECK(near(scripted.scene.get<ShapeKeys>(other)->values[1].second, 0.375f));
}

// The same scene, squeezed with Draco, gives the same shapes. Damaged files are refused.
void testCompressedModels() {
    const TempFolder folder("compressed");
    fs::copy_file(fs::path(ORANGE_TEST_DATA) / "import.glb", folder.path / "a.glb");
    fs::copy_file(fs::path(ORANGE_TEST_DATA) / "import_draco.glb", folder.path / "b.glb");
    AssetLibrary assets;
    assets.setRoot(folder.path);
    const Json plain = assets.importModel("a.glb");
    const Json packed = assets.importModel("b.glb");
    CHECK(plain["entities"].size() == packed["entities"].size());
    int compared = 0;
    for (std::size_t i = 0; i < std::min(plain["entities"].size(), packed["entities"].size()); ++i) {
        const Json& a = plain["entities"][i]["components"];
        const Json& b = packed["entities"][i]["components"];
        CHECK(a.contains("MeshRenderer") == b.contains("MeshRenderer"));
        if (!a.contains("MeshRenderer") || !b.contains("MeshRenderer")) continue;
        const MeshAsset& m = assets.meshes()[static_cast<std::size_t>(assets.mesh(a["MeshRenderer"]["mesh"]))];
        const MeshAsset& n = assets.meshes()[static_cast<std::size_t>(assets.mesh(b["MeshRenderer"]["mesh"]))];
        ++compared;
        CHECK(!m.lods.empty() && !n.lods.empty() && m.lods[0].indexCount == n.lods[0].indexCount && m.skin.size() == n.skin.size());
        CHECK(length(m.boundsMin - n.boundsMin) < 0.01f && length(m.boundsMax - n.boundsMax) < 0.01f);
        // Every corner has its partner, with the same normal and weights.
        float worst = 0;
        for (std::size_t k = 0; k < n.vertices.size(); k += 7) {
            float best = 1e9f;
            for (std::size_t o = 0; o < m.vertices.size(); ++o) best = std::min(best, length(m.vertices[o].position - n.vertices[k].position));
            worst = std::max(worst, best);
        }
        CHECK(worst < 0.005f);
    }
    CHECK(compared >= 7);

    // gltfpack uses another kind, which exists for everything in the file.
    {
        const float corners[12] = {0, 0, 0, 2, 0, 0, 2, 3, 0, 0, 3, 0};
        const unsigned int triangles[6] = {0, 1, 2, 2, 3, 0};
        std::vector<unsigned char> v(meshopt_encodeVertexBufferBound(4, 12)), t(meshopt_encodeIndexBufferBound(6, 4));
        v.resize(meshopt_encodeVertexBuffer(v.data(), v.size(), corners, 4, 12));
        t.resize(meshopt_encodeIndexBuffer(t.data(), t.size(), triangles, 6));
        const std::size_t second = (v.size() + 3) / 4 * 4;
        std::string data(reinterpret_cast<const char*>(v.data()), v.size());
        data.resize(second);
        data.append(reinterpret_cast<const char*>(t.data()), t.size());
        const auto view = [](std::size_t at, std::size_t size, std::size_t offset, int count, int stride, const char* mode) {
            return Json{{"buffer", 1}, {"byteOffset", offset}, {"byteLength", count * stride}, {"extensions", {{"EXT_meshopt_compression", {{"buffer", 0}, {"byteOffset", at}, {"byteLength", size}, {"count", count}, {"byteStride", stride}, {"mode", mode}}}}}};
        };
        const Json j{{"asset", {{"version", "2.0"}}}, {"extensionsRequired", {"EXT_meshopt_compression"}}, {"extensionsUsed", {"EXT_meshopt_compression"}},
                     {"buffers", {{{"uri", "small.bin"}, {"byteLength", data.size()}}, {{"byteLength", 72}, {"extensions", {{"EXT_meshopt_compression", {{"fallback", true}}}}}}}},
                     {"bufferViews", {view(0, v.size(), 0, 4, 12, "ATTRIBUTES"), view(second, t.size(), 48, 6, 4, "TRIANGLES")}},
                     {"accessors", {{{"bufferView", 0}, {"componentType", 5126}, {"count", 4}, {"type", "VEC3"}, {"min", {0, 0, 0}}, {"max", {2, 3, 0}}}, {{"bufferView", 1}, {"componentType", 5125}, {"count", 6}, {"type", "SCALAR"}}}},
                     {"meshes", {{{"name", "Quad"}, {"primitives", {{{"attributes", {{"POSITION", 0}}}, {"indices", 1}}}}}}},
                     {"nodes", {{{"mesh", 0}}}}, {"scenes", {{{"nodes", {0}}}}}, {"scene", 0}};
        folder.write("small.bin", data);
        folder.write("small.gltf", j.dump());
        assets.importModel("small.gltf");
        const MeshAsset& quad = assets.meshes()[static_cast<std::size_t>(assets.mesh("small.gltf#Quad.0"))];
        CHECK(quad.vertices.size() == 4 && quad.boundsMax.x == 2 && quad.boundsMax.y == 3 && quad.lods.at(0).indexCount == 6);
    }

    std::ifstream in(folder.path / "b.glb", std::ios::binary);
    const std::string whole((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::uint32_t json = 0;
    std::memcpy(&json, whole.data() + 12, 4);
    std::uint32_t seed = 5;
    int refused = 0;
    for (int round = 0; round < 60; ++round) {
        std::string bad = whole;
        for (int n = 0; n < 3; ++n) {
            seed = seed * 1664525u + 1013904223u;
            bad[28 + json + seed / 7 % 12000] = static_cast<char>(seed >> 24);
        }
        const std::string name = "c" + std::to_string(round) + ".glb";
        folder.write(name.c_str(), bad);
        refused += assets.importModel(name).is_null() ? 1 : 0;
    }
    CHECK(refused > 5);
}

void testHash() {
    std::vector<std::uint8_t> data(1000, 7);
    std::vector<std::uint64_t> seen;
    for (std::size_t n = 0; n <= 200; ++n) seen.push_back(ImportCache::hash(data.data(), n));
    for (std::size_t i = 0; i < data.size(); ++i) {
        data[i] ^= 1;
        seen.push_back(ImportCache::hash(data.data(), data.size()));
        data[i] ^= 1;
    }
    std::sort(seen.begin(), seen.end());
    CHECK(std::adjacent_find(seen.begin(), seen.end()) == seen.end());
}

// Loops inside loops inside jobs must neither lose an index nor wait for each other forever.
void testJobs() {
    std::atomic<int> sum{0};
    Jobs::parallel(100, [&](std::size_t i) { Jobs::parallel(50, [&](std::size_t k) { sum += static_cast<int>(i * k % 7); }); });
    int expected = 0;
    for (int i = 0; i < 100; ++i) {
        for (int k = 0; k < 50; ++k) expected += i * k % 7;
    }
    CHECK(sum == expected);
    std::atomic<int> jobs{0};
    for (int i = 0; i < 200; ++i) Jobs::run([&] { Jobs::parallel(10, [&](std::size_t) { ++jobs; }); });
    for (int i = 0; i < 5000 && jobs < 2000; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(jobs == 2000);
}

void testRenderGraph() {
    using A = RenderResourceAccess;
    using St = RenderResourceState;
    RenderGraph g;
    CHECK(g.build({{"late", true, {"early"}, {{"color", A::Read, St::ShaderResource}}}, {"early", true, {}, {{"color", A::Write, St::RenderTarget}}}}));
    CHECK(g.compiledPasses().size() == 2 && g.compiledPasses()[0].name == "early");
    CHECK(g.compiledPasses()[1].prePassBarriers.size() == 1 && g.compiledPasses()[1].prePassBarriers[0].stateBefore == St::RenderTarget);
    CHECK(!g.build({{"a", true, {"b"}, {}}, {"b", true, {"a"}, {}}}));  // Cycle
    CHECK(!g.lastError().empty());
    CHECK(!g.build({{"a", true, {}, {{"x", A::Write, St::RenderTarget}}}, {"b", true, {}, {{"x", A::Write, St::RenderTarget}}}}));  // Unordered writes
    CHECK(!g.build({{"a", true, {"nobody"}, {}}}));
}

std::vector<Vec3> runArena(unsigned seed, int ticks, int& errors) {
    Project project;
    CHECK(project.load(ORANGE_DEFAULT_PROJECT));
    World w;
    w.assets.setRoot(project.root);
    CHECK(w.scene.loadFile(w.assets.resolve(project.startScene).string()));
    w.startPlay(seed);
    for (int i = 0; i < ticks; ++i) w.tick();
    errors = w.scripts.errors();
    std::vector<Vec3> out;
    for (const Entity e : w.scene.pool<Info>().entities()) out.push_back(w.scene.transform(e).position);
    return out;
}

std::string gridObj(int cells, float size, float (*height)(float, float)) {
    std::string text;
    char line[128];
    for (int z = 0; z <= cells; ++z) {
        for (int x = 0; x <= cells; ++x) {
            const float px = (static_cast<float>(x) / static_cast<float>(cells) - 0.5f) * size;
            const float pz = (static_cast<float>(z) / static_cast<float>(cells) - 0.5f) * size;
            std::snprintf(line, sizeof(line), "v %g %g %g\n", static_cast<double>(px), static_cast<double>(height(px, pz)), static_cast<double>(pz));
            text += line;
        }
    }
    for (int z = 0; z < cells; ++z) {
        for (int x = 0; x < cells; ++x) {
            const int a = z * (cells + 1) + x + 1;
            const int b = a + cells + 1;
            std::snprintf(line, sizeof(line), "f %d %d %d\nf %d %d %d\n", a, b, b + 1, a, b + 1, a + 1);
            text += line;
        }
    }
    return text;
}

Entity meshBody(World& w, const char* file, const Vec3& scale) {
    const Entity e = w.scene.loadSubtree(w.assets.importModel(file));
    const Entity m = w.scene.pool<MeshRenderer>().entities().back();
    w.scene.transform(e).scale = scale;
    w.scene.add<Collider>(m).shape = Collider::Mesh;
    w.scene.markDirty(e);
    return m;
}

void testMeshColliders() {
    const TempFolder folder("mesh");
    folder.write("flat.obj", gridObj(40, 40, [](float, float) { return 0.0f; }));
    folder.write("hills.obj", gridObj(60, 60, [](float x, float z) { return 1.5f * std::sin(x * 0.4f) * std::cos(z * 0.35f); }));
    for (const float mirror : {1.0f, -1.0f}) {
        World w;
        w.assets.setRoot(folder.path);
        const Entity ground = meshBody(w, "flat.obj", Vec3{mirror, 1, 1});
        // Everything rests at its own height and falls asleep.
        std::vector<std::pair<Entity, float>> resting;
        for (int i = 0; i < 9; ++i) {
            const float x = -8 + static_cast<float>(i) * 1.7f;
            const Entity e = box(w.scene, Vec3{x, 2, 0.13f}, Vec3{1, 1, 1}, true);
            Collider& c = *w.scene.get<Collider>(e);
            c.shape = i % 3;
            c.height = 1.6f;
            c.radius = 0.4f;
            resting.emplace_back(e, i % 3 == 0 ? 0.5f : (i % 3 == 1 ? 0.4f : 0.8f));
        }
        // Without friction nothing on a flat floor may slow a slider down or make it hop.
        std::vector<Entity> sliders;
        for (int i = 0; i < 3; ++i) {
            const Entity e = box(w.scene, Vec3{-15, i == 2 ? 0.8f : 0.5f, 5 + static_cast<float>(i) * 2.07f}, Vec3{1, 1, 1}, true);
            w.scene.get<Collider>(e)->shape = i;
            w.scene.get<Collider>(e)->height = 1.6f;
            RigidBody& rb = *w.scene.get<RigidBody>(e);
            rb.friction = 0;
            rb.linearDamping = 0;
            rb.lockRotation = true;
            rb.initialVelocity = Vec3{6, 0, 1};
            sliders.push_back(e);
        }
        w.startPlay();
        float hop = 0;
        for (int i = 0; i < 240; ++i) {
            w.tick();
            for (int k = 0; k < 3; ++k) hop = std::max(hop, w.scene.transform(sliders[static_cast<std::size_t>(k)]).position.y - (k == 2 ? 0.8f : 0.5f));
        }
        CHECK(hop < 0.01f);
        for (const Entity e : sliders) {
            const Vec3 v = w.physics.velocity(e);
            CHECK(near(v.x, 6, 0.05f) && near(v.z, 1, 0.05f));
        }
        for (int i = 0; i < 400; ++i) w.tick();
        for (const auto& [e, height] : resting) {
            const float y = w.scene.transform(e).position.y;
            const bool capsule = w.scene.get<Collider>(e)->shape == Collider::Capsule;  // May fall over.
            CHECK(capsule ? y > 0.38f && y < 0.82f : near(y, height, 0.02f));
        }
        RayHit hit;
        CHECK(w.physics.raycast(Vec3{17, 5, 17}, Vec3{0, -1, 0}, 100, hit) && hit.entity == ground && near(hit.distance, 5) && near(hit.normal.y, 1));
        CHECK(!w.physics.raycast(Vec3{17, 5, 17}, Vec3{0, 1, 0}, 100, hit));
    }
    // Rough ground: bodies and characters stay on top of it, also when they move fast.
    World w;
    w.assets.setRoot(folder.path);
    const Entity ground = meshBody(w, "hills.obj", Vec3{1, 1, 1});
    std::vector<Entity> bodies;
    for (int i = 0; i < 60; ++i) {
        const Entity e = box(w.scene, Vec3{static_cast<float>(i % 10) * 3 - 13, 5, static_cast<float>(i / 10) * 3 - 8}, Vec3{0.7f, 0.7f, 0.7f}, true);
        w.scene.get<Collider>(e)->shape = i % 3;
        w.scene.get<RigidBody>(e)->initialVelocity = Vec3{0, i < 30 ? 0.0f : -50.0f, 0};
        bodies.push_back(e);
    }
    const Entity walker = w.scene.create("Walker");
    w.scene.transform(walker).position = Vec3{-20, 3, 19.4f};  // Out of the way of the bodies.
    w.scene.add<CharacterController>(walker);
    w.scene.markDirty(walker);
    w.startPlay();
    const auto above = [&](Entity e) {
        const Vec3 p = w.scene.transform(e).position;
        return p.y - 1.5f * std::sin(p.x * 0.4f) * std::cos(p.z * 0.35f);
    };
    int grounded = 0;
    float lowest = 1;
    for (int i = 0; i < 600; ++i) {
        w.tick();
        CharacterController& cc = *w.scene.get<CharacterController>(walker);
        cc.velocity.x = 4;
        cc.velocity.z = 0;
        w.physics.moveCharacter(w.scene, walker, World::kTick);
        grounded += cc.grounded;
        for (const Entity e : bodies) {  // Balls may roll over the border, but nothing may sink in before that.
            const Vec3 p = w.scene.transform(e).position;
            if (std::fabs(p.x) < 29 && std::fabs(p.z) < 29) lowest = std::min(lowest, above(e));
        }
    }
    CHECK(lowest > 0.1f);
    CHECK(w.scene.transform(walker).position.x > 15 && std::fabs(above(walker)) < 0.3f && grounded > 520);
    RayHit hit;
    CHECK(w.physics.raycast(Vec3{25, 30, 25}, Vec3{0, -1, 0}, 100, hit, walker) && hit.entity == ground && std::fabs(above(ground)) < 0.01f);
}

// A two bone arm: the lower half of a strip follows a joint that turns 90 degrees in one second.
void testAnimation() {
    const TempFolder folder("anim");
    std::vector<float> data;
    const auto put = [&](std::initializer_list<float> v) { data.insert(data.end(), v); };
    put({0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0, 0, 2, 0, 1, 2, 0});                                     // 0: positions, 72 bytes
    put({1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0});                   // 72: weights, 96
    put({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -1, 0, 1});  // 168: inverse binds, 128
    put({0, 1});                                                                                     // 296: times, 8
    put({0, 0, 0, 1, 0, 0, 0.70710678f, 0.70710678f});                                               // 304: rotations, 32
    std::string bin(reinterpret_cast<const char*>(data.data()), data.size() * sizeof(float));        // 336 so far
    for (int i = 0; i < 6; ++i) bin += std::string("\0\1\0\0", 4);                                  // 336: joints, 24
    const std::uint16_t triangles[] = {0, 1, 2, 2, 1, 3, 2, 3, 4, 4, 3, 5};
    bin.append(reinterpret_cast<const char*>(triangles), sizeof(triangles));                         // 360: indices, 24
    folder.write("arm.bin", bin);
    folder.write("arm.gltf", R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,1]}],
        "nodes":[{"name":"Strip","mesh":0,"skin":0},{"name":"Shoulder","children":[2]},{"name":"Elbow","translation":[0,1,0],"children":[3]},{"name":"Hand","translation":[0,1,0]}],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0,"JOINTS_0":4,"WEIGHTS_0":1},"indices":5}]}],
        "skins":[{"joints":[1,2],"inverseBindMatrices":2}],
        "animations":[{"name":"Bend","samplers":[{"input":3,"output":6}],"channels":[{"sampler":0,"target":{"node":2,"path":"rotation"}}]}],
        "buffers":[{"uri":"arm.bin","byteLength":384}],
        "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":72},{"buffer":0,"byteOffset":72,"byteLength":96},{"buffer":0,"byteOffset":168,"byteLength":128},{"buffer":0,"byteOffset":296,"byteLength":8},{"buffer":0,"byteOffset":336,"byteLength":24},{"buffer":0,"byteOffset":360,"byteLength":24},{"buffer":0,"byteOffset":304,"byteLength":32}],
        "accessors":[{"bufferView":0,"componentType":5126,"count":6,"type":"VEC3","min":[0,0,0],"max":[1,2,0]},{"bufferView":1,"componentType":5126,"count":6,"type":"VEC4"},{"bufferView":2,"componentType":5126,"count":2,"type":"MAT4"},{"bufferView":3,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[1]},{"bufferView":4,"componentType":5121,"count":6,"type":"VEC4"},{"bufferView":5,"componentType":5123,"count":12,"type":"SCALAR"},{"bufferView":6,"componentType":5126,"count":2,"type":"VEC4"}]})");
    World w;
    w.assets.setRoot(folder.path);
    const Entity e = w.scene.loadSubtree(w.assets.importModel("arm.gltf"));
    CHECK(w.scene.valid(e));
    const Rig* rig = w.assets.rig("arm.gltf");
    CHECK(rig != nullptr && rig->nodes.size() == 4 && rig->joints.size() == 2 && rig->clips.size() == 1);
    Animator* a = w.scene.get<Animator>(e);
    CHECK(a != nullptr && a->clip == "Bend");
    if (rig == nullptr || a == nullptr) return;
    CHECK(w.scene.pool<MeshRenderer>().size() == 1 && w.scene.entityCount() == 2);  // Bones are not entities.
    const MeshAsset& mesh = w.assets.meshes()[static_cast<std::size_t>(w.assets.mesh(w.scene.pool<MeshRenderer>().data()[0].mesh))];
    CHECK(mesh.skin.size() == mesh.vertices.size());
    for (std::size_t i = 0; i < mesh.skin.size(); ++i) {
        const SkinVertex& s = mesh.skin[i];
        CHECK(s.weights[0] + s.weights[1] + s.weights[2] + s.weights[3] == 255);
        CHECK((s.weights[1] == 255) == (mesh.vertices[i].position.y > 1.5f));  // Weights followed their vertex.
    }
    CHECK(length(mesh.center) + mesh.radius >= 2.2f);  // Bounds hold for the bent pose too.
    const Entity prop = w.scene.create("Prop", e);
    w.scene.add<BoneAttachment>(prop).bone = "Hand";
    a = w.scene.get<Animator>(e);
    a->loop = false;
    w.startPlay();
    for (int i = 0; i < 30; ++i) w.tick();
    const float half = radians(45);
    const auto hand = [&] { return translationOf(w.scene.transform(prop).world); };
    CHECK(near(hand().x, -std::sin(half), 0.02f) && near(hand().y, 1 + std::cos(half), 0.02f));
    for (int i = 0; i < 60; ++i) w.tick();
    CHECK(near(hand().x, -1, 0.01f) && near(hand().y, 1, 0.01f) && w.scene.get<Animator>(e)->finished);
    w.animation.buildPalettes(w.scene, w.assets, Vec3{}, 0);
    CHECK(w.animation.palettes().size() == 2 && w.animation.paletteFor(w.scene, w.scene.pool<MeshRenderer>().entities()[0]) == 1);
    const PaletteMatrix& m = w.animation.palettes()[1];  // Moves the tip of the strip to where the hand is.
    CHECK(near(m.rows[1] * 2 + m.rows[3], -1, 0.01f) && near(m.rows[5] * 2 + m.rows[7], 1, 0.01f));
}

void testTerrain() {
    const TempFolder folder("terrain");
    TerrainAsset made;
    made.create(128, 1.5f);
    TerrainRecipe recipe;
    recipe.height = 30;
    recipe.feature = 70;
    generateTerrain(made, recipe);
    autoPaint(made, 35, 22);
    CHECK(made.range().y - made.range().x > 8 && made.range().y - made.range().x < 60);
    for (const std::uint32_t w : made.weights) CHECK((w & 255u) + (w >> 8 & 255u) + (w >> 16 & 255u) + (w >> 24) == 255u);
    CHECK(made.write(folder.path / "hills.terrain"));
    TerrainAsset again;
    CHECK(again.read(folder.path / "hills.terrain") && again.heights == made.heights && again.weights == made.weights && again.cell == made.cell);
    folder.write("broken.terrain", "OTR1 nothing useful");
    CHECK(!again.read(folder.path / "broken.terrain"));

    // Rays agree with the same triangles in a tree, from above, along the ground and from outside.
    std::vector<Vec3> points;
    std::vector<std::uint32_t> indices;
    for (int z = 0; z < made.cells; ++z) {
        for (int x = 0; x < made.cells; ++x) {
            for (int k = 0; k < 2; ++k) {
                for (const Vec3& v : made.triangle(x, z, k).v) {
                    indices.push_back(static_cast<std::uint32_t>(points.size()));
                    points.push_back(v);
                }
            }
        }
    }
    const CollisionMesh tree(points, indices);
    std::mt19937 random(3);
    std::uniform_real_distribution<float> unit(-1, 1);
    int hits = 0;
    for (int i = 0; i < 4000; ++i) {
        const Vec3 o{unit(random) * 130, 20 + unit(random) * 25, unit(random) * 130};
        Vec3 d{unit(random), unit(random) * 0.6f, unit(random)};
        if (i % 10 == 0) d = Vec3{0, -1, 0};
        if (i % 10 == 1) d = Vec3{1, -0.05f, 0};
        float a = 300;
        float b = 300;
        Vec3 na;
        Vec3 nb;
        const bool ha = made.raycast(o, d, a, na);
        const bool hb = tree.raycast(o, d, b, nb);
        hits += hb ? 1 : 0;
        CHECK(ha == hb && (!ha || std::fabs(a - b) < 0.01f));
    }
    CHECK(hits > 600);
    for (int i = 0; i < 500; ++i) {
        const float x = unit(random) * 90;
        const float z = unit(random) * 90;
        float down = 500;
        Vec3 n;
        CHECK(tree.raycast(Vec3{x, 200, z}, Vec3{0, -1, 0}, down, n) && near(200 - down, made.height(x, z), 0.01f));
    }

    // Bodies rest and people walk on it. Chunks are made for it but never saved.
    World w;
    w.assets.setRoot(folder.path);
    const Entity ground = w.scene.create("Ground");
    w.scene.add<Terrain>(ground).file = "hills.terrain";
    w.scene.transform(ground).position = Vec3{10, 3, -5};
    w.scene.updateTransforms();
    const Json saved = w.scene.save();
    w.startPlay();
    w.tick();
    CHECK(w.scene.pool<MeshRenderer>().size() == 4 && w.scene.save() == saved);
    const auto above = [&](Entity e) {
        const Vec3 p = translationOf(w.scene.transform(e).world);
        Vec3 at;
        Vec3 n;
        CHECK(TerrainSystem::ground(w.scene, w.assets, p.x, p.z, at, n));
        return p.y - at.y;
    };
    std::vector<Entity> balls;
    for (int i = 0; i < 20; ++i) {
        const Entity e = box(w.scene, Vec3{unit(random) * 60, 60, unit(random) * 60}, Vec3{1, 1, 1}, true);
        if (i % 2 == 0) w.scene.get<Collider>(e)->shape = Collider::Sphere;
        balls.push_back(e);
    }
    const Entity walker = w.scene.create("Walker");
    w.scene.transform(walker).position = Vec3{-40, 60, 0};
    w.scene.add<CharacterController>(walker).maxSlope = 80;
    for (int i = 0; i < 600; ++i) {
        Vec3& v = w.scene.get<CharacterController>(walker)->velocity;
        v.x = i > 250 ? 4.0f : 0.0f;
        v.z = 0;
        w.physics.moveCharacter(w.scene, walker, World::kTick);
        w.tick();
        if (i > 250) CHECK(above(walker) > -0.05f);
    }
    CHECK(w.scene.transform(walker).position.x > -30);
    for (const Entity e : balls) CHECK(above(e) > 0.3f && above(e) < 2.3f);  // Some lie on another one.
    RayHit hit;
    CHECK(w.physics.raycast(Vec3{10, 100, -5}, Vec3{0, -1, 0}, 200, hit) && hit.entity == ground);
    // Digging a hole wakes nothing by itself, but the next ray sees it.
    TerrainAsset& land = *w.assets.terrain("hills.terrain");
    TerrainBrush dig;
    dig.mode = TerrainBrush::Lower;
    dig.radius = 10;
    dig.strength = 1;
    const float was = land.height(0, 0);
    w.assets.terrainChanged(land, applyBrush(land, dig, Vec2{0, 0}, 0.5f), true, false);
    CHECK(near(land.height(0, 0), was - 5, 0.3f));
    CHECK(w.physics.raycast(Vec3{10, 100, -5}, Vec3{0, -1, 0}, 200, hit) && near(hit.point.y, was - 2, 0.4f));
    TerrainBrush brush;
    brush.mode = TerrainBrush::Paint;
    brush.layer = 3;
    for (int i = 0; i < 60; ++i) applyBrush(land, brush, Vec2{0, 0}, 0.05f);
    CHECK(land.layerAt(0, 0) == 3 && land.weightAt(64, 64) == 0xFF000000u);
    // Detail levels never claim to be better than they are, and coarser ones have fewer triangles.
    const MeshAsset& chunk = w.assets.meshes()[static_cast<std::size_t>(land.meshes[0])];
    for (std::size_t l = 1; l < chunk.lods.size(); ++l) CHECK(chunk.lods[l].error >= chunk.lods[l - 1].error && chunk.lods[l].indexCount < chunk.lods[l - 1].indexCount / 2);
}

void testScatter() {
    const TempFolder folder("scatter");
    folder.write("post.prefab", R"({"version":1,"entities":[
        {"id":"1","name":"Post","components":{"Transform":{"position":[9,9,9]},"Collider":{"shape":"Box","size":[0.2,2,0.2],"offset":[0,1,0]}}},
        {"id":"2","parent":"1","name":"Top","components":{"Transform":{"position":[0,2,0],"scale":[2,1,1]},"MeshRenderer":{"mesh":"builtin:sphere"}}}]})");
    World w;
    w.assets.setRoot(folder.path);
    const Entity area = w.scene.create("Posts");
    w.scene.transform(area).position = Vec3{10, 1, 0};
    w.scene.transform(area).rotation = fromEuler(Vec3{0, 30, 0});
    w.scene.transform(area).scale = Vec3{2, 2, 2};
    Scatter& r = w.scene.add<Scatter>(area);
    r.thing = "post.prefab";
    r.radius = 30;
    r.spacing = 3;
    r.clumps = 0;
    r.sink = 0;
    r.minScale = r.maxScale = 1.5f;
    w.scene.updateTransforms();
    const Json saved = w.scene.save();
    w.startPlay();
    w.tick();
    const auto posts = [&] {
        std::vector<Vec3> out;
        for (const Entity e : w.scene.pool<Collider>().entities()) out.push_back(translationOf(w.scene.transform(e).world));
        std::sort(out.begin(), out.end(), [](const Vec3& a, const Vec3& b) { return a.x != b.x ? a.x < b.x : a.z < b.z; });
        return out;
    };
    const std::vector<Vec3> first = posts();
    CHECK(first.size() == w.scatters.planted(area) && first.size() > 120 && first.size() < 260);  // 60% of about 314 places.
    CHECK(w.scene.pool<MeshRenderer>().size() == first.size() && w.scene.save() == saved);
    for (const Vec3& p : first) CHECK(near(p.y, 1, 0.001f) && std::hypot(p.x - 10, p.z) < 30.01f);
    // The parts keep their place in the prefab, whatever the entity of the area does.
    for (const Entity e : w.scene.pool<MeshRenderer>().entities()) {
        const Mat4& m = w.scene.transform(e).world;
        CHECK(near(m.m[3][1], 1 + 2 * 1.5f, 0.001f) && near(length(Vec3{m.m[0][0], m.m[0][1], m.m[0][2]}), 3, 0.001f) && near(m.m[1][1], 1.5f, 0.001f));
    }
    RayHit hit;
    CHECK(w.physics.raycast(first[40] + Vec3{0, 20, 0}, Vec3{0, -1, 0}, 40, hit) && near(hit.point.y, 1 + 2 * 1.5f, 0.01f));
    // Moving the area keeps the ones that are still inside. It waits until the movement ends.
    w.scene.transform(area).position.x = 20;
    w.scene.markDirty(area);
    w.scene.updateTransforms();
    for (int i = 0; i < 20; ++i) w.tick();
    int kept = 0;
    int inside = 0;
    const std::vector<Vec3> second = posts();
    for (const Vec3& p : first) {
        if (std::hypot(p.x - 20, p.z) > 29.9f) continue;
        ++inside;
        kept += std::any_of(second.begin(), second.end(), [&](const Vec3& q) { return length(p - q) < 0.01f; });
    }
    CHECK(inside > 60 && kept == inside);
    // Without its colliders, then without the component.
    w.scene.get<Scatter>(area)->solid = false;
    for (int i = 0; i < 20; ++i) w.tick();
    CHECK(w.scene.pool<Collider>().size() == 0 && w.scene.pool<MeshRenderer>().size() == second.size());
    w.scene.remove<Scatter>(area);
    w.tick();
    CHECK(w.scene.pool<MeshRenderer>().size() == 0 && w.scene.transform(area).children.empty());

    // On a terrain: only on its layer, and not where it is steep.
    TerrainAsset hills;
    hills.create(128, 1);
    TerrainRecipe recipe;
    recipe.height = 40;
    recipe.feature = 50;
    generateTerrain(hills, recipe);
    autoPaint(hills, 30, 1000);
    CHECK(hills.write(folder.path / "hills.terrain"));
    const Entity land = w.scene.create("Land");
    w.scene.add<Terrain>(land).file = "hills.terrain";
    Scatter& rocks = w.scene.add<Scatter>(area);
    rocks.thing = "builtin:rock";
    rocks.radius = 200;
    rocks.spacing = 2;
    rocks.layer = Scatter::Rock;
    rocks.maxSlope = 45;
    rocks.followGround = 1;
    w.tick();
    CHECK(w.scatters.planted(area) > 20);
    for (const Entity e : w.scene.transform(area).children) {
        const Mat4& m = w.scene.transform(e).world;
        Vec3 at;
        Vec3 n;
        int layer = 0;
        CHECK(TerrainSystem::ground(w.scene, w.assets, m.m[3][0], m.m[3][2], at, n, &layer));
        const Vec3 up = normalizedOrZero(Vec3{m.m[1][0], m.m[1][1], m.m[1][2]});
        CHECK(layer == 2 && n.y > 0.7f && std::fabs(at.y - m.m[3][1]) < 0.1f && dot(up, n) > 0.99f);
    }
    // Every detail level of the plants is there and coarser than the one before.
    for (const char* name : {"builtin:crown", "builtin:pine"}) {
        const MeshAsset& m = w.assets.meshes()[static_cast<std::size_t>(w.assets.mesh(name))];
        CHECK(m.lods.size() == kMaxLods);
        for (std::size_t l = 1; l < m.lods.size(); ++l) CHECK(m.lods[l].error > m.lods[l - 1].error && m.lods[l].indexCount < m.lods[l - 1].indexCount * 3 / 5 + 1200);
    }
}

// Plays the island template from the title to the end, through the same actions as a person.
void testIslandGame() {
    const TempFolder folder("island");
    fs::copy(fs::path(ORANGE_PROJECTS) / "templates" / "island", folder.path, fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    folder.write("scripts/bot.lua", R"(
local Bot = {}
local held, tapped = {}, {}
function Bot:start()
  self.game, self.hero = Scene.find("Game"):script(), Scene.find("Player")
  self.log, self.stuck, self.last, self.falls = "", 0, self.hero.position, 0
  self.forward = 0
  Input.action = function(name) return held[name] or false, held[name] and 1 or 0 end
  Input.action_pressed = function(name) local t = tapped[name] tapped[name] = nil return t or false end
  Input.axis = function(name) return name == "vertical" and self.forward or 0 end
  Input.mouse = function() return 0, 0 end
end
function Bot:next()
  local best, far = nil, 1e9
  for _, b in ipairs(self.game.beacons) do
    local d = (b.world_position - self.hero.position):length()
    if b.name == "Islet" then d = d + 1000 end  -- The swim comes last.
    if not b:script().lit and d < far then best, far = b, d end
  end
  return best
end
function Bot:update()
  self.n = (self.n or 0) + 1
  self.forward = 0
  if self.game.state == "title" and self.n == 30 then self.game:begin() end
  if self.game.state == "opening" and self.n > 200 then tapped.jump = true end
  if self.game.state ~= "play" or Ragdoll.active(self.hero) then return end
  local hero, h = self.hero, self.hero:script()
  -- Guards in the way get a shove.
  for _, g in ipairs(Scene.find("Guards"):children()) do
    local to = g.position - hero.position
    if to:length() < 2.4 and not Ragdoll.active(g) then
      h.facing = math.deg(math.atan(-to.x, -to.z))
      if h.rest == 0 then tapped.push = true self.pushed = (self.pushed or 0) + 1 end
    end
  end
  local goal = self:next()
  if not goal then return end
  local to = goal.world_position - hero.position
  if to:length() < 2.1 then tapped.use = true return end
  if self.n % 20 == 0 or not self.way then
    local path, whole = Nav.path(hero.position, goal.world_position)
    self.way = path and #path > 1 and (path[2] - hero.position):length() > 0.7 and path[2] or path and path[3] or goal.world_position
    if hero.submerged > 0.3 or (not whole and path and (path[#path] - hero.position):length() < 3) then self.way = goal.world_position end
  end
  local d = self.way - hero.position
  h.yaw = math.deg(math.atan(-d.x, -d.z))
  self.forward = 1
  held.run = true
  self.swam = self.swam or h.swimming
  self.stuck = (hero.position - self.last):length() < 0.02 and self.stuck + 1 or 0
  self.last = hero.position
  if self.stuck > 20 then tapped.jump = true self.stuck = 0 end
end
return Bot
)");
    Json scene;
    std::ifstream(folder.path / "scenes" / "main.scene") >> scene;
    scene["entities"].push_back({{"id", "00000000000b0700"}, {"name", "Bot"}, {"components", {{"Script", {{"file", "scripts/bot.lua"}}}}}});
    World w;
    w.assets.setRoot(folder.path);
    w.saves.open((folder.path / "save.json").string());
    CHECK(w.scene.load(unpackPrefabs(scene, [&](const std::string& file) { return w.prefabEntities(file); })));
    w.startPlay();
    const auto ask = [&](const char* what) { return w.scripts.evaluate(what); };
    int ticks = 0;
    for (; ticks < 60 * 60 * 6 && ask("Scene.find('Game'):script().state") != "done"; ++ticks) {
        w.tick();
    }
    std::printf("  %d seconds, %s of 5 beacons, knocked down %s times, %s shoves\n", ticks / 60, ask("Scene.find('Game'):script().lit").c_str(), ask("Scene.find('Game'):script().falls").c_str(), ask("Scene.find('Bot'):script().pushed").c_str());
    CHECK(ask("Scene.find('Game'):script().state") == "done" && ask("Scene.find('Bot'):script().swam") == "true");
    CHECK(w.scripts.errors() == 0);
    CHECK(ask("Save.get('best') == Scene.find('Game'):script().time") == "true");
    CHECK(w.scene.get<Light>(w.scene.find("Great flame"))->intensity > 100);
}

// Tables with names as keys are walked in the same order in every run, or no two runs would be alike.
void testLuaOrder() {
    std::string first;
    for (int run = 0; run < 6; ++run) {
        World w;
        std::vector<char> shift(static_cast<std::size_t>(run) * 4096 + 1);  // Elsewhere in memory each time.
        w.startPlay(static_cast<unsigned>(run));
        const std::string order = w.scripts.evaluate("(function() local t, s = {}, '' for i = 1, 40 do t['name' .. i] = i end for k in pairs(t) do s = s .. k .. ' ' end return s end)()");
        CHECK(order.size() > 200);
        if (run == 0) first = order;
        CHECK(order == first);
        w.stopPlay();
    }
}

// A session with real input, seen again, taken over, written to a file, and compared after a script changed.
// A moment of a whole game is kept and put back, and the game goes on from it as it did the first time.
void testWorldState() {
    const bool pooled = std::exchange(ScriptMemory::pooled, true);
    for (const char* game : {"templates/first_person", "templates/third_person", "templates/top_down", "templates/island", "samples"}) {
        std::error_code ec;
        const fs::path root = fs::path(ORANGE_PROJECTS) / game;
        for (const auto& entry : fs::directory_iterator(root / "scenes", ec)) {
            if (entry.path().extension() != ".scene") continue;
            const std::string name = std::string(game) + "/" + entry.path().filename().string();
            World w;
            w.assets.setRoot(root);
            w.saves.frozen = true;
            std::ifstream project(root / "project.json");
            w.input.setActions(Json::parse(project, nullptr, false).value("input", Json::object()));
            CHECK(w.scene.loadFile(entry.path().string()));
            Tape tape;
            tape.record(w, 42);
            w.saves.frozen = true;
            const auto press = [&](int tick) {
                unsigned dice = static_cast<unsigned>(tick / 11) * 2654435761u;
                for (const char* key : {"W", "A", "D", "S", "Space", "F", "Return", "Left Shift"}) {
                    dice = dice * 1664525u + 1013904223u;
                    w.input.setKey(Input::scancode(key), (dice >> 16) % 5 < 2);
                }
                w.input.setButton(1, (dice >> 9) % 3 == 0);
                w.input.addMouse(static_cast<float>(dice >> 12 & 7) - 3, 1);
            };
            // Everything that can be written down, and the memory of the scripts byte by byte. Only what Lua keeps at the
            // start is left out: there it notes at which address of the engine it has seen a text.
            constexpr std::size_t kHead = 4096;
            // Lua's text buffers leave addresses of the C stack behind, which the address sanitizer moves around.
#if defined(__SANITIZE_ADDRESS__)
            constexpr bool kBytes = false;
#else
            constexpr bool kBytes = true;
#endif
            const auto all = [&] {
                WorldState now;
                CHECK(w.keep(now));
                const std::string scene = (w.ticks % 8 == 0 ? w.scene.save().dump() : std::string()) + w.saves.values.dump() + std::to_string(w.particles.count()) + std::to_string(w.ui.size());
                return std::array{ImportCache::hash(scene.data(), scene.size(), 1), kBytes ? ImportCache::hash(now.scripts.image.bytes.data() + kHead, now.scripts.image.bytes.size() - kHead, 1) : 0, w.fingerprint()};
            };
            std::map<int, WorldState> moments;
            std::vector<std::array<std::uint64_t, 3>> first;
            constexpr int kTicks = 420;
            for (int t = 0; t < kTicks; ++t) {
                if (t == 5 || t == 130 || t == 290) CHECK(w.keep(moments[t]));
                press(t);
                w.tick();
                first.push_back(all());
            }
            const int errors = w.scripts.errors();
            for (const int from : {290, 5, 130, 5}) {
                w.tape = nullptr;
                w.putBack(moments.at(from));
                int wrong = -1;
                for (int t = from; t < std::min(from + 200, kTicks) && wrong < 0; ++t) {
                    press(t);
                    w.tick();
                    const auto now = all();
                    if (now != first[static_cast<std::size_t>(t)]) {
                        wrong = t;
                        std::printf("  %s from %d: tick %d differs in%s%s%s\n", name.c_str(), from, t, now[0] != first[static_cast<std::size_t>(t)][0] ? " scene" : "", now[1] != first[static_cast<std::size_t>(t)][1] ? " scripts" : "", now[2] != first[static_cast<std::size_t>(t)][2] ? " places" : "");
                    }
                }
                CHECK(wrong < 0);
            }
            CHECK(w.scripts.errors() <= errors);
            const auto begin = std::chrono::steady_clock::now();
            WorldState timed;
            w.keep(timed);
            const double kept = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
            const auto back = std::chrono::steady_clock::now();
            w.putBack(timed);
            std::printf("  %-36s %5zu entities, scripts %4zu kB, kept in %.2f ms, back in %.2f ms\n", name.c_str(), w.scene.entityCount(), timed.scripts.image.bytes.size() / 1024, kept, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - back).count());
            w.stopPlay();
        }
    }
    ScriptMemory::pooled = pooled;
}

void testTape() {
    const TempFolder folder("tape");
    fs::copy(fs::path(ORANGE_PROJECTS) / "templates" / "third_person", folder.path, fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    World w;
    w.assets.setRoot(folder.path);
    w.saves.open((folder.path / "save.json").string());
    w.saves.values["coins"] = 3;
    CHECK(w.scene.loadFile((folder.path / "scenes" / "main.scene").string()));
    Tape tape;
    tape.record(w, 77);
    unsigned dice = 5;
    const auto live = [&](int ticks) {
        for (int i = 0; i < ticks; ++i) {
            dice = dice * 1664525u + 1013904223u;
            if (w.tape->position() % 13 == 0) {
                for (const char* key : {"W", "A", "D", "Space", "F", "Left Shift"}) w.input.setKey(Input::scancode(key), (dice >> 16) % 7 < 3 || key[0] == 'W');
            }
            w.input.addMouse(static_cast<float>((dice >> 8) % 9) - 4, 0);
            w.input.setPadAxis(2, static_cast<float>((dice >> 12) % 5) * 0.1f);
            w.tick();
        }
    };
    live(900);
    const std::uint64_t end = w.fingerprint();
    const Vec3 where = w.scene.transform(w.scene.find("Player")).position;
    CHECK(length(where - Vec3{0, 0, 9}) > 3 && tape.length() == 900 && tape.mode() == Tape::Record);
    std::printf("  %.1f kB for 15 seconds with a restless mouse\n", static_cast<double>(tape.bytes()) / 1024);
    CHECK(tape.bytes() < 60000);
    w.saves.values["coins"] = 9;

    tape.rewind(w);
    CHECK(w.saves.values["coins"] == 3 && tape.mode() == Tape::Replay && tape.position() == 0);
    std::uint64_t half = 0;
    while (tape.position() < 900) {
        w.input.setKey(Input::scancode("S"), tape.position() % 2 == 0);  // Nobody listens to the keyboard now.
        w.tick();
        if (tape.position() == 450) half = w.fingerprint();
    }
    CHECK(w.fingerprint() == end && tape.differs() == -1);

    // It goes on live after the end, and that is recorded as well.
    live(60);
    CHECK(tape.mode() == Tape::Record && tape.length() == 960 && w.fingerprint() != end);

    // Another future from the middle.
    tape.rewind(w);
    while (tape.position() < 450) w.tick();
    CHECK(w.fingerprint() == half);
    tape.takeOver(w);
    live(120);
    const std::uint64_t other = w.fingerprint();
    CHECK(tape.length() == 570 && other != end);

    // With whole moments kept on the way, every tick is as it was, in whatever order they are visited.
    {
        const bool pooled = std::exchange(ScriptMemory::pooled, true);
        World m;
        m.assets.setRoot(folder.path);
        m.saves.frozen = true;
        CHECK(m.scene.loadFile((folder.path / "scenes" / "main.scene").string()));
        Tape kept;
        kept.marks = true;
        kept.record(m, 77);
        std::vector<std::uint64_t> seen{m.fingerprint()};
        for (int i = 0; i < 1500; ++i) {
            m.input.setKey(Input::scancode("W"), i % 100 < 70);
            m.input.setKey(Input::scancode("Space"), i % 90 < 5);
            m.input.addMouse(static_cast<float>(i % 7) - 2, 0);
            m.tick();
            seen.push_back(m.fingerprint());
        }
        CHECK(kept.markCount() == 5);
        for (const std::uint32_t to : {1499u, 1u, 900u, 899u, 901u, 1203u, 300u, 450u}) {
            if (!kept.jump(m, to) && to < kept.position()) kept.rewind(m);
            CHECK(kept.position() <= to && to - kept.position() < 300);
            while (kept.position() < to) m.tick();
            CHECK(m.fingerprint() == seen[to] && kept.differs() == -1);
        }
        // What is done by hand is not on the tape, and must not be in what is kept.
        kept.forget();
        kept.rewind(m);
        m.scene.transform(m.scene.find("Player")).position.y += 20;
        kept.edited();
        while (kept.position() < 650) m.tick();
        CHECK(kept.markCount() == 0);
        kept.rewind(m);
        while (kept.position() < 650) m.tick();
        CHECK(kept.markCount() == 3 && m.fingerprint() == seen[650]);
        // Another future forgets what came after.
        CHECK(kept.jump(m, 400));
        kept.takeOver(m);
        CHECK(kept.markCount() == 2 && kept.length() == 300);
        m.stopPlay();
        ScriptMemory::pooled = pooled;
    }

    // Through a file, in a world of its own.
    const std::string file = (folder.path / "session.tape").string();
    CHECK(tape.save(file));
    const auto replay = [&](Tape& t) {
        World v;
        v.assets.setRoot(folder.path);
        t.rewind(v);
        while (t.position() < t.length()) v.tick();
        return v.fingerprint();
    };
    Tape copy;
    CHECK(copy.load(file) && copy.length() == 570 && replay(copy) == other && copy.differs() == -1);
    // Cut off in the middle, as by a crash.
    fs::resize_file(file, fs::file_size(file) - 700);
    Tape cut;
    CHECK(cut.load(file) && cut.length() > 400 && cut.length() < 570);
    replay(cut);
    CHECK(cut.differs() == -1);
    std::string why;
    folder.write("other.tape", "something else");
    CHECK(!cut.load((folder.path / "other.tape").string(), &why) && !why.empty());

    // A changed script shows from where on it matters.
    std::ifstream in(folder.path / "scripts" / "player.lua");
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::size_t at = text.find("jump = 5.6");
    CHECK(at != std::string::npos);
    folder.write("scripts/player.lua", text.replace(at, 10, "jump = 5.9"));
    // Scenes keep the values of properties that were set by hand, this one was not.
    replay(copy);
    std::printf("  a higher jump is noticed after tick %lld\n", static_cast<long long>(copy.differs()));
    CHECK(copy.differs() > 0 && copy.differs() < 570);
}

// Going limp in the middle of a run, coming to rest, and getting up again.
struct Sound {
    std::vector<float> data;  // Stereo.
    static Sound of(AudioEngine& a, float seconds) {
        Sound s;
        for (int i = 0; i < static_cast<int>(seconds * 100); ++i) {
            s.data.resize(s.data.size() + 960);
            a.mix(s.data.data() + s.data.size() - 960, 480);
        }
        return s;
    }
    float loud(int channel, float from = 0, float to = 1e9f) const {
        double sum = 0;
        std::size_t n = 0;
        for (std::size_t i = static_cast<std::size_t>(from * 48000); i < std::min(data.size() / 2, static_cast<std::size_t>(std::min(to, 1e4f) * 48000)); ++i, ++n) sum += static_cast<double>(data[i * 2 + static_cast<std::size_t>(channel)] * data[i * 2 + static_cast<std::size_t>(channel)]);
        return n > 0 ? static_cast<float>(std::sqrt(sum / static_cast<double>(n))) : 0;
    }
    float pitch() const {
        int rises = 0;
        for (std::size_t i = 2; i < data.size(); i += 2) rises += data[i - 2] < 0 && data[i] >= 0;
        return static_cast<float>(rises) * 48000 / static_cast<float>(data.size() / 2);
    }
    float jump() const {  // The largest step from one sample to the next. A click is a large one.
        float most = 0;
        for (std::size_t i = 2; i < data.size(); ++i) most = std::max(most, std::fabs(data[i] - data[i - 2]));
        return most;
    }
};

void testAudio() {
    const TempFolder folder("audio");
    fs::copy_file(fs::path(ORANGE_TEST_DATA) / "short.ogg", folder.path / "short.ogg");
    fs::copy_file(fs::path(ORANGE_TEST_DATA) / "long.ogg", folder.path / "long.ogg");
    folder.write("broken.ogg", "OggS but not really");
    folder.write("tone.sfx", R"({"wave": "sine", "frequency": 440, "seconds": 5, "decay": 0, "gain": 0.5})");
    AudioEngine a;
    a.setRoot(folder.path);
    a.masterVolume = 1;
    const auto play = [&](const char* file, const PlaySound& how) {
        const std::uint32_t id = a.play(file, how);
        a.finishLoading();
        return id;
    };

    // 44.1 kHz stereo at the right pitch and length, and twice as high at twice the speed.
    play("short.ogg", {});
    Sound s = Sound::of(a, 0.4f);
    CHECK(near(s.pitch(), 440, 6) && s.loud(0) > 0.05f && near(s.loud(0), s.loud(1), 1e-3f));
    s = Sound::of(a, 0.3f);
    CHECK(s.loud(0, 0.2f) < 1e-4f && a.activeVoices() == 0);
    play("short.ogg", {.pitch = 2});
    CHECK(near(Sound::of(a, 0.2f).pitch(), 880, 12));
    a.stopAll();
    CHECK(a.play("nothing.ogg", {}) == 0);
    play("broken.ogg", {});
    CHECK(Sound::of(a, 0.1f).loud(0) == 0 && a.activeVoices() == 0);

    // Long files stay compressed, and go round without a gap.
    AudioClip clip;
    CHECK(AudioEngine::read(folder.path / "long.ogg", clip) && !clip.vorbis.empty() && clip.samples.empty() && near(clip.seconds(), 14, 0.05f));
    a.music("long.ogg", 1, 0);
    a.finishLoading();
    s = Sound::of(a, 30);
    CHECK(near(s.pitch(), 300, 2));
    float quietest = 1;
    for (int i = 5; i < 295; ++i) quietest = std::min(quietest, s.loud(0, static_cast<float>(i) * 0.1f, static_cast<float>(i + 1) * 0.1f));
    CHECK(quietest > 0.8f * s.loud(0));
    // Speech pushes music down. Then a new piece takes over, and the one that plays already is left alone.
    a.play("tone.sfx", {.volume = 0.0001f, .group = SoundGroup::Voice});
    a.finishLoading();
    const float normal = s.loud(0);
    CHECK(near(Sound::of(a, 1).loud(0, 0.7f) / normal, a.duck, 0.05f));
    a.stopAll(true);
    CHECK(a.activeVoices() == 1);
    Sound::of(a, 3);
    a.music("long.ogg", 1, 0.5f);
    CHECK(a.activeVoices() == 1);
    a.groupVolume[SoundGroup::Music] = 0.5f;
    Sound::of(a, 0.1f);
    CHECK(near(Sound::of(a, 0.5f).loud(0) / normal, 0.5f, 0.05f));
    a.groupVolume[SoundGroup::Music] = 1;
    a.music("tone.sfx", 1, 0.5f);
    a.finishLoading();
    CHECK(a.activeVoices() == 2);
    Sound::of(a, 0.6f);
    CHECK(a.activeVoices() == 1 && near(Sound::of(a, 0.5f).pitch(), 440, 4));
    a.music("", 1, 0.2f);
    s = Sound::of(a, 0.4f);
    CHECK(s.loud(0, 0.3f) == 0 && s.jump() < 0.06f && a.activeVoices() == 0);

    // Direction, distance and walls.
    const std::uint32_t id = play("tone.sfx", {.loop = true, .position = {5, 0, 0}, .range = 30});
    s = Sound::of(a, 0.2f);
    CHECK(s.loud(1) > 1.8f * s.loud(0));
    const float open = s.loud(1);
    a.setBlocked(id, 1);
    Sound::of(a, 1);
    CHECK(Sound::of(a, 0.2f).loud(1) < 0.4f * open);
    a.setBlocked(id, 0);
    a.setListener(Vec3{10, 0, 0}, Vec3{1, 0, 0});
    Sound::of(a, 1);
    s = Sound::of(a, 0.2f);
    CHECK(s.loud(0) > 1.8f * s.loud(1));
    // Coming closer at 34 m/s it is a tenth higher.
    a.setListener(Vec3{}, Vec3{1, 0, 0});
    Sound passing;
    for (int i = 0; i < 60; ++i) {
        a.setVoicePosition(id, Vec3{0, 0, -30.0f + static_cast<float>(i) * 0.343f});
        const Sound part = Sound::of(a, 0.01f);
        if (i >= 30) passing.data.insert(passing.data.end(), part.data.begin(), part.data.end());
    }
    CHECK(near(passing.pitch(), 484, 9));
    a.stop(id, 0.05f);
    Sound::of(a, 0.1f);
    CHECK(a.activeVoices() == 0);

    // Too many and too loud at once.
    for (int i = 0; i < 300; ++i) a.play("tone.sfx", {.loop = i < 10});
    Sound::of(a, 0.1f);
    s = Sound::of(a, 0.5f);
    CHECK(a.stats().voices == 256 && a.stats().mixed == 64 && a.stats().limiter < 0.1f);
    float peak = 0;
    for (const float f : s.data) peak = std::max(peak, std::fabs(f));
    CHECK(peak <= 1 && peak > 0.7f);
    Sound::of(a, 6);
    CHECK(a.activeVoices() == 10);
    a.stopAll();

    // An echo that is 60 dB down after the time it was given.
    Reverb reverb;
    RoomSound room;
    room.level = 1;
    room.decay = 1.5f;
    room.damping = 0;
    reverb.set(room);
    Sound echo;
    echo.data.assign(48000 * 4, 0);
    std::vector<float> in(48000 * 2, 0.0f);
    for (int i = 0; i < 24000; ++i) in[static_cast<std::size_t>(i)] = std::sin(static_cast<float>(i) * 0.05f) * 0.1f;
    for (int i = 0; i < 200; ++i) reverb.process(in.data() + i * 480, echo.data.data() + i * 960, 480);
    const float drop = 20 * std::log10(echo.loud(0, 0.5f, 0.6f) / echo.loud(0, 1.25f, 1.35f));
    CHECK(near(drop, 30, 5));
}

void testAcoustics() {
    World w;
    Scene& s = w.scene;
    const auto wall = [&](const Vec3& at, const Vec3& size) {
        const Entity e = s.create("Wall");
        s.add<Collider>(e).size = size;
        s.transform(e).position = at;
        s.markDirty(e);
        return e;
    };
    wall({0, -0.5f, 0}, {400, 1, 400});
    const auto room = [&](const Vec3& c, float size, float height) {
        wall(c + Vec3{0, height + 0.5f, 0}, {size, 1, size});
        for (const float side : {-1.0f, 1.0f}) {
            wall(c + Vec3{side * (size / 2 + 0.5f), height / 2, 0}, {1, height, size});
            wall(c + Vec3{0, height / 2, side * (size / 2 + 0.5f)}, {size, height, 1});
        }
    };
    room({0, 0, 0}, 5, 3);
    room({100, 0, 0}, 40, 16);
    s.add<CharacterController>(s.create("Somebody"));
    w.startPlay();
    w.tick();
    const auto at = [&](const Vec3& ear) {
        Acoustics a;
        a.survey(w.physics, ear);
        return a;
    };
    const Acoustics small = at({0, 1.6f, 0});
    const Acoustics hall = at({100, 1.6f, 0});
    const Acoustics field = at({50, 1.6f, 100});
    std::printf("  echo: room of 5 m %.2f s, hall of 40 m %.2f s, in the open %.0f%% sky\n", static_cast<double>(small.seconds), static_cast<double>(hall.seconds), static_cast<double>(field.open * 100));
    CHECK(small.open == 0 && hall.open == 0 && field.open > 0.45f);
    CHECK(small.seconds > 0.2f && small.seconds < 0.8f && hall.seconds > 1.5f && hall.seconds < 5);
    CHECK(field.sound(Vec3{1, 0, 0}).level < 0.06f && small.sound(Vec3{1, 0, 0}).level > 0.3f);
    CHECK(w.physics.openBetween({0, 1.6f, 0}, {2, 1.6f, 1}) && !w.physics.openBetween({0, 1.6f, 0}, {8, 1.6f, 0}));
    CHECK(w.physics.openBetween({10, 1.6f, 0}, {2.9f, 1.6f, 0}));  // A sound in a wall is heard on this side of it.
    CHECK(near(w.physics.wallDistance({0, 1.5f, 0}, {1, 0, 0}, 50), 2.5f, 1e-3f));
    // With a device, though one that plays into nothing, the mixer runs on its own thread beside the game.
    SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);
    if (w.audio.initialize()) {
        w.audio.setRoot(fs::path(ORANGE_TEST_DATA));
        const Entity source = s.create("Radio");
        AudioSource& radio = s.add<AudioSource>(source);
        radio.clip = "long.ogg";
        radio.loop = true;
        const Entity eye = s.create("Eye");
        s.add<Camera>(eye);
        for (int i = 0; i < 90; ++i) {
            s.transform(eye).position = Vec3{static_cast<float>(i) * 0.1f, 1.6f, 0};
            s.markDirty(eye);
            if (i % 5 == 0) w.audio.play("short.ogg", {.position = {0, 1, 0}, .range = 20});
            w.tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
        }
        CHECK(w.audio.stats().voices > 0 && w.acoustics.size > 0);
        w.audio.shutdown();
    }
    w.stopPlay();
}

// Keys from a password: equal on both sides, different every time, and nothing can be changed on the way.
void testSecret() {
    using Bytes = std::vector<std::uint8_t>;
    const auto text = [](const char* t) { return Bytes(t, t + std::strlen(t)); };
    const auto meet = [](Secret& host, Secret& guest) { return host.meet(guest.hello().data()) && guest.meet(host.hello().data()); };
    const std::uint8_t header[4] = {1, 2, 3, 4};
    for (const char* password : {"", "melon", "a longer one with \xc3\xa4"}) {
        Secret host(true, password), guest(false, password);
        CHECK(meet(host, guest) && host.hello() != guest.hello());
        Bytes sent, back;
        for (int i = 0; i < 100; ++i) {
            const Bytes plain(static_cast<std::size_t>(i * 37), static_cast<std::uint8_t>(i));
            sent.clear();
            guest.seal(sent, header, 4, plain.data(), plain.size());
            CHECK(sent.size() == plain.size() + Secret::kSeal && host.open(back, header, 4, sent.data(), sent.size()) && back == plain);
            sent.clear();
            host.seal(sent, header, 4, plain.data(), plain.size());
            CHECK(guest.open(back, header, 4, sent.data(), sent.size()) && back == plain);
        }
        // Said twice it looks different, and the second cannot come first.
        const Bytes word = text("the same words");
        Bytes one, two;
        guest.seal(one, header, 4, word.data(), word.size());
        guest.seal(two, header, 4, word.data(), word.size());
        CHECK(one != two && std::search(one.begin(), one.end(), word.begin(), word.end()) == one.end());
        CHECK(!host.open(back, header, 4, two.data(), two.size()));
        for (std::size_t i = 0; i < one.size(); ++i) {
            Bytes changed = one;
            changed[i] ^= 1;
            CHECK(!host.open(back, header, 4, changed.data(), changed.size()));
        }
        const std::uint8_t other[4] = {1, 2, 3, 5};
        CHECK(!host.open(back, other, 4, one.data(), one.size()) && !host.open(back, header, 4, one.data(), 7) && !host.open(back, header, 4, one.data(), one.size() - 1));
        CHECK(host.open(back, header, 4, one.data(), one.size()) && back == word && !host.open(back, header, 4, one.data(), one.size()));  // Once.
    }
    Secret host(true, "melon"), guest(false, "lemon");
    Bytes sent, back;
    CHECK(meet(host, guest));
    guest.seal(sent, header, 4, header, 4);
    CHECK(!host.open(back, header, 4, sent.data(), sent.size()));
    // Numbers that would give everybody the same keys.
    for (const std::uint8_t low : {0, 1}) {
        Secret careful(true, "melon");
        std::uint8_t bad[32]{low};
        CHECK(!careful.meet(bad) && !careful.ready());
    }
}

// Three machines, one of them late, that only tell each other what is pressed.
void testTogether() {
    const TempFolder folder("together");
    fs::create_directories(folder.path / "scripts");
    folder.write("scripts/walk.lua", R"(
local W = {}
function W:start()
  self.camera = Scene.camera()
  self.number = Input.player()
  Task.run(function()
    while true do
      Task.wait(0.1)
      if Input.key("e") then self.entity.position = self.entity.position + vec3(0, 0, 1) end
    end
  end)
end
function W:update()
  local p = self.entity.position
  self.entity.position = p + vec3(Input.key("d") and 0.1 or 0, 0, 0)
  self.camera.position = self.entity.position + vec3(0, 5, 0)
  if Input.pressed("space") then
    local b = Scene.create("Ball" .. self.number)
    b.position = self.entity.position + vec3(math.random(), 3, 0)
    b:add("Collider")
    b:add("RigidBody")
  end
  UI.text(10, 10, "Player " .. self.number)
end
return W)");
    struct Machine {
        World w;
        Session s;
    };
    const auto build = [&](Machine& m) {
        m.w.assets.setRoot(folder.path);
        Scene& s = m.w.scene;
        s.seedUuids(3);
        s.add<Camera>(s.create("Eye"));
        const Entity floor = s.create("Floor");
        s.add<Collider>(floor).size = Vec3{200, 1, 200};
        s.transform(floor).position = Vec3{0, -0.5f, 0};
        const Entity hero = s.create("Hero");
        s.add<PlayerEntity>(hero).spacing = 2;
        s.add<Script>(hero).file = "scripts/walk.lua";
        s.updateTransforms();
    };
    Machine host;
    Machine first;
    Machine late;
    build(host);
    host.s.password = first.s.password = late.s.password = "melon";
    CHECK(host.s.host(host.w, 0, 7, 3));
    if (!host.s.active()) return;
    std::vector<Machine*> running{&host};
    std::map<std::uint32_t, std::uint64_t> worlds;  // By tick, whoever got there first.
    int differ = 0;
    int same = 0;
    const auto step = [&](Machine& m) {
        m.s.pump(m.w);
        if (m.w.session == nullptr || !m.s.ready(m.w)) return false;
        m.w.tick();
        const auto [it, fresh] = worlds.try_emplace(m.s.tick(), m.w.fingerprint());
        if (!fresh) ++(it->second == m.w.fingerprint() ? same : differ);
        return true;
    };
    // Until the slowest has run that many ticks more.
    const auto run = [&](std::uint32_t ticks) {
        const std::uint32_t goal = host.s.tick() + ticks;
        const auto started = std::chrono::steady_clock::now();
        while (std::any_of(running.begin(), running.end(), [&](Machine* m) { return m->w.session != nullptr && m->s.tick() < goal; }) && std::chrono::steady_clock::now() - started < std::chrono::seconds(20)) {
            bool any = false;
            for (Machine* m : running) {
                if (m != &host || m->s.tick() < goal) any |= step(*m);
            }
            if (!any) std::this_thread::yield();
        }
    };
    const auto join = [&](Machine& m) {
        std::atomic<int> result{-1};
        std::thread t([&] { result = m.s.join(m.w, "127.0.0.1", host.s.port()) ? 1 : 0; });
        while (result < 0) {
            host.s.pump(host.w);
            std::this_thread::yield();
        }
        t.join();
        return result == 1;
    };
    // Nobody waits for a newcomer, who first has to run through all that happened.
    const auto until = [&](std::size_t players) {
        for (int i = 0; i < 2000 && std::any_of(running.begin(), running.end(), [&](Machine* m) { return m->w.players.size() != players; }); ++i) {
            run(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    };
    const auto at = [](Machine& m, std::size_t player) { return player < m.w.players.size() ? m.w.scene.transform(m.w.players[player].entity).position : Vec3{-1, -1, -1}; };
    const int d = Input::scancode("D");
    const int e = Input::scancode("E");

    host.w.input.setKey(d, true);
    run(60);
    first.w.assets.setRoot(folder.path);
    CHECK(join(first));
    running.push_back(&first);
    until(2);
    CHECK(first.w.players.size() == 2 && first.w.localPlayer == 2 && host.w.players.size() == 2);
    const Vec3 stood = at(host, 1);
    first.w.input.setKey(e, true);
    run(120);
    host.w.input.setKey(d, false);
    first.w.input.setKey(Input::scancode("Space"), true);
    run(30);
    // Everyone moved by their own keys and not by those of somebody else.
    CHECK(at(host, 0).x > 15 && near(at(host, 0).z, 0, 0.001f));
    CHECK(at(host, 1).z > stood.z + 10 && near(at(host, 1).x, 2, 0.001f));
    CHECK(host.w.scene.find("Ball2") != kNoEntity && host.w.scene.find("Ball1") == kNoEntity);
    // Each sees through a camera and has texts of its own.
    CameraView a;
    CameraView b;
    CHECK(host.w.activeCamera(a) && first.w.activeCamera(b) && a.position.x > 15 && near(b.position.x, 2, 0.01f));
    CHECK(host.w.ui.size() == 1 && first.w.ui.size() == 1 && host.w.ui[0].text == "Player 1" && first.w.ui[0].text == "Player 2");

    late.w.assets.setRoot(folder.path);
    CHECK(join(late));
    running.push_back(&late);
    until(3);
    run(200);
    CHECK(late.w.players.size() == 3 && late.w.localPlayer == 3 && late.w.scene.find("Ball2") != kNoEntity);
    CHECK(host.s.compared() > 3);

    // Somebody leaves without a word. The others go on.
    running.erase(running.begin() + 1);
    first.s.leave(first.w);
    run(60);
    CHECK(host.w.players.size() == 2 && late.w.players.size() == 2 && late.w.players[1].number == 3);
    CHECK(near(at(late, 0).x, at(host, 0).x, 0) && differ == 0 && same > 500);
    std::printf("  %d worlds compared, %d differ, the host sent %zu bytes in %u ticks\n", same + differ, differ, host.s.sent(), host.s.tick());

    // Without the password nobody gets in, and trying many takes long.
    {
        Machine curious;
        curious.w.assets.setRoot(folder.path);
        const auto begun = std::chrono::steady_clock::now();
        for (const char* wrong : {"", "lemon", "Melon"}) {
            curious.s.password = wrong;
            CHECK(!join(curious) && curious.s.trouble().find("password") != std::string::npos);
        }
        CHECK(std::chrono::steady_clock::now() - begun > std::chrono::milliseconds(1900));
    }

    // With other files it would not be the same game.
    Machine other;
    other.s.password = "melon";
    folder.write("scripts/more.lua", "return {}");
    other.w.assets.setRoot(folder.path);
    CHECK(!join(other) && other.s.trouble().find("files") != std::string::npos && other.w.session == nullptr);
    // A world that goes another way is noticed and has to leave.
    late.w.scene.transform(late.w.players[0].entity).position.x += 1;
    run(130);
    CHECK(late.w.session == nullptr && late.w.quitRequested && host.w.session != nullptr && host.w.players.size() == 1);
    CHECK(host.w.scripts.errors() == 0 && late.w.scripts.errors() == 0);
    host.s.leave(host.w);
}

// A guest runs ahead, and goes back when the others did something else than expected. Nobody else notices.
void testPrediction() {
    const bool pooled = std::exchange(ScriptMemory::pooled, true);
    const TempFolder folder("prediction");
    fs::copy(fs::path(ORANGE_PROJECTS) / "templates" / "third_person", folder.path, fs::copy_options::recursive | fs::copy_options::overwrite_existing);
    folder.write("sounds/tick.sfx", R"({"wave": "sine", "frequency": 440, "sustain": 0.2})");
    folder.write("scripts/noise.lua", R"(
local N = {shots = 0}
function N:start()
  self.number = Input.player()
  Task.run(function() while true do Task.wait(0.4) self.beat = math.random() end end)
end
function N:update()
  if Input.pressed("f") then
    self.shots = self.shots + 1
    print("shot " .. self.number .. " " .. self.shots)
    Audio.play("sounds/tick.sfx", {position = self.entity.position})
    local b = Scene.create("Shot")
    b.position = self.entity.position + vec3(math.random(), 3, 0)
    b:add("Collider")
    b:add("RigidBody")
  end
  if Input.pressed("m") then self.hum = Audio.play("sounds/tick.sfx", {position = self.entity.position, loop = true}) end
  if Input.pressed("n") then Audio.stop(self.hum) end
  if Input.pressed("l") then Scene.load("scenes/main.scene") end
end
return N)");
    struct Machine {
        World w;
        Session s;
        unsigned dice = 1;
    };
    const auto load = [&](Machine& m) {
        m.w.assets.setRoot(folder.path);
        m.w.audio.setRoot(folder.path);
        CHECK(m.w.scene.loadFile((folder.path / "scenes" / "main.scene").string()));
        Scene& s = m.w.scene;
        const Entity hero = s.pool<PlayerEntity>().entities()[0];
        s.seedUuids(5);
        const Entity noise = s.create("Noise");
        s.setParent(noise, hero);
        s.add<Script>(noise).file = "scripts/noise.lua";
    };
    Machine host;
    Machine guest;
    load(host);
    guest.w.assets.setRoot(folder.path);
    guest.w.audio.setRoot(folder.path);
    guest.s.predict = true;
    guest.s.lag = 0.03;
    guest.s.jitter = 0.01;
    guest.dice = 99;
    Log::clear();
    CHECK(host.s.host(host.w, 0, 7, 2));
    if (!host.s.active()) return;
    std::atomic<int> result{-1};
    std::thread t([&] { result = guest.s.join(guest.w, "127.0.0.1", host.s.port()) ? 1 : 0; });
    while (result < 0) {
        host.s.pump(host.w);
        std::this_thread::yield();
    }
    t.join();
    CHECK(result == 1);
    // Four times as fast as in reality, so the connection is like one of 120 ms.
    constexpr auto kPace = std::chrono::microseconds(4000);
    bool wild = false;
    double worst = 0;
    double all = 0;
    int steps = 0;
    std::array<std::chrono::steady_clock::time_point, 2> next{std::chrono::steady_clock::now(), std::chrono::steady_clock::now()};
    const auto run = [&](double seconds) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        while (std::chrono::steady_clock::now() < until && host.w.session != nullptr && guest.w.session != nullptr) {
            for (Machine* m : {&host, &guest}) {
                auto& when = next[m == &host ? 0 : 1];
                m->s.pump(m->w);
                if (m->w.session == nullptr || std::chrono::steady_clock::now() < when || !m->s.ready(m->w)) continue;
                when = std::max(when + kPace, std::chrono::steady_clock::now() - 10 * kPace);
                m->dice = m->dice * 1664525u + 1013904223u;
                if (wild && (m->dice >> 20) % 6 == 0) {
                    static const char* const keys[] = {"W", "A", "S", "D", "Space", "F", "Left Shift"};
                    m->w.input.setKey(Input::scancode(keys[(m->dice >> 8) % 7]), (m->dice >> 14) % 2 == 0);
                }
                if (wild) m->w.input.addMouse(static_cast<float>((m->dice >> 11) % 9) - 4, 0);
                const auto begin = std::chrono::steady_clock::now();
                m->w.tick();
                if (m == &guest && wild) {
                    const double took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
                    worst = std::max(worst, took);
                    all += took;
                    ++steps;
                }
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    };
    run(1.5);
    CHECK(guest.w.localPlayer == 2 && guest.s.guesses() && guest.s.ahead() == 0);
    CHECK(guest.s.shown() > guest.s.tick() + 3);
    const std::uint32_t before = host.s.compared();
    wild = true;
    const std::uint32_t begun = host.s.tick();
    for (int i = 0; i < 100 && host.s.tick() < begun + 1000; ++i) run(0.2);
    wild = false;
    CHECK(guest.s.corrected() > 20 && guest.s.repeated() > guest.s.corrected());
    std::printf("  went back %u times in %u ticks and ran %u again, a step took %.2f ms, at worst %.2f ms\n", guest.s.corrected(), guest.s.tick(), guest.s.repeated(), all / std::max(steps, 1), worst);
    for (Machine* m : {&host, &guest}) {
        for (const char* key : {"W", "A", "S", "D", "Space", "F", "Left Shift"}) m->w.input.setKey(Input::scancode(key), false);
    }
    run(1);
    // The true worlds were the same all the time.
    CHECK(host.s.compared() > before + 4 && guest.w.session != nullptr && host.w.players.size() == 2);
    // With nothing pressed the guess is right, and it is the world that the host will have. On a busy computer it takes
    // a while until all that was pressed before has arrived.
    for (std::uint32_t last = guest.s.corrected() + 1; last != guest.s.corrected() && guest.w.session != nullptr;) {
        last = guest.s.corrected();
        run(0.5);
    }
    const std::uint32_t corrected = guest.s.corrected();
    const std::uint32_t then = guest.s.shown();
    const std::uint64_t print = guest.w.fingerprint();
    while (host.s.tick() < then && host.w.session != nullptr) {
        host.s.pump(host.w);
        guest.s.pump(guest.w);
        if (host.s.tick() < then && host.s.ready(host.w)) host.w.tick();
        if (guest.w.session != nullptr && std::chrono::steady_clock::now() >= next[1] && guest.s.ready(guest.w)) {
            next[1] = std::chrono::steady_clock::now() + kPace;
            guest.w.tick();
        }
    }
    CHECK(host.s.tick() == then && host.w.fingerprint() == print && guest.s.corrected() == corrected);
    // Own keys act in the same tick. On a computer that is too slow for that, as many later as it says.
    const int later = guest.s.ahead();
    const auto place = [](Machine& m) { return translationOf(m.w.scene.transform(m.w.playerWith(2)->entity).world); };
    guest.w.input.setKey(Input::scancode("W"), true);
    const Vec3 stood = place(guest);
    next[1] = {};
    for (int i = 0, tries = 0; i < 2 + later && tries < 5000; ++tries) {
        guest.s.pump(guest.w);
        if (guest.s.ready(guest.w)) {
            guest.w.tick();
            ++i;
        } else {
            // So far ahead already that it has to wait for the host.
            host.s.pump(host.w);
            if (host.s.ready(host.w)) host.w.tick();
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    }
    CHECK(length(place(guest) - stood) > 0.001f);
    guest.w.input.setKey(Input::scancode("W"), false);
    // Every message came once from each, and every sound was heard once.
    std::map<std::string, int> shots;
    for (const LogEntry& entry : Log::snapshot()) {
        if (entry.text.starts_with("shot ")) shots[entry.text] += entry.repeat;
    }
    const bool twice = std::all_of(shots.begin(), shots.end(), [](const auto& shot) { return shot.second == 2; });
    CHECK(shots.size() > 4 && twice);
    CHECK(shots.size() > 60 || (host.w.audio.activeVoices() == guest.w.audio.activeVoices() && guest.w.audio.activeVoices() == static_cast<int>(shots.size())));
    std::printf("  %zu shots, %d and %d sounds\n", shots.size(), host.w.audio.activeVoices(), guest.w.audio.activeVoices());
    // A sound that goes on is still the one that is stopped later.
    const int quiet = host.w.audio.activeVoices();
    host.w.input.setKey(Input::scancode("M"), true);
    guest.w.input.setKey(Input::scancode("M"), true);
    run(0.3);
    CHECK(guest.w.audio.activeVoices() == quiet + 2);
    host.w.input.setKey(Input::scancode("N"), true);
    guest.w.input.setKey(Input::scancode("N"), true);
    run(0.6);
    std::vector<float> out(4800 * 2);
    for (int i = 0; i < 20; ++i) {
        host.w.audio.mix(out.data(), 4800);
        guest.w.audio.mix(out.data(), 4800);
    }
    CHECK(host.w.audio.activeVoices() == 0 && guest.w.audio.activeVoices() == 0);
    // Another scene, on the word of the one who runs ahead.
    const std::uint32_t agreed = host.s.compared();
    guest.w.input.setKey(Input::scancode("L"), true);
    run(0.3);
    CHECK(host.w.scene.find("Noise") == kNoEntity && guest.w.scene.find("Noise") == kNoEntity);
    guest.w.input.setKey(Input::scancode("L"), false);
    guest.w.input.setKey(Input::scancode("W"), true);
    wild = true;
    for (int i = 0; i < 50 && host.s.compared() < agreed + 4; ++i) run(0.2);
    CHECK(host.s.compared() >= agreed + 4 && guest.w.session != nullptr && guest.s.guesses() && host.w.players.size() == 2);
    CHECK(host.w.scripts.errors() == 0 && guest.w.scripts.errors() == 0);
    guest.s.leave(guest.w);
    host.s.leave(host.w);
    ScriptMemory::pooled = pooled;
}

// Somebody far away shoots at somebody who runs to and fro. What was on the target on the own screen hits, on every
// machine, although the target was somewhere else by then.
void testFairAim() {
    const bool pooled = std::exchange(ScriptMemory::pooled, true);
    const TempFolder folder("fair_aim");
    fs::create_directories(folder.path / "scripts");
    folder.write("scripts/duel.lua", R"(
local D = {angle = 0, shots = 0, fair = 0, plain = 0, off = 0}
function D:start() self.number = Input.player() end
function D:update()
  local dx = Input.mouse()
  self.angle = self.angle + dx
  if self.number == 1 then
    local go = (Input.key("d") and 0.15 or 0) - (Input.key("a") and 0.15 or 0)
    self.entity.position = self.entity.position + vec3(0, 0, go)
  end
  if Input.pressed("f") then
    local from, way = self.entity.position, vec3(math.cos(self.angle), 0, math.sin(self.angle))
    self.shots = self.shots + 1
    local hit = Physics.aim(from, way, 100, self.entity)
    if hit and hit.entity.name == "Hero" then
      self.fair = self.fair + 1
      self.off = math.max(self.off, (hit.seen - hit.point):length())
    end
    local hard = Physics.raycast(from, way, 100, self.entity)
    if hard and hard.entity.name == "Hero" then self.plain = self.plain + 1 end
    local strict = Physics.aim(from, way, 100, self.entity, 0)
    assert((strict ~= nil) == (hard ~= nil))
  end
end
function D:pack() return {shots = self.shots, fair = self.fair, plain = self.plain, off = self.off} end
return D)");
    struct Machine {
        World w;
        Session s;
    };
    Machine host, guest;
    for (Machine* m : {&host, &guest}) m->w.assets.setRoot(folder.path);
    Scene& s = host.w.scene;
    s.seedUuids(3);
    s.add<Camera>(s.create("Eye"));
    const Entity hero = s.create("Hero");
    s.add<PlayerEntity>(hero).spacing = 15;
    s.add<Collider>(hero).size = Vec3{0.7f, 1.8f, 0.7f};
    s.add<Script>(hero).file = "scripts/duel.lua";
    s.updateTransforms();
    guest.s.predict = true;
    guest.s.lag = 0.04;
    CHECK(host.s.host(host.w, 0, 7, 2));
    std::atomic<int> result{-1};
    std::thread t([&] { result = guest.s.join(guest.w, "127.0.0.1", host.s.port()) ? 1 : 0; });
    while (result < 0) {
        host.s.pump(host.w);
        std::this_thread::yield();
    }
    t.join();
    CHECK(result == 1);
    // Four times as fast as in reality.
    std::array<std::chrono::steady_clock::time_point, 2> next{std::chrono::steady_clock::now(), std::chrono::steady_clock::now()};
    const int keys[2] = {Input::scancode("A"), Input::scancode("D")};
    const int fire = Input::scancode("F");
    double angle = 0;
    int steps = 0;
    const auto run = [&](double seconds, bool duel) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
        while (std::chrono::steady_clock::now() < until && host.w.session != nullptr && guest.w.session != nullptr) {
            for (Machine* m : {&host, &guest}) {
                auto& when = next[m == &host ? 0 : 1];
                m->s.pump(m->w);
                if (m->w.session == nullptr || std::chrono::steady_clock::now() < when || !m->s.ready(m->w)) continue;
                when = std::max(when + std::chrono::microseconds(4000), std::chrono::steady_clock::now() - std::chrono::milliseconds(40));
                if (m == &host) {
                    const int way = m->s.tick() / 13 % 2;
                    m->w.input.setKey(keys[way], duel);
                    m->w.input.setKey(keys[1 - way], false);
                } else if (duel && guest.s.ahead() == 0) {
                    // At the middle of what is seen there, every few ticks.
                    const World::Player* me = guest.w.playerWith(2);
                    const World::Player* they = guest.w.playerWith(1);
                    if (me != nullptr && they != nullptr) {
                        const Vec3 to = guest.w.shownAt(they->entity) - guest.w.shownAt(me->entity);
                        const float turn = static_cast<float>(std::atan2(to.z, to.x) - angle);
                        guest.w.input.addMouse(turn, 0);
                        angle += static_cast<double>(turn);
                        guest.w.input.setKey(fire, ++steps % 7 == 0);
                    }
                } else {
                    guest.w.input.setKey(fire, false);
                }
                m->w.tick();
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
    };
    run(1, false);
    CHECK(guest.w.localPlayer == 2 && guest.s.guesses() && host.w.aims);
    // Places alone are no reason to go back.
    const std::uint32_t calm = guest.s.corrected();
    run(0.5, false);
    CHECK(guest.s.corrected() == calm);
    run(4, true);
    run(1, false);
    int shots = 0, fair = 0, plain = 0;
    float off = 0;
    const Json kept = host.w.playerWith(2) != nullptr ? host.w.scripts.pack(host.w.playerWith(2)->entity) : Json();
    CHECK(kept.is_object());
    if (!kept.is_object()) return;
    shots = kept.value("shots", 0);
    fair = kept.value("fair", 0);
    plain = kept.value("plain", 0);
    off = kept.value("off", 0.0f);
    std::printf("  %d shots, %d hit what was seen, %d would hit without, up to %.2f m beside\n", shots, fair, plain, static_cast<double>(off));
    CHECK(shots > 60 && fair >= shots - 2 && plain < shots * 9 / 10 && off > 0.5f);
    CHECK(host.s.compared() > 3 && guest.w.session != nullptr && host.w.players.size() == 2);
    CHECK(host.w.scripts.errors() == 0 && guest.w.scripts.errors() == 0);
    host.s.leave(host.w);
    guest.s.leave(guest.w);
    ScriptMemory::pooled = pooled;
}

// The same from a menu: scripts ask, and whoever runs the world serves it.
void testLobby() {
    const TempFolder folder("lobby");
    fs::create_directories(folder.path / "scripts");
    fs::create_directories(folder.path / "scenes");
    folder.write("scripts/menu.lua", R"(
local M = {}
function M:update()
  self.found = Game.find(27655)
  if Input.pressed("h") then Game.host("scenes/level.scene", 27655, "Anna's island", "secret") end
  if Input.pressed("g") and self.found[1].locked then Game.join(self.found[1].address, self.found[1].port, "secret") end
  if Input.pressed("j") then Game.join("127.0.0.1", 27655) end
  if Input.pressed("n") then Game.host("scenes/none.scene") end
end
return M)");
    folder.write("scripts/hero.lua", "return { update = function(self) if Input.pressed('l') then Game.leave() end if Input.pressed('m') then Scene.load('scenes/next.scene') end end }");
    {
        Scene s;
        s.add<Script>(s.create("Menu")).file = "scripts/menu.lua";
        CHECK(s.saveFile((folder.path / "scenes/menu.scene").string()));
        Scene l;
        l.add<Camera>(l.create("Eye"));
        const Entity hero = l.create("Hero");
        l.add<PlayerEntity>(hero);
        l.add<Script>(hero).file = "scripts/hero.lua";
        CHECK(l.saveFile((folder.path / "scenes/level.scene").string()));
        l.create("Next");
        CHECK(l.saveFile((folder.path / "scenes/next.scene").string()));
    }
    struct Machine {
        World w;
        Session s;
    };
    Machine a;
    Machine b;
    for (Machine* m : {&a, &b}) {
        m->w.assets.setRoot(folder.path);
        m->s.returns = true;
        m->w.scene.loadFile((folder.path / "scenes/menu.scene").string());
        m->w.saves.values["coins"] = m == &a ? 100 : 5;
        m->w.startPlay(1);
    }
    const auto step = [](Machine& m) {
        m.s.pump(m.w);
        if (m.w.session == nullptr || m.s.ready(m.w)) m.w.tick();
    };
    const auto press = [&](Machine& m, const char* key) {
        m.w.input.setKey(Input::scancode(key), true);
        for (int i = 0; i < 8 && m.w.wish.what == World::Wish::Nothing; ++i) step(m);
        m.w.input.setKey(Input::scancode(key), false);
        CHECK(m.w.wish.what != World::Wish::Nothing);
    };
    press(a, "N");
    a.s.serve(a.w, "scenes/menu.scene", 1);
    CHECK(!a.w.sessionTrouble.empty() && a.w.playing() && a.w.scene.find("Menu") != kNoEntity);
    press(a, "H");
    a.s.serve(a.w, "scenes/menu.scene", 1);
    CHECK(a.w.session == &a.s && a.w.scene.find("Hero") != kNoEntity && a.w.players.size() == 1);
    // The other one sees it in its menu, and a program with other files does not.
    Finder stranger;
    const auto seen = [&] { return b.w.findGames({27655}); };
    for (int i = 0; i < 3000 && seen().empty(); ++i) {
        step(a);
        stranger.look(1, {27655});
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(seen().size() == 1 && seen()[0].name == "Anna's island" && seen()[0].port == 27655 && seen()[0].players == 1 && seen()[0].locked);
    CHECK(stranger.look(1, {27655}).empty());
    step(b);
    press(b, "G");
    std::atomic<bool> done{false};
    std::thread t([&] {
        b.s.serve(b.w, "scenes/menu.scene", 1);
        done = true;
    });
    while (!done) {
        step(a);
        std::this_thread::yield();
    }
    t.join();
    CHECK(b.w.session == &b.s && b.w.saves.values["coins"] == 100);  // The progress of the host counts.
    const auto together = [&](const auto& until) {
        const auto started = std::chrono::steady_clock::now();
        while (!until() && std::chrono::steady_clock::now() - started < std::chrono::seconds(10)) {
            step(a);
            for (int i = 0; i < 4 && b.w.wish.what == World::Wish::Nothing; ++i) step(b);  // It has something to catch up with.
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        return until();
    };
    CHECK(together([&] { return a.w.players.size() == 2 && b.w.players.size() == 2; }));
    // One of them opens the next scene, and both are in it with a body each.
    b.w.input.setKey(Input::scancode("M"), true);
    const auto next = [](Machine& m) { return m.w.scene.find("Next") != kNoEntity && m.w.players.size() == 2 && m.w.scene.valid(m.w.players[1].entity) && m.w.scene.pool<PlayerEntity>().size() == 2; };
    CHECK(together([&] { return next(a) && next(b); }));
    b.w.input.setKey(Input::scancode("M"), false);
    const std::uint32_t before = a.s.compared();
    CHECK(together([&] { return a.s.compared() > before + 1; }));
    // The host goes: the guest is back in the menu, which can say why.
    a.w.input.setKey(Input::scancode("L"), true);
    CHECK(together([&] { return a.w.wish.what == World::Wish::Leave; }));
    a.s.serve(a.w, "scenes/menu.scene", 1);
    CHECK(a.w.session == nullptr && a.w.scene.find("Menu") != kNoEntity && a.w.players.empty() && a.w.sessionTrouble.empty());
    CHECK(together([&] { return b.w.wish.what == World::Wish::Leave; }));
    b.s.serve(b.w, "scenes/menu.scene", 1);
    CHECK(b.w.session == nullptr && b.w.playing() && b.w.scene.find("Menu") != kNoEntity && !b.w.sessionTrouble.empty() && !b.w.saves.frozen && b.w.saves.values["coins"] == 5);
    CHECK(a.w.scripts.errors() == 0 && b.w.scripts.errors() == 0);
}

// Whoever listens gets all kinds of things sent.
void testStrangers() {
    const TempFolder folder("strangers");
    World w;
    w.assets.setRoot(folder.path);
    w.scene.add<Camera>(w.scene.create("Eye"));
    w.scene.add<PlayerEntity>(w.scene.create("Hero"));
    Session host;
    CHECK(host.host(w, 0, 1));
    std::mt19937 random(5);
    const auto message = [](char type, const std::string& content) {
        std::string m(5, type);
        const std::uint32_t size = static_cast<std::uint32_t>(content.size());
        std::memcpy(m.data(), &size, 4);
        return m + content;
    };
    int refused = 0;
    // Every second one of the later ones knows how to begin, and sends its nonsense sealed as it should be.
    for (int i = 0; i < 260; ++i) {
        const int s = call(host.port());
        CHECK(s >= 0);
        std::string bytes;
        switch (i % 8) {
            case 0: for (int k = 0; k < 300; ++k) bytes.push_back(static_cast<char>(random())); break;
            case 1: bytes = message('H', "{\"protocol\":"); break;
            case 2: bytes = message('H', "[1,2]") + message('R', ""); break;
            case 3: bytes = message('I', std::string(3, 'x')); break;
            case 4: bytes = std::string("\xff\xff\xff\xff", 4) + "H"; break;
            case 5: bytes = message('H', "{\"protocol\":1,\"content\":7,\"actions\":3}"); break;
            case 6: bytes = message('H', std::string(5000, '[')); break;
            default: bytes = "GET / HTTP/1.1\r\n\r\n"; break;
        }
        if (i >= 240) {
            // Beginnings that are none.
            bytes = message('S', std::string(1, 5) + std::string(static_cast<std::size_t>(i % 2 == 0 ? 32 : i - 230), i % 4 == 0 ? 0 : 'x'));
            if (i % 4 == 2) bytes += bytes;
        } else if (i >= 120) {
            Secret own(false, "");
            const std::string hello(own.hello().begin(), own.hello().end()), first = message('S', std::string(1, 5) + hello);
            CHECK(say(s, first));
            std::uint8_t answer[37]{};
            std::size_t got = 0;
            for (int k = 0; k < 2000 && got < sizeof answer; ++k) {
                host.pump(w);
                if (const long n = hear(s, answer + got, sizeof answer - got, 1); n > 0) got += static_cast<std::size_t>(n);
            }
            CHECK(got == sizeof answer && answer[4] == 'S' && own.meet(answer + 5));
            std::vector<std::uint8_t> out;
            for (std::size_t from = 0; from < bytes.size();) {
                // The messages that are in there, or all as one.
                std::uint32_t size = 0;
                std::memcpy(&size, bytes.data() + from, std::min<std::size_t>(4, bytes.size() - from));
                const bool fits = bytes.size() - from >= 5 && size <= bytes.size() - from - 5;
                const std::string plain = fits ? bytes.substr(from + 4, 1 + size) : bytes.substr(from);
                from += fits ? 5 + size : plain.size();
                const std::uint32_t sealed = static_cast<std::uint32_t>(plain.size() + Secret::kSeal);
                const auto* head = reinterpret_cast<const std::uint8_t*>(&sealed);
                out.insert(out.end(), head, head + 4);
                own.seal(out, head, 4, reinterpret_cast<const std::uint8_t*>(plain.data()), plain.size());
            }
            if (i == 137 || i == 201) out.back() ^= 1;  // Each of them makes the next one wait for a second.
            bytes.assign(out.begin(), out.end());
        }
        CHECK(say(s, bytes));
        shutdown(s, kDone);
        for (int k = 0; k < 200; ++k) {
            host.pump(w);
            if (host.ready(w)) w.tick();
            char part[4096];
            const long n = hear(s, part, sizeof part, 1);
            if (n == 0 || n == net::kBroken) {
                ++refused;
                break;
            }
        }
        net::close(s);
    }
    CHECK(refused == 260 && host.active() && w.players.size() == 1);
    host.leave(w);
}

// Two games that only know a server in between: by code and from its list, with and without a password.
void testRelay() {
    MeetingCode parsed;
    CHECK(MeetingCode::parse("k7qf-92mx", parsed) && parsed.room == "K7QF" && parsed.own == "92MX" && parsed.text() == "K7QF-92MX");
    CHECK(MeetingCode::parse("K7QF OPEN", parsed) && parsed.own.empty() && parsed.text() == "K7QF-OPEN");
    for (const char* address : {"127.0.0.1", "localhost", "K7QF", "ABCD-92MX", "K7QF-92M0", "K7QF-92MXA", "", "game.example.org"}) CHECK(!MeetingCode::parse(address, parsed));

    const TempFolder folder("relay");
    Relay::Limits limits;
    limits.each = 60;
    limits.asks = 100000;
    Relay relay(limits);
    CHECK(relay.open(0));
    const std::string where = "127.0.0.1:" + std::to_string(relay.port());
    std::atomic<bool> stop{false};
    std::thread server([&] {
        while (!stop) relay.pump(5);
    });
    struct Machine {
        World w;
        Session s;
    };
    const auto build = [&](Machine& m, const std::string& password) {
        m.w.assets.setRoot(folder.path);
        m.w.scene.add<Camera>(m.w.scene.create("Eye"));
        m.w.scene.add<PlayerEntity>(m.w.scene.create("Hero"));
        m.s.relay = m.w.relay = where;
        m.s.password = password;
    };
    const auto step = [](Machine& m) {
        m.s.pump(m.w);
        if (m.w.session != nullptr && m.s.ready(m.w)) m.w.tick();
    };
    const auto until = [](const auto& done, const auto& meanwhile) {
        const auto started = std::chrono::steady_clock::now();
        while (!done() && std::chrono::steady_clock::now() - started < std::chrono::seconds(12)) {
            meanwhile();
            std::this_thread::sleep_for(std::chrono::microseconds(300));
        }
        return done();
    };
    for (const bool listed : {false, true}) {
        Machine host, guest;
        build(host, listed ? "melon" : "");
        build(guest, listed ? "melon" : "");
        host.s.title = "Anna's island";
        host.s.online = listed ? Session::Listed : Session::WithCode;
        CHECK(host.s.host(host.w, 0, 1));
        CHECK(until([&] { return !host.s.code().empty(); }, [&] { host.s.pump(host.w); }));
        std::string code = host.s.code();
        CHECK(code.size() == 9 && code.ends_with("-OPEN") == listed && relay.trouble().empty());
        // Only what may be seen is in the list.
        std::vector<FoundGame> found;
        const auto asked = std::chrono::steady_clock::now();
        const auto seen = [&] { return !found.empty() && found.back().online; };
        until([&] {
            found = guest.w.findGames({host.s.port()}, true);
            return seen() || (!listed && std::chrono::steady_clock::now() - asked > std::chrono::seconds(1));
        }, [&] { host.s.pump(host.w); });
        if (listed) {
            CHECK(seen() && found.back().name == "Anna's island" && found.back().address == code && found.back().locked && found.back().players == 1);
        } else {
            CHECK(!seen() && found.size() == 1);  // That from the local network.
        }
        const auto join = [&](Machine& m, const std::string& with) {
            std::atomic<int> result{-1};
            std::thread t([&] { result = m.s.join(m.w, with, 1) ? 1 : 0; });
            while (result < 0) {
                host.s.pump(host.w);
                std::this_thread::yield();
            }
            t.join();
            return result == 1;
        };
        std::string wrong = code;
        wrong[wrong.size() - 1] = wrong.back() == '2' ? '3' : '2';
        if (!listed) CHECK(!join(guest, wrong) && guest.s.trouble().find("code") != std::string::npos);
        wrong = code;
        wrong[0] = wrong[0] == '2' ? '3' : '2';  // Without any digit it would be the name of a computer.
        CHECK(!join(guest, wrong) && guest.s.trouble() == "there is no game with this code");
        CHECK(join(guest, code) && guest.s.code() == code);
        CHECK(until([&] { return guest.w.players.size() == 2 && guest.s.tick() > 130 && host.s.compared() > 1; }, [&] {
            step(host);
            for (int i = 0; i < 3; ++i) step(guest);
        }));
        CHECK(relay.passed() > 1000);
        host.s.leave(host.w);
        CHECK(until([&] { return guest.w.session == nullptr; }, [&] { step(guest); }));
    }
    // Nonsense, half sentences and silence. The relay goes on.
    std::mt19937 random(3);
    std::vector<int> open;
    int answered = 0;
    for (int i = 0; i < 200; ++i) {
        const int s = call(relay.port());
        CHECK(s >= 0);
        std::string words;
        switch (i % 10) {
            case 0: for (int k = 0; k < 2000; ++k) words.push_back(static_cast<char>(random())); break;
            case 1: words = "ORANGE 1 JOIN \n"; break;
            case 2: words = "ORANGE 1 ACCEPT AAAAAAAAAAAAAAAAAAAAAAAAAA\nhello"; break;
            case 3: words = "ORANGE 2 LIST 0\n"; break;
            case 4: words = "ORANGE 1 HOST 00 1 0 1 zz\n"; break;
            case 5: words = "ORANGE 1 HOST 00 1 0 1 41\nPLAYERS 99999999999999999999\nGUEST x\n"; break;
            case 6: words = "ORANGE 1 LIST ../..\n"; break;
            case 7: words = "ORANGE 1 HO"; break;
            case 8: words = "GET / HTTP/1.1\r\n\r\n"; break;
            default: words = "ORANGE 1 LIST 00\n"; break;
        }
        CHECK(say(s, words));
        if (i % 10 == 7 && open.size() < 20) {
            open.push_back(s);
            continue;
        }
        shutdown(s, kDone);
        char part[512];
        long n = 0;
        while ((n = hear(s, part, sizeof part, 5000)) > 0) {}
        answered += n == 0 || n == net::kBroken ? 1 : 0;
        net::close(s);
    }
    CHECK(answered == 180);
    for (const int s : open) net::close(s);
    stop = true;
    server.join();
    for (int i = 0; i < 20; ++i) relay.pump(5);
    CHECK(relay.connections() == 0 && relay.rooms() == 0 && relay.pairs() == 0);
    // Who calls too often, or holds too many connections, has to wait.
    Relay::Limits small;
    small.each = 3;
    small.asks = 2;
    Relay strict(small);
    CHECK(strict.open(0));
    std::vector<int> many;
    for (int i = 0; i < 5; ++i) {
        const int s = call(strict.port());
        CHECK(s >= 0);
        many.push_back(s);
        strict.pump(50);
    }
    CHECK(strict.connections() == 3);
    std::string heard;
    for (int i = 0; i < 3; ++i) {
        CHECK(say(many[static_cast<std::size_t>(i)], "ORANGE 1 LIST 00\n"));
        for (int k = 0; k < 5; ++k) strict.pump(10);
        char part[200];
        const long n = hear(many[static_cast<std::size_t>(i)], part, sizeof part, 1000);
        heard.append(part, static_cast<std::size_t>(std::max(n, 0l)));
    }
    CHECK(heard == "END\nEND\nNO too many calls, try again in a minute\n");
    for (const int s : many) net::close(s);
}

// A straight arm that bends at the elbow. Seen from afar it must still bend, and the detail levels have to know how
// far they are off.
// What the modeling tools do to a mesh, and that it stays one surface without holes.
void testShapes() {
    const auto whole = [](const PolyMesh& m, double volume, double slack = 1e-3) { return m.check().empty() && m.closed() && std::fabs(static_cast<double>(m.volume()) - volume) < slack; };
    PolyRecipe r;
    const PolyMesh box = make(r);  // Two meters each way.
    CHECK(whole(box, 8) && box.points.size() == 8 && box.faces.size() == 6);
    for (int k = 0; k < static_cast<int>(std::size(PolyRecipe::kKinds)); ++k) {
        PolyRecipe q;
        q.kind = k;
        const PolyMesh m = make(q);
        CHECK(m.check().empty() && (k == PolyRecipe::Plane ? m.faces.size() == 1 && m.normal(0).y == 1 : m.closed() && m.volume() > 0.5f));
        float low = 1e9f;
        for (const Vec3& p : m.points) low = std::min(low, p.y);
        CHECK(std::fabs(low) < 1e-6f);
    }
    const auto faceTo = [](const PolyMesh& m, const Vec3& way) {
        int best = 0;
        for (int f = 1; f < static_cast<int>(m.faces.size()); ++f) best = dot(m.normal(f), way) > dot(m.normal(best), way) + 1e-4f ? f : best;
        return best;
    };
    const auto pick = [](std::vector<int> faces) {
        PolySelection s;
        s.faces = std::move(faces);
        return s;
    };
    const int top = faceTo(box, {0, 1, 0}), right = faceTo(box, {1, 0, 0}), under = faceTo(box, {0, -1, 0});
    {
        PolyMesh m = box;
        PolySelection s = pick({top});
        CHECK(m.extrude(s, 1) && whole(m, 12) && m.faces.size() == 10 && s.faces.size() == 1 && near(m.center(s.faces[0]).y, 3));
        CHECK(m.inset(s, 0.5f, 0) && whole(m, 12) && m.faces.size() == 14 && near(m.area(s.faces[0]), 1));
        CHECK(m.extrude(s, -1) && whole(m, 11));
        CHECK(m.move(s, composeTransform({0, 1, 0}, {}, {1, 1, 1})) && whole(m, 12));
        // Two faces that meet: together they stay one piece, apart each goes its own way.
        PolyMesh both = box, apart = box;
        PolySelection a = pick({top, right}), b = a;
        CHECK(both.extrude(a, 1) && whole(both, 8 + 4 + 4 + 2) && apart.extrude(b, 1, true) && whole(apart, 16));
    }
    {
        // Sharp, and round with more and more steps: closer to the cylinder that fits in there.
        PolySelection s;
        s.mode = PolySelection::Edges;
        for (const auto& [e, f] : box.edges()) {
            if (std::find(f.begin(), f.end(), top) != f.end() && std::find(f.begin(), f.end(), right) != f.end()) s.edges.push_back(e);
        }
        CHECK(s.edges.size() == 1);
        PolyMesh m = box, round = box, all = box;
        PolySelection t = s;
        CHECK(m.bevel(t, 0.5f, 1) && whole(m, 8 - 0.125 * 2) && t.faces.size() == 1 && m.faces.size() == 7);
        t = s;
        CHECK(round.bevel(t, 0.5f, 8) && t.faces.size() == 8 && round.closed() && round.volume() > m.volume() && round.volume() < 8);
        t = pick({0, 1, 2, 3, 4, 5});
        CHECK(all.bevel(t, 0.25f, 4) && all.check().empty() && all.closed() && all.volume() < 8 && all.volume() > 7);
    }
    {
        PolyMesh m = box;
        PolySelection s;
        s.mode = PolySelection::Edges;
        for (const auto& [e, f] : box.edges()) {
            if (std::find(f.begin(), f.end(), top) == f.end() && std::find(f.begin(), f.end(), under) == f.end()) s.edges.assign(1, e);
        }
        CHECK(m.ring(s.edges[0]).size() == 4);
        CHECK(m.loopCut(s, 3, 0) && whole(m, 8) && m.faces.size() == 2 + 4 * 4 && s.edges.size() == 12);
        CHECK(m.loop(s.edges[0]).size() == 4);
        // And away again.
        CHECK(m.dissolve(s) && whole(m, 8) && m.faces.size() == 6 && m.points.size() == 8);
    }
    {
        PolyMesh m = box;
        PolySelection s = pick({top, under});
        CHECK(m.bridge(s, 2, 0) && m.check().empty() && m.closed() && s.faces.size() == 8);  // A tunnel as wide as the box.
        m = box;
        s = pick({top});
        CHECK(m.remove(s) && !m.closed() && s.empty());
        s.mode = PolySelection::Edges;
        for (const auto& [e, f] : m.edges()) {
            if (f.size() == 1) s.edges.push_back(e);
        }
        PolyMesh up = m;
        PolySelection t = s;
        CHECK(s.edges.size() == 4 && m.fill(s) && whole(m, 8) && s.faces.size() == 1);
        CHECK(up.extrude(t, 1) && t.edges.size() == 4 && near(up.points.back().y, 3, 0.01f));
        m = box;
        s = pick({top, right, under});
        CHECK(m.subdivide(s, 2) && whole(m, 8) && s.faces.size() == 48);
        CHECK(m.grow(s).faces.size() == m.faces.size() && !m.shrink(s).empty());
    }
    {
        PolyMesh m = box;
        PolySelection s;
        CHECK(m.cut(s, {0, 0.5f, 0}, {0, 1, 0}, 0, false) && whole(m, 8) && m.faces.size() == 10 && s.edges.size() == 4);
        m = box;
        CHECK(m.cut(s, {0, 0.5f, 0}, {0, 1, 0}, 1, false) && whole(m, 6) && s.faces.size() == 1 && m.normal(s.faces[0]).y < -0.99f);
        // A slice through a pipe is closed with a ring and not with a lid.
        PolyRecipe q;
        q.kind = PolyRecipe::Pipe;
        PolyMesh pipe = make(q);
        const double volume = pipe.volume();
        CHECK(pipe.cut(s, {0, 1, 0}, {0, 1, 0}, -1, false) && whole(pipe, volume / 2));
        m = box;
        CHECK(m.cut(s, {0, 0, 0}, {1, 0, 0}, 1, false) && whole(m, 4));
        m.mirror(0, true);
        CHECK(m.check().empty() && near(m.volume(), 8, 1e-3f));
        m = box;
        m.rounder(1);
        // By hand: corners go to 5/9 of their place, edges to 3/4, faces stay.
        float corner = 0, edge = 0;
        for (const Vec3& p : m.points) {
            const float x = std::fabs(p.x), y = std::fabs(p.y - 1), z = std::fabs(p.z);
            if (std::min({x, y, z}) > 0.01f) corner = std::max(corner, std::fabs(x - 5.0f / 9) + std::fabs(y - 5.0f / 9) + std::fabs(z - 5.0f / 9));
            else if (x + y + z > 1.2f) edge = std::max(edge, std::fabs(x + y + z - 1.5f));
        }
        CHECK(corner < 1e-5f && edge < 1e-5f && m.points.size() == 26);
        m.rounder(2);
        CHECK(m.check().empty() && m.closed() && m.faces.size() == 6 * 64);
    }
    {
        const auto at = [&](Vec3 p, Vec3 size = {1, 1, 1}) {
            PolyMesh m;
            m.append(box, composeTransform(p, {}, size));
            return m;
        };
        CHECK(whole(combine(box, at({1, 1, 1}), Combine::Add), 15));
        const PolyMesh less = combine(box, at({1, 1, 1}), Combine::Subtract);
        CHECK(whole(less, 7) && less.faces.size() == 9);  // The pieces are faces again.
        CHECK(whole(combine(box, at({1, 1, 1}), Combine::Intersect), 1));
        CHECK(whole(combine(box, box, Combine::Add), 8) && whole(combine(box, at({2, 0, 0}), Combine::Add), 16));
        CHECK(whole(combine(box, at({0, -1, 0}, {0.5f, 2, 0.5f}), Combine::Subtract), 6));
        std::string trouble;
        CHECK(combine(box, box, Combine::Subtract, &trouble).faces.empty() && !trouble.empty());
        PolyMesh open = box;
        open.faces.pop_back();
        CHECK(combine(box, open, Combine::Add, &trouble).faces.empty() && !trouble.empty());
        // Any place and turn. What both share, and what only one has, add up.
        std::mt19937 random(7);
        const auto some = [&](float reach) { return (static_cast<float>(random() % 20001) / 10000.0f - 1) * reach; };
        for (int i = 0; i < 40; ++i) {
            PolyRecipe q;
            const int kinds[] = {PolyRecipe::Box, PolyRecipe::Cylinder, PolyRecipe::Cone, PolyRecipe::Sphere, PolyRecipe::Pipe, PolyRecipe::Stairs, PolyRecipe::Arch};
            q.kind = kinds[i % 7];
            q.sides = 12;
            PolyMesh other;
            other.append(make(q), composeTransform({some(1.5f), some(1.5f), some(1.5f)}, fromEuler({some(90), some(180), some(90)}), {1, 1, 1}));
            const double a = box.volume(), b = other.volume(), shared = combine(box, other, Combine::Intersect).volume();
            CHECK(whole(combine(box, other, Combine::Add), a + b - shared, 3e-3));
            CHECK(whole(combine(box, other, Combine::Subtract), a - shared, 3e-3));
        }
    }
    {
        // Pictures keep their size, and stay where they are when something is cut off.
        CHECK(near(box.uvAt(top, 0).x - box.uvAt(top, 1).x, -2) || near(box.uvAt(top, 0).y - box.uvAt(top, 1).y, 2) || near(std::fabs(box.uvAt(top, 0).x - box.uvAt(top, 1).x) + std::fabs(box.uvAt(top, 0).y - box.uvAt(top, 1).y), 2));
        std::vector<SourceVertex> v;
        std::vector<std::uint32_t> idx;
        box.build(-1, v, idx);
        CHECK(v.size() == 24 && idx.size() == 36);
        std::vector<Vec3> p;
        std::vector<Vec2> uv;
        for (const SourceVertex& s : v) {
            p.push_back(s.position);
            uv.push_back(s.uv);
        }
        const PolyMesh again = PolyMesh::fromTriangles(p, uv, idx);
        CHECK(whole(again, 8) && again.faces.size() == 6 && again.faces[0].uv.size() == 4);
        PolyRecipe q;
        q.kind = PolyRecipe::Cylinder;
        std::vector<SourceVertex> round;
        make(q).build(-1, round, idx);
        bool smooth = false;
        for (const SourceVertex& s : round) smooth = smooth || (std::fabs(s.normal.y) < 0.01f && near(length(Vec3{s.position.x, 0, s.position.z} - s.normal), 0, 0.01f));
        CHECK(smooth);
    }

    // In a project: saved, read again, in a world with a material for each part, and solid.
    const fs::path root = fs::temp_directory_path() / "orange_shapes";
    fs::remove_all(root);
    fs::create_directories(root / "shapes");
    const std::string file = "shapes/box.shape";
    PolyMesh two = box;
    two.setSlot(pick({top}), 1);
    two.setSlot(pick({right}), 2);
    {
        AssetLibrary assets;
        assets.setRoot(root);
        CHECK(assets.shape(file) == nullptr);
        const int before = assets.mesh(file);
        CHECK(before == 0);
        CHECK(assets.putShape(file, two, {"builtin:grid", ""}) != nullptr && assets.mesh(file) > 0 && assets.saveShape(file));
    }
    World world;
    world.assets.setRoot(root);
    Scene& s = world.scene;
    const Entity e = s.create("Box");
    MeshRenderer& m = s.add<MeshRenderer>(e);
    m.mesh = file;
    m.material = "builtin:default";
    s.add<Collider>(e).shape = Collider::Mesh;
    const Entity ball = s.create("Ball");
    s.transform(ball).position = {0, 4, 0};
    s.add<RigidBody>(ball);
    s.add<Collider>(ball).shape = Collider::Sphere;
    world.frame(0);
    const auto parts = [&] { return s.transform(e).children; };
    CHECK(parts().size() == 2 && s.get<MeshRenderer>(parts()[0])->mesh == file + "#1" && s.get<MeshRenderer>(parts()[0])->material == "builtin:grid" && s.get<MeshRenderer>(parts()[1])->material == "builtin:default");
    const ShapeAsset* kept = world.assets.shape(file);
    CHECK(kept != nullptr && kept->mesh.save() == two.save() && world.assets.meshes()[static_cast<std::size_t>(world.assets.mesh(file))].lods[0].indexCount == 24);
    CHECK(world.assets.collision(file) != nullptr && s.save()["entities"].size() == 2);
    s.get<MeshRenderer>(e)->castShadows = false;
    s.pool<MeshRenderer>().touch(e);
    world.frame(0);
    CHECK(!s.get<MeshRenderer>(parts()[0])->castShadows);
    world.startPlay(1);
    for (int i = 0; i < 180; ++i) world.tick();
    CHECK(near(s.transform(ball).position.y, 2.5f, 0.02f));  // On the part with the other material.
    world.stopPlay();
    ShapeAsset* now = world.assets.shape(file);
    now->mesh = box;
    world.assets.shapeChanged(*now);
    world.frame(0);
    CHECK(parts().empty());
    world.assets.reloadShape(file);
    world.frame(0);
    CHECK(parts().size() == 2);
    world.assets.renameShapes([](const std::string& name) { return name == "builtin:grid" ? std::string("builtin:other") : name; });
    world.frame(0);
    CHECK(s.get<MeshRenderer>(parts()[0])->material == "builtin:other");
    s.remove<MeshRenderer>(e);
    world.frame(0);
    CHECK(parts().empty());

    // Files that somebody broke.
    const auto reads = [&](const Json& j) {
        ShapeAsset a;
        return a.load(j);
    };
    const Json good = now->save();
    CHECK(reads(good));
    const std::pair<const char*, Json> broken[] = {{"points", 3}, {"points", {{1, 2}}}, {"points", {{1, 2, "x"}}}, {"faces", {{{"points", {0, 1, 99}}}}}, {"faces", {{{"points", {0, 1}}}}}, {"faces", {{{"points", {0, 1, 1}}}}}, {"faces", {{{"points", {0, 1, -2}}}}}, {"faces", {7}}, {"materials", "x"}, {"materials", {4}}, {"smooth", "much"}, {"faces", {{{"points", {0, 1, 2}}, {"uv", {{1, 2}}}}}}};
    for (const auto& [key, value] : broken) {
        Json j = good;
        j[key] = value;
        CHECK(!reads(j));
    }
    fs::remove_all(root);
}

void testBendingLods() {
    std::vector<SourceVertex> v;
    std::vector<std::uint32_t> idx;
    constexpr int kRound = 48, kRings = 40;
    for (int r = 0; r <= kRings; ++r) {
        for (int k = 0; k < kRound; ++k) {
            const float a = static_cast<float>(k) / kRound * 6.2831853f;
            SourceVertex s{};
            const float y = 3.0f * static_cast<float>(r) / kRings;
            s.position = {0.3f * std::cos(a), y, 0.3f * std::sin(a)};
            s.normal = {std::cos(a), 0, std::sin(a)};
            const float up = std::clamp((y - 1.35f) / 0.3f, 0.0f, 1.0f);
            s.joints[1] = 1;
            s.weights[0] = 1 - up;
            s.weights[1] = up;
            v.push_back(s);
            if (r == kRings) continue;
            const auto at = [&](int ring, int around) { return static_cast<std::uint32_t>(ring * kRound + around % kRound); };
            idx.insert(idx.end(), {at(r, k), at(r + 1, k), at(r, k + 1), at(r, k + 1), at(r + 1, k), at(r + 1, k + 1)});
        }
    }
    const std::vector<Vec3> pivots{{0, 0, 0}, {0, 1.5f, 0}};
    const MeshAsset m = AssetLibrary::buildMesh("arm", v, idx, &pivots);
    CHECK(m.lods.size() >= 3 && m.skin.size() == m.vertices.size());
    // The upper half turned by a right angle around the elbow.
    const auto bent = [&](std::uint32_t i) {
        const Vec3 p = m.vertices[i].position;
        const Vec3 turned{p.x - (p.y - 1.5f), 1.5f + p.x, p.z};
        float up = 0;
        for (int k = 0; k < 4; ++k) up += m.skin[i].joints[k] == 1 ? static_cast<float>(m.skin[i].weights[k]) / 255.0f : 0.0f;
        return p * (1 - up) + turned * up;
    };
    for (const MeshLod& l : m.lods) {
        // The corner of the elbow: some surface has to be near it on every level that claims to be close.
        float nearest = 1e9f;
        for (std::uint32_t i = l.firstIndex; i < l.firstIndex + l.indexCount; i += 3) {
            const Vec3 a = bent(m.indices[i]), b = bent(m.indices[i + 1]), c = bent(m.indices[i + 2]);
            for (int s = 0; s <= 10; ++s) {
                for (int t = 0; s + t <= 10; ++t) {
                    const float u = static_cast<float>(s) / 10, w = static_cast<float>(t) / 10;
                    nearest = std::min(nearest, length(a * (1 - u - w) + b * u + c * w - Vec3{0.0f, 1.2f, 0.3f}));
                }
            }
        }
        CHECK(nearest < 0.08f + l.error * 2);
    }
    CHECK(m.lods[1].error < 0.03f);
    // Simplified without knowing of joints, the same shape would be thought to be perfect.
    const MeshAsset rigid = AssetLibrary::buildMesh("pipe", v, idx);
    CHECK(rigid.lods.size() >= 3 && rigid.lods.back().error < 0.01f);
}

// Writing in a menu, with a paste that is longer than what fits into one tick, and the same again from a recording.
void testTextField() {
    const TempFolder folder("field");
    folder.write("menu.lua", R"lua(
local M = {}
function M:gui()
  Text, self.done = UI.field(100, 100, 300, 40, "Address", Text, 60)
  Done = Done or self.done
end
return M)lua");
    World w;
    w.assets.setRoot(folder.path);
    w.scene.add<Script>(w.scene.create("Menu")).file = "menu.lua";
    Tape tape;
    tape.record(w, 1);
    const auto ticks = [&](int n) {
        for (int i = 0; i < n; ++i) w.tick();
    };
    const auto event = [&](Uint32 type, const char* text, SDL_Keycode key) {
        SDL_Event e{};
        e.type = type;
        if (type == SDL_TEXTINPUT) std::snprintf(e.text.text, sizeof e.text.text, "%s", text);
        else e.key.keysym.sym = key;
        w.input.handleEvent(e);
    };
    CHECK(!w.input.wantText);
    ticks(2);
    CHECK(w.input.wantText);
    event(SDL_TEXTINPUT, "host.example.org and quite", 0);
    event(SDL_TEXTINPUT, " some m\u00f6re \u20ac", 0);
    ticks(4);
    CHECK(w.scripts.evaluate("Text") == "host.example.org and quite some m\u00f6re \u20ac");
    event(SDL_KEYDOWN, "", SDLK_BACKSPACE);
    ticks(1);
    CHECK(w.scripts.evaluate("Text") == "host.example.org and quite some m\u00f6re ");
    event(SDL_TEXTINPUT, "0123456789012345678901234567890", 0);
    ticks(3);
    CHECK(w.scripts.evaluate("Text") == "host.example.org and quite some m\u00f6re 01234567890123456789012");
    CHECK(w.scripts.evaluate("Done") != "true");
    w.input.setKey(Input::scancode("Return"), true);
    ticks(1);
    CHECK(w.scripts.evaluate("Done") == "true" && w.scripts.errors() == 0);
    const std::string file = (folder.path / "menu.tape").string();
    CHECK(tape.save(file));
    tape.eject(w);
    w.stopPlay();
    World again;
    again.assets.setRoot(folder.path);
    Tape seen;
    CHECK(seen.load(file));
    seen.rewind(again);
    for (int i = 0; i < 11; ++i) again.tick();
    CHECK(again.scripts.evaluate("Text") == "host.example.org and quite some m\u00f6re 01234567890123456789012");
}

// A game that has just been started finds the same ground to walk on as one that ran in the editor before.
void testNavigationStart() {
    std::size_t spans[3] = {};
    for (int k = 0; k < 3; ++k) {
        World w;
        Scene& s = w.scene;
        const Entity floor = s.create("Floor");
        s.add<Collider>(floor).size = Vec3{40, 1, 40};
        s.transform(floor).position = Vec3{0, -0.5f, 0};
        s.add<NavArea>(s.create("Area")).size = Vec3{40, 10, 40};
        if (k > 0) {
            Scatter& rocks = s.add<Scatter>(s.create("Rocks"));
            rocks.thing = "builtin:rock";
            rocks.radius = 18;
            rocks.minScale = rocks.maxScale = 2;
        }
        s.updateTransforms();
        if (k == 2) w.frame(0.016f);
        w.startPlay();
        spans[k] = w.navigation.map.spanCount();
    }
    CHECK(spans[0] > 0 && spans[1] == spans[2] && spans[1] != spans[0]);
}

void testPaths() {
    PathCurve c;
    c.build({{0, 0, 0}, {10, 0, 0}, {20, 0, 0}}, false);
    CHECK(near(c.length(), 20, 0.001f) && near(c.at(5).x, 5, 0.001f) && near(c.at(-3).x, 0) && near(c.at(99).x, 20) && near(c.direction(20).x, 1));
    CHECK(near(c.nearest({7, 3, 1}), 7, 0.001f));
    // Through every point, in even steps, without a corner, also where points lie close together.
    const std::vector<Vec3> points{{0, 0, 0}, {10, 2, 0}, {10.5f, 2, 1}, {4, 0, 12}, {-8, 1, 6}};
    for (const bool closed : {false, true}) {
        c.build(points, closed);
        for (const Vec3& p : points) CHECK(length(c.at(c.nearest(p)) - p) < 0.01f);
        Vec3 last = c.at(0);
        Vec3 way = c.direction(0);
        for (float d = 0.1f; d < c.length(); d += 0.1f) {
            CHECK(near(length(c.at(d) - last), 0.1f, 0.01f) && dot(way, c.direction(d)) > 0.8f);
            last = c.at(d);
            way = c.direction(d);
        }
        CHECK(closed ? length(c.at(c.length() + 1) - c.at(1)) < 0.001f && length(c.at(-1) - c.at(c.length() - 1)) < 0.001f : length(c.at(c.length()) - points.back()) < 0.001f);
    }
    c.build({{1, 2, 3}}, true);
    CHECK(c.empty() && c.length() == 0 && c.at(4).y == 2 && c.nearest({}) == 0);
    c.build({{1, 2, 3}, {1, 2, 3}}, false);
    CHECK(c.empty());

    const TempFolder folder("paths");
    folder.write("ride.lua", R"(
local R = {}
function R:start() self.path = Scene.find("Track") self.long = Path.length(self.path) end
function R:update()
  self.d = (self.d or 0) + 0.1
  local at, way = Path.at(self.path, self.d)
  self.entity.position = at
  local d, place = Path.nearest(self.path, at)
  if (place - at):length() > 0.01 or d < 0 or d > self.long then error("nearest") end
end
return R)");
    World w;
    w.assets.setRoot(folder.path);
    Scene& s = w.scene;
    const Entity track = s.create("Track");
    s.transform(track).position = Vec3{5, 0, 0};
    s.transform(track).scale = Vec3{2, 2, 2};
    Path& p = s.add<Path>(track);
    p.closed = true;
    p.thing = "builtin:cube";
    p.spacing = 2;
    p.join = true;
    p.width = 3;
    p.onGround = false;
    for (const Vec3& at : {Vec3{0, 0, 0}, Vec3{10, 0, 0}, Vec3{10, 1, 10}, Vec3{0, 0, 10}}) s.transform(s.create("P", track)).position = at;
    const Entity rider = s.create("Rider");
    s.add<Script>(rider).file = "ride.lua";
    w.startPlay();
    const PathCurve* curve = w.paths.curve(track);
    CHECK(curve != nullptr && curve->length() > 80);
    if (curve == nullptr) return;
    const int count = static_cast<int>(w.paths.placed(track));
    CHECK(count == static_cast<int>(std::lround(curve->length() / 2)));
    CHECK(PathSystem::points(s, track).size() == 4 && s.saveSubtree(track)["entities"].size() == 5);  // Nothing that was made is saved.
    // Every piece reaches from one place to the next, in meters, whatever the scale of the path.
    int pieces = 0;
    int roads = 0;
    const float step = curve->length() / static_cast<float>(count);
    for (const Entity e : s.transform(track).children) {
        if (!s.info(e).transient) continue;
        if (s.info(e).name == "Road") {
            ++roads;
            const Mat4& m = s.transform(e).world;
            CHECK(near(length(transformDirection(m, Vec3{1, 0, 0})), 1, 0.001f) && s.get<Collider>(e) != nullptr);
            continue;
        }
        const Mat4& m = s.transform(e).world;
        const float d = static_cast<float>(pieces++) * step;
        CHECK(length(transformPoint(m, Vec3{0, 0, 0.5f * step / step}) - transformPoint(m, Vec3{0, 0, -0.5f})) > 0.4f * step);
        CHECK(length(translationOf(m) - (curve->at(d) + curve->at(d + step)) * 0.5f) < 0.01f);
    }
    CHECK(pieces == count && roads == static_cast<int>(std::ceil(std::ceil(curve->length()) / 48)));
    for (int i = 0; i < 1000; ++i) w.tick();
    CHECK(w.scripts.errors() == 0);
    // A ball rolls on the road.
    RayHit hit;
    const Vec3 middle = curve->at(30);
    CHECK(w.physics.raycast(middle + Vec3{0, 5, 0}, Vec3{0, -1, 0}, 10, hit) && std::fabs(hit.point.y - middle.y) < 1.1f);
    // Nothing grows on the road.
    CHECK(!w.paths.onRoad(middle.x, middle.z, 0));  // It does not lie on the ground yet.
    s.get<Path>(track)->onGround = true;
    const Entity bushes = s.create("Bushes");
    Scatter& scatter = s.add<Scatter>(bushes);
    scatter.thing = "builtin:rock";
    scatter.spacing = 1;
    scatter.coverage = 1;
    scatter.clumps = 0;
    scatter.solid = false;
    s.transform(bushes).position = middle;
    s.markDirty(bushes);
    for (int i = 0; i < 40; ++i) w.tick();
    CHECK(w.paths.onRoad(middle.x, middle.z, 0) && w.scatters.planted(bushes) > 1000);
    float closest = 100;
    for (const Entity e : s.transform(bushes).children) {
        const Vec3 at = translationOf(s.transform(e).world);
        const Vec3 on = w.paths.curve(track)->at(w.paths.curve(track)->nearest(at));
        closest = std::min(closest, std::hypot(at.x - on.x, at.z - on.z));
    }
    CHECK(closest > 1.5f && closest < 2.6f);
    s.destroy(bushes);
    // A moved point takes everything along, and without the component all of it is gone.
    const float before = curve->length();
    s.transform(PathSystem::points(s, track)[1]).position.x += 5;
    s.markDirty(PathSystem::points(s, track)[1]);
    for (int i = 0; i < 20; ++i) w.tick();
    CHECK(w.paths.curve(track)->length() > before + 5 && static_cast<int>(w.paths.placed(track)) > count);
    s.remove<Path>(track);
    w.tick();
    CHECK(s.transform(track).children.size() == 4 && w.paths.curve(track) == nullptr);
}

// Particles have no state, so everything about them follows from when and where they were born.
void testParticles() {
    World w;
    Scene& s = w.scene;
    const Entity e = s.create("Fire");
    ParticleEmitter& p = s.add<ParticleEmitter>(e);
    p.rate = 600;
    p.lifetime = 0.5f;
    p.lifetimeJitter = 0;
    p.speed = 4;
    p.speedJitter = 0;
    p.spread = 0;
    p.radius = 0;
    p.gravity = 10;
    p.drag = 0;
    std::vector<ParticleBirth> births;
    std::vector<ParticleLook> looks;
    bool ordered = false;
    const auto alive = [&](float lag) {
        std::vector<std::pair<Vec3, float>> out;
        w.particles.write(s, lag, births, looks, ordered);
        for (const ParticleBirth& b : births) {
            for (std::uint32_t i = 0; i < b.count; ++i) {
                Vec3 at;
                float aged = 0;
                if (ParticleSystem::place(b, i, at, aged)) out.emplace_back(at, aged * p.lifetime);
            }
        }
        return out;
    };
    for (int i = 0; i < 120; ++i) w.particles.update(s, World::kTick);
    const auto now = alive(0);
    CHECK(now.size() >= 295 && now.size() <= 305);
    for (const auto& [at, t] : now) CHECK(near(at.y, 4 * t - 5 * t * t, 1e-3f) && near(at.x, 0, 1e-4f));
    // Between two ticks they are in between, and nobody jumps.
    const auto before = alive(World::kTick * 0.5f);
    CHECK(before.size() >= 290 && before.size() <= now.size() + 5);

    // With drag the result is that of many small steps.
    s.get<ParticleEmitter>(e)->drag = 2;
    w.particles.clear();
    for (int i = 0; i < 40; ++i) w.particles.update(s, World::kTick);
    for (const auto& [at, t] : alive(0)) {
        float y = 0;
        float v = 4;
        constexpr int kSteps = 2000;
        for (int k = 0; k < kSteps; ++k) {
            const float h = t / kSteps;
            v += (-10 - 2 * v) * h;
            y += v * h;
        }
        CHECK(near(at.y, y, 0.01f));
    }

    // A fast emitter leaves an even trail and not a heap per tick.
    p.drag = p.gravity = p.speed = 0;
    w.particles.clear();
    for (int i = 0; i < 60; ++i) {
        s.transform(e).position.x += 1;
        s.markDirty(e);
        s.updateTransforms();
        w.particles.update(s, World::kTick);
    }
    std::vector<float> places;
    for (const auto& [at, t] : alive(0)) places.push_back(at.x);
    std::sort(places.begin(), places.end());
    float gap = 0;
    for (std::size_t i = 1; i < places.size(); ++i) gap = std::max(gap, places[i] - places[i - 1]);
    CHECK(places.size() > 280 && gap < 0.8f);

    // A burst comes once, a duration ends, and starting again gives the same sparks.
    p.rate = 0;
    p.burst = 5000;
    p.duration = 0.1f;
    const auto burst = [&] {
        w.particles.restart(e);
        for (int i = 0; i < 10; ++i) w.particles.update(s, World::kTick);
        return alive(0);
    };
    const auto first = burst();
    const auto again = burst();
    CHECK(first.size() == 5000 && w.particles.count() == 5000 && births.size() == 1);
    CHECK(std::equal(first.begin(), first.end(), again.begin(), again.end(), [](const auto& a, const auto& b) { return a.second == b.second && a.first.x == b.first.x; }));
    for (int i = 0; i < 40; ++i) w.particles.update(s, World::kTick);
    CHECK(w.particles.count() == 0 && alive(0).empty());
    // Never more than there is room for.
    p.burst = 1e9f;
    burst();
    CHECK(w.particles.count() == ParticleSystem::kMaxPerEmitter);

    // They bounce off boxes and off a mesh, and fall past the edge of a table.
    for (const bool mesh : {false, true}) {
        World v;
        Scene& t = v.scene;
        const auto box = [&](const Vec3& at, const Vec3& size) {
            const Entity b = t.create("Box");
            t.transform(b).position = at;
            t.transform(b).scale = size;
            t.add<MeshRenderer>(b).mesh = "builtin:cube";
            t.add<Collider>(b).shape = mesh ? Collider::Mesh : Collider::Box;
        };
        box({0, -0.5f, 0}, {40, 1, 40});
        box({0, 0.95f, 0}, {2, 0.1f, 2});  // A table.
        box({4, 2, 0}, {0.2f, 4, 20});     // A wall.
        const Entity fountain = t.create("Fountain");
        t.transform(fountain).position = {0, 1.5f, 0};
        ParticleEmitter& q = t.add<ParticleEmitter>(fountain);
        q.rate = 3000;
        q.lifetime = 3;
        q.speed = 5;
        q.spread = 60;
        q.gravity = 10;
        q.sizeStart = 0;
        q.collide = true;
        v.startPlay(1);
        for (int i = 0; i < 200; ++i) v.tick();
        v.particles.write(t, 0, births, looks, ordered);
        std::size_t all = 0, through = 0, onTable = 0, onFloor = 0, behind = 0, inside = 0;
        for (const ParticleBirth& b : births) {
            CHECK(b.surfaces % 32 >= 3 && b.surfaces % 32 <= ParticleSystem::kMaxSurfaces);
            for (std::uint32_t i = 0; i < b.count; ++i) {
                Vec3 at;
                float aged = 0;
                if (!ParticleSystem::place(b, i, at, aged, &looks)) continue;
                ++all;
                through += at.y < -0.01f;
                behind += at.x > 3.95f && at.y < 3.9f;
                inside += std::fabs(at.x) < 0.98f && std::fabs(at.z) < 0.98f && at.y > 0.91f && at.y < 0.98f;
                onTable += std::fabs(at.x) < 1 && std::fabs(at.z) < 1 && std::fabs(at.y - 1) < 0.01f;
                onFloor += std::fabs(at.y) < 0.01f;
            }
        }
        std::printf("bouncing off %s: %zu alive, %zu through the floor, %zu behind the wall, %zu in the table, %zu rest on it, %zu on the floor\n", mesh ? "meshes" : "boxes", all, through, behind, inside, onTable, onFloor);
        CHECK(all > 5000 && through * 200 <= all && behind * 200 <= all && inside * 200 <= all && onTable > 20 && onFloor > 500);
        v.stopPlay();
    }
}

// Materials made of nodes: what a program works out, what it leaves out, and what it refuses.
void testUnwrapping() {
    const auto cover = [](const PolyMesh& m) {
        // Painted into a picture: nothing lies on anything else, and how much of it is used.
        constexpr int kSide = 512;
        std::vector<int> owner(kSide * kSide, -1);
        int over = 0, used = 0;
        for (std::size_t f = 0; f < m.faces.size(); ++f) {
            CHECK(m.faces[f].uv.size() == m.faces[f].points.size());
            for (const Vec2& uv : m.faces[f].uv) CHECK(uv.x >= 0 && uv.x <= 1 && uv.y >= 0 && uv.y <= 1);
            const std::vector<int> t = m.triangles(static_cast<int>(f));
            for (std::size_t i = 0; i + 2 < t.size(); i += 3) {
                const Vec2 a = m.uvAt(static_cast<int>(f), t[i]), b = m.uvAt(static_cast<int>(f), t[i + 1]), c = m.uvAt(static_cast<int>(f), t[i + 2]);
                const float area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
                for (int y = static_cast<int>(std::min({a.y, b.y, c.y}) * kSide); y <= std::min(static_cast<int>(std::max({a.y, b.y, c.y}) * kSide), kSide - 1); ++y) {
                    for (int x = static_cast<int>(std::min({a.x, b.x, c.x}) * kSide); x <= std::min(static_cast<int>(std::max({a.x, b.x, c.x}) * kSide), kSide - 1); ++x) {
                        const Vec2 p{(static_cast<float>(x) + 0.5f) / kSide, (static_cast<float>(y) + 0.5f) / kSide};
                        const float u = ((c.x - b.x) * (p.y - b.y) - (c.y - b.y) * (p.x - b.x)) / area, v = ((a.x - c.x) * (p.y - c.y) - (a.y - c.y) * (p.x - c.x)) / area;
                        if (u < 0.001f || v < 0.001f || u + v > 0.999f) continue;
                        int& o = owner[static_cast<std::size_t>(y * kSide + x)];
                        if (o >= 0 && o != static_cast<int>(f)) ++over;
                        if (o < 0) ++used;
                        o = static_cast<int>(f);
                    }
                }
            }
        }
        CHECK(over < 20);
        return static_cast<float>(used) / (kSide * kSide);
    };
    // How much the sides of a face are longer in one direction than they are in the other, at worst and on average.
    const auto bent = [](const PolyMesh& m) {
        double sum = 0, all = 0;
        double size = 0, laid = 0;
        for (std::size_t f = 0; f < m.faces.size(); ++f) {
            const std::vector<int>& p = m.faces[f].points;
            for (std::size_t i = 0; i < p.size(); ++i) {
                const Vec2 a = m.faces[f].uv[i], b = m.faces[f].uv[(i + 1) % p.size()];
                size += length(m.points[static_cast<std::size_t>(p[(i + 1) % p.size()])] - m.points[static_cast<std::size_t>(p[i])]);
                laid += std::hypot(a.x - b.x, a.y - b.y);
            }
        }
        for (std::size_t f = 0; f < m.faces.size(); ++f) {
            const std::vector<int>& p = m.faces[f].points;
            for (std::size_t i = 0; i < p.size(); ++i) {
                const Vec2 a = m.faces[f].uv[i], b = m.faces[f].uv[(i + 1) % p.size()];
                const double l = length(m.points[static_cast<std::size_t>(p[(i + 1) % p.size()])] - m.points[static_cast<std::size_t>(p[i])]);
                sum += std::fabs(std::hypot(a.x - b.x, a.y - b.y) * size / laid - l);
                all += l;
            }
        }
        return sum / all;
    };
    PolyRecipe r;
    PolyMesh box = make(r);
    CHECK(box.unwrap() == 6);
    const float filled = cover(box);
    CHECK(filled > 0.6f && bent(box) < 1e-4);
    for (const int kind : {PolyRecipe::Cylinder, PolyRecipe::Sphere, PolyRecipe::Stairs, PolyRecipe::Arch, PolyRecipe::Room, PolyRecipe::Pipe, PolyRecipe::Cone}) {
        r.kind = kind;
        PolyMesh m = make(r);
        const int pieces = m.unwrap();
        const float part = cover(m);
        const double worse = bent(m);
        CHECK(pieces >= 2 && part > 0.35f && worse < 0.12);
        if (!(pieces >= 2 && part > 0.35f && worse < 0.12)) std::printf("  %s: %d pieces, %.0f%% used, %.1f%% bent\n", PolyRecipe::kKinds[kind], pieces, part * 100, worse * 100);
    }
    // Half of a pipe is flat without any distortion, as paper is.
    PolyMesh half;
    for (int i = 0; i <= 12; ++i) {
        const float a = static_cast<float>(i) / 12 * 2.0f;
        for (const float y : {0.0f, 1.5f}) half.points.push_back({std::sin(a), y, std::cos(a)});
    }
    for (int i = 0; i < 12; ++i) half.faces.push_back({.points = {i * 2, i * 2 + 2, i * 2 + 3, i * 2 + 1}});
    CHECK(half.unwrap(89) == 1 && bent(half) < 0.002 && cover(half) > 0.5f);
    // A seam cuts it.
    CHECK(half.unwrap(89, {PolyMesh::edge(12, 13)}) == 2);

    // Pieces can be found again, moved, and packed after that.
    PolyRecipe recipe;
    recipe.kind = PolyRecipe::Arch;
    PolyMesh arch = make(recipe);
    CHECK(arch.pieces().size() <= arch.faces.size());
    const int count = arch.unwrap(60);
    const auto groups = arch.pieces();
    CHECK(count > 2 && static_cast<int>(groups.size()) == count);
    const Vec2 grain = arch.grain(0);
    CHECK(grain.x > 0 && grain.y < grain.x * 1.02f);
    const Json packed = arch.save();
    CHECK(!arch.placePicture({}, {}, 0, {1, 1}, {}) && !arch.placePicture(groups[0], {}, 0, {0, 1}, {}));
    CHECK(arch.placePicture(groups[0], {0.5f, 0.5f}, 90, {2, 3}, {0.25f, 0}));
    const Vec2 pulled = arch.grain(groups[0][0]);
    CHECK(near(pulled.x, grain.x * 2, grain.x * 0.05f) && near(pulled.y, grain.x * 3, grain.x * 0.05f) && arch.pieces().size() == groups.size());
    CHECK(arch.placePicture(groups[0], {0.75f, 0.5f}, -90, {1, 1}, {}) && arch.placePicture(groups[0], {0.75f, 0.5f}, 0, {0.5f, 1.0f / 3}, {-0.25f, 0}));
    bool same = true;
    PolyMesh before;
    CHECK(before.load(packed));
    for (std::size_t f = 0; f < arch.faces.size(); ++f) {
        for (std::size_t c = 0; c < arch.faces[f].uv.size(); ++c) same = same && near(arch.faces[f].uv[c].x, before.faces[f].uv[c].x, 1e-4f) && near(arch.faces[f].uv[c].y, before.faces[f].uv[c].y, 1e-4f);
    }
    CHECK(same);
    for (std::size_t g = 0; g < groups.size(); ++g) CHECK(arch.placePicture(groups[g], {}, 0, {1 + static_cast<float>(g), 1 + static_cast<float>(g)}, {5, -3}));
    CHECK(arch.packPicture() == count && cover(arch) > 0.4f && arch.pieces().size() == groups.size());
    for (std::size_t f = 1; f < arch.faces.size(); ++f) CHECK(near(arch.grain(static_cast<int>(f)).x, arch.grain(0).x, arch.grain(0).x * 0.05f));
    // A shape whose pictures lie by size looks the same after its corners are fixed.
    PolyMesh plain = make(PolyRecipe{});
    plain.faces[1].angle = 30;
    plain.faces[1].repeat = {2, 1};
    const Vec2 corner = plain.uvAt(1, 2);
    plain.fixPicture({1});
    CHECK(near(plain.uvAt(1, 2).x, corner.x, 1e-5f) && near(plain.uvAt(1, 2).y, corner.y, 1e-5f) && plain.faces[1].uv.size() == 4 && plain.faces[0].uv.empty());
}

// Bones of shapes that are modeled here.
void testShapeBones() {
    const auto box = [](const Vec3& lo, const Vec3& hi, int finer) {
        PolyRecipe r;
        r.size = hi - lo;
        PolyMesh m = make(r);
        Vec3 was = m.points[0];
        for (const Vec3& p : m.points) was = minVec(was, p);
        for (Vec3& p : m.points) p += lo - was;
        PolySelection all;
        for (int f = 0; f < static_cast<int>(m.faces.size()); ++f) all.faces.push_back(f);
        CHECK(m.subdivide(all, finer));
        return m;
    };
    const auto sums = [](const PolyMesh& m) {
        return std::all_of(m.weights.begin(), m.weights.end(), [](const PolyWeights& w) { return near(w.share[0] + w.share[1] + w.share[2] + w.share[3], 1, 1e-4f); });
    };
    // A body with an arm that hangs next to it, closer to the bones of the body than to its own in places.
    PolyMesh body = combine(box({-0.2f, 0, -0.1f}, {0.2f, 1.6f, 0.1f}, 3), box({0.15f, 1.3f, -0.05f}, {0.4f, 1.4f, 0.05f}, 2), Combine::Add);
    body = combine(body, box({0.3f, 0.5f, -0.05f}, {0.4f, 1.35f, 0.05f}, 3), Combine::Add);
    CHECK(body.closed());
    ShapeBones bones;
    const int spine = bones.add("Spine", -1, {0, 0, 0}, {0, 1.5f, 0});
    const int shoulder = bones.add("Shoulder", spine, {0.1f, 1.35f, 0}, {0.35f, 1.35f, 0});
    const int arm = bones.add("Arm", shoulder, {0.35f, 1.35f, 0}, {0.35f, 0.52f, 0});
    CHECK(spine == 0 && arm == 2 && bones.add("None", 0, {1, 1, 1}, {1, 1, 1}) < 0);
    CHECK(bones.share(body) && body.weights.size() == body.points.size() && sums(body));
    for (std::size_t i = 0; i < body.points.size(); ++i) {
        const Vec3& p = body.points[i];
        if (p.x > 0.29f && p.y < 1.0f) CHECK(body.weights[i].of(arm) > 0.9f);
        if (p.x < 0.21f && p.y < 1.0f) CHECK(body.weights[i].of(spine) > 0.9f);  // Also where it faces the arm.
    }

    // Modeling goes on, and the shares come along.
    PolyMesh finer = body;
    PolySelection all;
    for (int f = 0; f < static_cast<int>(finer.faces.size()); ++f) all.faces.push_back(f);
    CHECK(finer.subdivide(all, 1));
    bones.carry(body, finer);
    CHECK(finer.weights.size() == finer.points.size() && finer.points.size() > body.points.size() * 2 && sums(finer));
    for (std::size_t i = 0; i < finer.points.size(); ++i) {
        if (finer.points[i].y < 0.9f) CHECK(finer.weights[i].of(finer.points[i].x > 0.25f ? arm : spine) > 0.85f);
    }

    // Names with a side, and the other half of everything.
    CHECK(ShapeBones::otherSide("LeftHand") == "RightHand" && ShapeBones::otherSide("hand.L") == "hand.R" && ShapeBones::otherSide("foot_r.001") == "foot_l.001");
    CHECK(ShapeBones::otherSide("Spine").empty() && ShapeBones::otherSide("Collar").empty() && ShapeBones::otherSide("a.b.L") == "a.b.R");
    ShapeBones two = bones;
    CHECK(two.mirror(0) == 2 && two.bones.size() == 5 && two.find("Arm.R") == 2 && two.bones[static_cast<std::size_t>(two.find("Arm.L"))].parent == two.find("Shoulder.L") && two.mirror(0) == 2 && two.bones.size() == 5);
    PolyMesh half = body, both;
    PolySelection picked;
    CHECK(half.cut(picked, {0, 0, 0}, {1, 0, 0}, 1, false));
    std::erase_if(half.faces, [&](const PolyFace& f) { return std::all_of(f.points.begin(), f.points.end(), [&](int p) { return std::fabs(half.points[static_cast<std::size_t>(p)].x) < 1e-5f; }); });
    two.carry(body, half);
    both = half;
    both.mirror(0, true);
    two.carry(half, both, 0);
    CHECK(both.closed() && sums(both));
    for (std::size_t i = 0; i < both.points.size(); ++i) {
        const Vec3& p = both.points[i];
        if (p.y < 0.9f && std::fabs(p.x) > 0.29f) CHECK(both.weights[i].of(two.find(p.x > 0 ? "Arm.R" : "Arm.L")) > 0.85f);
    }

    // A bone that goes leaves its skin to its parent, and one that is split shares it with the new ones.
    PolyMesh after = body;
    ShapeBones less = bones;
    CHECK(less.remove(shoulder, after) && less.bones.size() == 2 && less.find("Arm") == 1 && less.bones[1].parent == 0 && sums(after));
    after = body;
    ShapeBones more = bones;
    CHECK(more.split(arm, 3, after) && more.bones.size() == 5 && more.find("Arm3") == 4 && sums(after));
    for (std::size_t i = 0; i < after.points.size(); ++i) {
        if (after.points[i].x > 0.29f && after.points[i].y < 0.6f) CHECK(after.weights[i].of(4) > 0.7f);
    }
    CHECK(!more.setParent(2, 4, after) && more.setParent(4, 0, after) && more.bones[static_cast<std::size_t>(more.find("Arm3"))].parent == 0);
    more.moveEnd(more.find("Arm"), true, {0.5f, 1, 0});
    CHECK(near(more.bones[static_cast<std::size_t>(more.find("Arm2"))].from.x, 0.5f));  // They hang together.

    // Painting. What one bone gets the others lose.
    PolyMesh painted = body;
    std::size_t low = 0;
    for (std::size_t i = 0; i < painted.points.size(); ++i) if (painted.points[i].y < painted.points[low].y) low = i;
    CHECK(ShapeBones::paint(painted, static_cast<int>(low), arm, 1, 0.5f) && near(painted.weights[low].of(arm), 0.5f, 0.05f) && sums(painted));
    for (int k = 0; k < 40; ++k) ShapeBones::paint(painted, static_cast<int>(low), arm, 1, 0.5f);
    CHECK(painted.weights[low].of(arm) > 0.999f && !ShapeBones::paint(painted, static_cast<int>(low), arm, 0, 1));
    std::vector<std::vector<int>> beside(painted.points.size());
    for (const auto& [e, faces] : painted.edges()) {
        beside[static_cast<std::size_t>(e.first)].push_back(e.second);
        beside[static_cast<std::size_t>(e.second)].push_back(e.first);
    }
    ShapeBones::soften(painted, beside, {{static_cast<int>(low), 0.5f}});
    CHECK(near(painted.weights[low].of(arm), 0.5f, 0.05f) && sums(painted));

    // Clips go through their keys, never past them, and around the end without a jump.
    const Quat bent = axisAngle({1, 0, 0}, radians(60));
    ShapeBones::Clip& wave = bones.clips.emplace_back();
    wave.name = "Wave";
    wave.length = 2;
    bones.setKey(0, arm, 0, {});
    bones.setKey(0, arm, 1, {{}, bent, {1, 1, 1}});
    bones.setKey(0, arm, 0.5f, {{0, 0.1f, 0}, axisAngle({1, 0, 0}, radians(30)), {1, 1, 1}});
    CHECK(bones.clips[0].tracks.size() == 1 && bones.clips[0].tracks[0].keys.size() == 3 && near(bones.clips[0].tracks[0].keys[1].time, 0.5f));
    ShapeBones::Pose pose, next;
    bones.sample(0, 1, pose);
    CHECK(near(pose[static_cast<std::size_t>(arm)].rotation.x, bent.x));
    float most = 0, jump = 0;
    bones.sample(0, 0, pose);
    for (int i = 1; i <= 200; ++i) {
        bones.sample(0, static_cast<float>(i) * 0.01f, next);
        most = std::max(most, next[static_cast<std::size_t>(arm)].rotation.x);
        jump = std::max(jump, std::fabs(next[static_cast<std::size_t>(arm)].rotation.x - pose[static_cast<std::size_t>(arm)].rotation.x));
        pose = next;
    }
    CHECK(most <= bent.x + 1e-4f && jump < 0.02f && near(pose[static_cast<std::size_t>(arm)].rotation.x, 0, 1e-3f));
    CHECK(bones.moveKeys(0, 0.5f, 0.75f, {}) && !bones.moveKeys(0, 0.5f, 0.8f, {}) && bones.removeKeys(0, 0.75f, {arm}) && !bones.removeKeys(0, 0.75f, {}));

    // Pulling a hand: what is above it bends, and it keeps its direction.
    ShapeBones man = ShapeBones::human({-0.4f, 0, -0.15f}, {0.4f, 1.8f, 0.15f});
    const int hand = man.find("LeftHand"), foot = man.find("RightFoot");
    std::vector<Mat4> nodes;
    pose.assign(man.bones.size(), {});
    man.place(pose, nodes);
    for (std::size_t i = 0; i < nodes.size(); ++i) CHECK(length(translationOf(nodes[i]) - man.bones[i].from) < 1e-4f);
    const Vec3 was = transformDirection(nodes[static_cast<std::size_t>(hand)], {0, 1, 0});
    man.reach(pose, hand, {-0.3f, 1.3f, -0.35f}, 2);
    man.place(pose, nodes);
    CHECK(length(translationOf(nodes[static_cast<std::size_t>(hand)]) - Vec3{-0.3f, 1.3f, -0.35f}) < 0.01f);
    CHECK(length(transformDirection(nodes[static_cast<std::size_t>(hand)], {0, 1, 0}) - was) < 1e-3f);
    CHECK(length(translationOf(nodes[static_cast<std::size_t>(foot)]) - man.bones[static_cast<std::size_t>(foot)].from) < 1e-4f);
    // The same in a mirror.
    man.place(man.mirrored(pose), nodes);
    CHECK(length(translationOf(nodes[static_cast<std::size_t>(man.find("RightHand"))]) - Vec3{0.3f, 1.3f, -0.35f}) < 0.01f);

    // In a file, and as a rig for everything else.
    const TempFolder folder("bones");
    ShapeAsset shape;
    shape.mesh = body;
    shape.bones = bones;
    CHECK(shape.write(folder.path / "arm.shape"));
    ShapeAsset back;
    CHECK(back.read(folder.path / "arm.shape") && back.bones.sameAs(bones) && back.mesh.weights == body.weights);
    Json broken = shape.save();
    broken["bones"][0]["parent"] = 2;
    CHECK(!back.load(broken) && back.bones.sameAs(bones));
    broken = shape.save();
    broken["clips"][0]["tracks"][0]["keys"][0]["time"] = 9;
    CHECK(!back.load(broken));
    broken = shape.save();
    broken["weights"][0] = Json::array({900, 1.0});  // A bone that is not there.
    CHECK(back.load(broken) && near(back.mesh.weights[0].share[0], 0));

    // Damaged files are refused, or something that can be drawn and played comes out.
    {
        ShapeAsset small;
        small.mesh = box({0, 0, 0}, {1, 1, 1}, 1);
        small.bones.add("A", -1, {0.5f, 0, 0.5f}, {0.5f, 0.5f, 0.5f});
        small.bones.add("B", 0, {0.5f, 0.5f, 0.5f}, {0.5f, 1, 0.5f});
        small.bones.clips.push_back({"Nod", 0.5f, true, true, {}});
        small.bones.setKey(0, 1, 0, {});
        small.bones.setKey(0, 1, 0.25f, {{}, bent, {1, 1, 1}});
        CHECK(small.bones.share(small.mesh));
        const std::string text = small.save().dump();
        AssetLibrary assets;
        std::mt19937 random(7);
        int taken = 0;
        for (int round = 0; round < 1500; ++round) {
            std::string t = text;
            for (int k = 0; k < 1 + round % 3; ++k) t[random() % t.size()] = "0123456789-.,[]{}e"[random() % 18];
            ShapeAsset s;
            if (!s.load(Json::parse(t, nullptr, false))) continue;
            ++taken;
            if (taken % 4 != 0) continue;
            assets.putShape("damaged.shape", s.mesh, s.materials, s.bones);
            if (const Rig* r = assets.rig("damaged.shape")) r->pose(0, 0.3f, -1, 0, 1, nodes);
        }
        CHECK(taken > 100 && taken < 1500);
    }

    World w;
    w.assets.setRoot(folder.path);
    const Entity e = w.scene.create("Arm");
    w.scene.add<MeshRenderer>(e).mesh = "arm.shape";
    Animator& a = w.scene.add<Animator>(e);
    a.rig = "arm.shape";
    a.clip = "Wave";
    const Rig* rig = w.assets.rig("arm.shape");
    CHECK(rig != nullptr && rig->nodes.size() == 3 && rig->joints.size() == 3 && rig->findClip("Wave") == 0);
    const MeshAsset& mesh = w.assets.meshes()[static_cast<std::size_t>(w.assets.mesh("arm.shape"))];
    CHECK(mesh.skin.size() == mesh.vertices.size() && mesh.radius > 0.8f);
    w.startPlay();
    for (int i = 0; i < 60; ++i) w.tick();
    Mat4 end;
    CHECK(w.animation.boneTransform(w.scene, w.assets, e, "Arm", end));
    bones.sample(0, 1, pose);
    bones.place(pose, nodes);
    CHECK(length(transformDirection(end, {0, 1, 0}) - transformDirection(nodes[static_cast<std::size_t>(arm)], {0, 1, 0})) < 0.06f);
    w.animation.buildPalettes(w.scene, w.assets, {}, 0);
    CHECK(w.animation.paletteFor(w.scene, e) > 0);
    w.stopPlay();
    // Without bones it is stiff again.
    ShapeAsset* there = w.assets.shape("arm.shape");
    const std::uint64_t version = rig->version;
    there->bones = {};
    there->mesh.weights.clear();
    w.assets.shapeChanged(*there);
    CHECK(w.assets.rig("arm.shape") == nullptr && rig->version > version && w.assets.meshes()[static_cast<std::size_t>(w.assets.mesh("arm.shape"))].skin.empty());

    // Something large in reasonable time.
    PolyMesh large = box({-0.3f, 0, -0.15f}, {0.3f, 1.8f, 0.15f}, 6);
    man = ShapeBones::human({-0.3f, 0, -0.15f}, {0.3f, 1.8f, 0.15f});
    const auto begin = std::chrono::steady_clock::now();
    CHECK(man.share(large) && sums(large));
    std::printf("  %zu points and %zu bones: %.0f ms\n", large.points.size(), man.bones.size(), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count());
}

// Scripts made of nodes.
struct Flow {
    ScriptGraph g;
    int add(const char* kind, std::initializer_list<std::pair<const char*, Json>> values = {}) {
        const int id = g.add(kind, {});
        CHECK(id != 0);
        ScriptGraph::Node* n = g.find(id);
        for (const auto& [name, value] : values) {
            bool found = false;
            for (std::size_t i = 0; i < n->values.size(); ++i) {
                if (n->kind->in[i].name != std::string(name)) continue;
                n->values[i] = value;
                found = true;
            }
            CHECK(found);
        }
        return id;
    }
    void wire(int from, int output, int to, int input) { CHECK(g.connect(from, output, to, input)); }
};

void testFlow() {
    // Every kind of node turns into Lua that can be read, whatever is connected or not.
    const TempFolder folder("flow");
    for (const FlowKind& k : flowKinds()) {
        CHECK(flowKind(k.name) == &k);
        Flow f;
        f.g.variables.push_back({"points", FlowPin::Number, 2});
        const int id = f.add(k.name);
        for (std::size_t i = 0; i < k.in.size(); ++i) if (k.in[i].hint == FlowPin::Variable) f.g.find(id)->values[i] = "points";
        if (k.role == FlowKind::Value) {
            const int start = f.add("start"), print = f.add("save");
            f.wire(start, 0, print, 0);
            f.wire(id, 0, print, 2);
        } else if (k.role != FlowKind::Event && k.role != FlowKind::Remark) {
            f.wire(f.add("start"), 0, id, 0);
        }
        folder.write("one.flow", f.g.save().dump());
        for (const bool marks : {false, true}) {
            const FlowCode code = compileFlow(f.g, marks);
            CHECK(code.trouble.empty() && static_cast<std::size_t>(std::count(code.lua.begin(), code.lua.end(), '\n')) == code.nodes.size());
        }
        const Json p = ScriptEngine::readProperties(folder.path / "one.flow");
        CHECK(p.value("points", 0) == 2);  // Lua took it.
        if (p.empty()) std::printf("  %s\n%s\n", k.name, compileFlow(f.g).lua.c_str());
    }

    Flow f;
    f.g.variables = {{"speed", FlowPin::Number, 3}, {"total", FlowPin::Number, 0, false}, {"label", FlowPin::Text, "a \"quoted\"\nline"}, {"home", FlowPin::Vector, Json::array({1, 2, 3})}, {"friend", FlowPin::Thing}};
    // At the start: three times, with a wait each time, count up. Then the sum goes into the height.
    const int start = f.add("start"), repeat = f.add("repeat", {{"Times", 3}}), wait = f.add("wait", {{"Seconds", 0.1}}), change = f.add("change", {{"Variable", "total"}});
    const int get = f.add("get", {{"Variable", "total"}}), vector = f.add("vector"), place = f.add("place"), home = f.add("get", {{"Variable", "home"}}), add = f.add("add");
    f.wire(start, 0, repeat, 0);
    f.wire(repeat, 0, wait, 0);
    f.wire(wait, 0, change, 0);
    f.wire(repeat, 2, change, 2);
    f.wire(repeat, 1, place, 0);
    f.wire(get, 0, vector, 1);
    f.wire(vector, 0, add, 0);
    f.wire(home, 0, add, 1);
    f.wire(add, 0, place, 2);
    CHECK(f.g.type(add, 0, true) == FlowPin::Vector && f.g.type(get, 0, true) == FlowPin::Number);
    CHECK(!f.g.connect(add, 0, add, 0) && !f.g.connect(start, 0, place, 2) && !f.g.connect(add, 0, f.add("and"), 0));
    // What two events lead to, and a value that one of them leaves behind.
    const int opened = f.add("event", {{"Name", "open"}}), every = f.add("every", {{"Seconds", 0.5}}), set = f.add("set", {{"Variable", "speed"}}), more = f.add("change", {{"Variable", "speed"}, {"Amount", 10}});
    f.wire(opened, 0, set, 0);
    f.wire(opened, 1, set, 2);
    f.wire(set, 0, more, 0);
    const int again = f.add("change", {{"Variable", "total"}, {"Amount", 100}}), often = f.add("once");
    f.wire(every, 0, often, 0);
    f.wire(often, 0, again, 0);
    f.wire(again, 0, more, 0);
    CHECK(compileFlow(f.g).trouble.empty());
    const Json saved = f.g.save();
    ScriptGraph read;
    CHECK(read.load(saved) && read.save() == saved && read.nodes.size() == f.g.nodes.size() && compileFlow(read).lua == compileFlow(f.g).lua);
    folder.write("thing.flow", saved.dump());
    folder.write("caller.lua", "return { update = function(self) if Time.now() > 0.9 and not self.done then self.done = true Scene.find('A'):script():open(7) end end }");
    for (const bool watched : {false, true}) {
        World w;
        w.assets.setRoot(folder.path);
        const Entity a = w.scene.create("A");
        w.scene.add<Script>(a).file = "thing.flow";
        w.scene.add<Script>(w.scene.create("B")).file = "caller.lua";
        if (watched) w.scripts.watch("thing.flow");
        w.startPlay();
        for (int i = 0; i < 12; ++i) w.tick();
        CHECK(w.scene.transform(a).position.y == 0);  // Still waiting.
        for (int i = 0; i < 12; ++i) w.tick();
        CHECK(near(w.scene.transform(a).position.y, 8, 1e-4f) && near(w.scene.transform(a).position.x, 1, 1e-4f));
        CHECK(w.scripts.evaluate("Scene.find('A'):script().speed") == "3");
        for (int i = 0; i < 16; ++i) w.tick();
        CHECK(w.scripts.evaluate("Scene.find('A'):script().speed") == "13" && w.scripts.evaluate("Scene.find('A'):script().total") == "106");
        for (int i = 0; i < 30; ++i) w.tick();
        CHECK(w.scripts.evaluate("Scene.find('A'):script().speed") == "17" && w.scripts.errors() == 0);
        CHECK(w.scripts.evaluate("Scene.find('A') == Scene.find('A') and Scene.find('A') ~= Scene.find('B')") == "true");
        CHECK(w.scripts.watchedNodes().empty() != watched);
        if (watched) CHECK(w.scripts.watchedNodes().at(change).times == 3 && w.scripts.watchedNodes().at(add).values.at(0) == "(1.000, 8.000, 3.000)" && w.scripts.watchedNodes().count(often) == 1);
        // Looking at it does not start it again.
        w.scripts.watch(watched ? "" : "thing.flow");
        CHECK(w.scripts.reloadChanged() == 0);
        w.tick();
        CHECK(w.scripts.evaluate("Scene.find('A'):script().speed") == "17" && w.scripts.errors() == 0);
    }

    // What goes wrong names the node.
    Flow bad;
    const int tick = bad.add("update"), find = bad.add("find", {{"Name", "Nobody"}}), push = bad.add("push");
    bad.wire(tick, 0, push, 0);
    bad.wire(find, 0, push, 1);
    folder.write("bad.flow", bad.g.save().dump());
    {
        World w;
        w.assets.setRoot(folder.path);
        w.scene.add<Script>(w.scene.create("A")).file = "bad.flow";
        w.startPlay();
        w.tick();
        CHECK(w.scripts.errors() == 1 && w.scripts.flowTrouble("bad.flow") != nullptr && w.scripts.flowTrouble("bad.flow")->first == push);
    }
    Flow lost;
    lost.add("set", {{"Variable", "nothing"}});
    CHECK(!compileFlow(lost.g).trouble.empty() && compileFlow(lost.g).troubleNode == 1);
    // Round in a circle with a wait goes on for ever, and one without is stopped.
    for (const bool waits : {true, false}) {
        Flow round;
        round.g.variables = {{"turns", FlowPin::Number, 0}};
        const int begin = round.add("start"), count = round.add("change", {{"Variable", "turns"}}), pause = round.add(waits ? "wait" : "sequence");
        round.wire(begin, 0, count, 0);
        round.wire(count, 0, pause, 0);
        round.wire(pause, 0, count, 0);
        if (waits) round.g.find(pause)->values[1] = 0;
        folder.write("round.flow", round.g.save().dump());
        World w;
        w.assets.setRoot(folder.path);
        w.scene.add<Script>(w.scene.create("A")).file = "round.flow";
        w.startPlay();
        for (int i = 0; i < 300; ++i) w.tick();
        CHECK(w.scripts.errors() == (waits ? 0 : 1));
        if (waits) CHECK(w.scripts.evaluate("Scene.find('A'):script().turns") == "300");
    }
    // Nonsense in files is left out, and large graphs do not take long.
    std::mt19937 random(5);
    for (int round = 0; round < 300; ++round) {
        Json j = saved;
        for (int k = 0; k < 3; ++k) {
            Json& list = j[random() % 2 == 0 ? "nodes" : "links"];
            Json& one = list[random() % list.size()];
            if (one.is_array()) one[random() % 4] = random() % 2 == 0 ? Json(static_cast<int>(random() % 30)) : Json("Value");
            else one[random() % 2 == 0 ? "kind" : "id"] = random() % 2 == 0 ? Json(flowKinds()[random() % flowKinds().size()].name) : Json(static_cast<int>(random() % 20));
        }
        ScriptGraph g;
        g.load(j);
        compileFlow(g, true);
        ScriptGraph h;
        CHECK(h.load(g.save()));
    }
    Flow large;
    int before = large.add("number");
    for (int i = 0; i < 700; ++i) {
        const int next = large.add("add");
        large.wire(before, 0, next, 0);
        large.wire(before, 0, next, 1);
        before = next;
    }
    ScriptGraph copy;
    CHECK(copy.load(large.g.save()) && copy.links.size() == 1400);
}

void testSculpting() {
    const auto equal = [](const Vec3& x, const Vec3& y) { return lengthSquared(x - y) == 0; };
    const auto allEqual = [&](const std::vector<Vec3>& x, const std::vector<Vec3>& y) { return std::equal(x.begin(), x.end(), y.begin(), y.end(), equal); };
    PolyRecipe r;
    r.kind = PolyRecipe::Box;
    PolyMesh m = make(r);
    for (Vec3& p : m.points) p.y -= 1;  // Around the origin.
    PolySelection all;
    for (int k = 0; k < 5; ++k) {
        all.clear();
        for (std::size_t f = 0; f < m.faces.size(); ++f) all.faces.push_back(static_cast<int>(f));
        m.subdivide(all, 1);
    }
    const PolyMesh box = m;
    Sculptor sculptor;
    sculptor.reset(m);
    float distance = 100;
    const int top = sculptor.ray(m, {0.01f, 5, 0.01f}, {0, -1, 0}, distance);
    CHECK(top >= 0 && near(distance, 4, 1e-4f) && m.normal(top).y > 0.99f);
    distance = 3;
    CHECK(sculptor.ray(m, {0.01f, 5, 0.01f}, {0, -1, 0}, distance) < 0);

    SculptBrush b;
    b.radius = 0.5f;
    b.strength = 1;
    const auto volume = m.volume();
    for (int i = 0; i < 20; ++i) CHECK(sculptor.dab(m, b, {0, 1, 0}, top, 1 / 60.0f));
    CHECK(m.volume() > volume + 0.01f && m.check().empty() && m.closed());
    for (std::size_t i = 0; i < m.points.size(); ++i) {
        const Vec3 d = m.points[i] - box.points[i];
        if (std::hypot(box.points[i].x, box.points[i].z) >= 0.5f || box.points[i].y < 0.99f) CHECK(lengthSquared(d) == 0);
        else CHECK(d.y >= 0 && std::fabs(d.x) < 0.02f);
    }
    // What moved can be put back.
    const auto moved = sculptor.moved(m);
    CHECK(!moved.empty() && moved.size() < 300);
    PolyMesh back = m;
    for (const auto& [p, was] : moved) back.points[static_cast<std::size_t>(p)] = was;
    CHECK(allEqual(back.points, box.points));

    // Smoothing takes the bump away again, and lowering makes a dent.
    const float bump = m.volume();
    b.mode = SculptBrush::Smooth;
    for (int i = 0; i < 60; ++i) sculptor.dab(m, b, {0, 1, 0}, top, 1 / 60.0f);
    CHECK(m.volume() < bump);
    b.mode = SculptBrush::Raise;
    b.lower = true;
    PolyMesh dent = box;
    sculptor.reset(dent);
    for (int i = 0; i < 20; ++i) sculptor.dab(dent, b, {0, 1, 0}, top, 1 / 60.0f);
    CHECK(dent.volume() < volume - 0.01f);

    // A wall thinner than the brush: only the side that was touched moves.
    PolyMesh wall = box;
    for (Vec3& p : wall.points) p.y *= 0.05f;
    sculptor.reset(wall);
    b.lower = false;
    distance = 100;
    const int face = sculptor.ray(wall, {0.01f, 5, 0.01f}, {0, -1, 0}, distance);
    const PolyMesh thin = wall;
    for (int i = 0; i < 10; ++i) sculptor.dab(wall, b, {0, 0.05f, 0}, face, 1 / 60.0f);
    for (std::size_t i = 0; i < wall.points.size(); ++i) {
        if (thin.points[i].y < 0) CHECK(equal(wall.points[i], thin.points[i]));
    }

    // Both sides alike.
    PolyMesh twin = box;
    sculptor.reset(twin);
    b.mirror = true;
    b.radius = 0.3f;
    distance = 100;
    const int right = sculptor.ray(twin, {0.51f, 5, 0.02f}, {0, -1, 0}, distance);
    for (int i = 0; i < 10; ++i) sculptor.dab(twin, b, {0.5f, 1, 0}, right, 1 / 60.0f);
    const auto height = [&](float x) {
        float d = 100;
        return sculptor.ray(twin, {x, 5, 0.013f}, {0, -1, 0}, d) >= 0 ? 5 - d : 0;
    };
    CHECK(height(0.47f) > 1.01f && near(height(0.47f), height(-0.47f), 0.002f) && near(height(0.013f), 1, 1e-4f));

    // Grab follows the mouse back and forth without leaving anything behind.
    PolyMesh pulled = box;
    sculptor.reset(pulled);
    b = {};
    b.mode = SculptBrush::Grab;
    sculptor.grab(pulled, b, {0, 1, 0}, top, {0, 1, 0});
    CHECK(pulled.volume() > volume + 0.05f);
    sculptor.grab(pulled, b, {0, 1, 0}, top, {});
    CHECK(allEqual(pulled.points, box.points));

    // The quick picture is the one that PolyMesh makes, before and after touching it.
    PolyMesh quick = box;
    quick.smooth = 180;
    for (std::size_t f = 0; f < quick.faces.size(); ++f) quick.faces[f].slot = quick.center(static_cast<int>(f)).x > 0 ? 1 : 0;
    sculptor.reset(quick);
    std::vector<MeshAsset> meshes;
    sculptor.build(quick, meshes);
    CHECK(meshes.size() == 2);
    b = {};
    b.strength = 1;
    const auto alike = [&](const PackedVertex& x, const PackedVertex& y) {
        return equal(x.position, y.position) && std::abs(x.normal[0] - y.normal[0]) < 40 && std::abs(x.normal[1] - y.normal[1]) < 40 && x.uv[0] == y.uv[0] && x.uv[1] == y.uv[1];
    };
    for (std::size_t k = 0; k < meshes.size(); ++k) {
        std::vector<SourceVertex> v;
        std::vector<std::uint32_t> idx;
        quick.build(static_cast<int>(k), v, idx);
        CHECK(idx.size() == meshes[k].indices.size());
        for (std::size_t i = 0; i < std::min(idx.size(), meshes[k].indices.size()); ++i) CHECK(alike(AssetLibrary::pack(v[idx[i]]), meshes[k].vertices[meshes[k].indices[i]]));
    }
    std::vector<MeshAsset*> shown{&meshes[0], &meshes[1]};
    for (int i = 0; i < 5; ++i) {
        CHECK(sculptor.dab(quick, b, {0, 1, 0}, top, 1 / 60.0f));
        const std::vector<bool> changed = sculptor.refresh(quick, shown);
        CHECK(changed[0] && changed[1]);
    }
    Sculptor other;
    other.reset(quick);
    std::vector<MeshAsset> afresh;
    other.build(quick, afresh);
    for (std::size_t k = 0; k < meshes.size(); ++k) {
        CHECK(afresh[k].vertices.size() == meshes[k].vertices.size());
        for (std::size_t i = 0; i < std::min(afresh[k].vertices.size(), meshes[k].vertices.size()); ++i) CHECK(alike(afresh[k].vertices[i], meshes[k].vertices[i]));
    }
}

void testMaterialGraph() {
    for (const NodeKind& k : nodeKinds()) CHECK(nodeKind(k.name) == &k);
    MaterialGraph graph;
    const int end = graph.add("surface", {400, 0});
    const auto color = [&](const MaterialProgram& p, GraphPoint at = {}) { return p.run(at, {}).color; };

    // Nothing but numbers: no steps at all.
    const int mix = graph.add("mix", {});
    graph.find(mix)->values[0] = {1, 0, 0, 0};
    graph.find(mix)->values[1] = {0, 0, 1, 0};
    graph.find(mix)->values[2] = {0.25f, 0, 0, 0};
    CHECK(graph.connect(mix, 0, end, 0));
    MaterialProgram p = compileGraph(graph);
    CHECK(p.trouble.empty() && p.steps == 0 && near(p.rest.color.x, 0.75f, 1e-5f) && near(p.rest.color.z, 0.25f, 1e-5f));

    // The same pattern twice is worked out once.
    const int noise = graph.add("noise", {});
    CHECK(graph.connect(noise, 0, mix, 2) && graph.connect(noise, 0, end, 2));
    p = compileGraph(graph);
    const int once = p.steps;
    const int again = graph.add("noise", {});
    CHECK(graph.connect(again, 0, end, 2) && compileGraph(graph).steps == once);
    float low = 1, high = 0;
    for (int i = 0; i < 2000; ++i) {
        GraphPoint at;
        at.place = {static_cast<float>(i) * 0.37f, static_cast<float>(i % 7), static_cast<float>(i % 13) * -0.7f};
        const GraphSurface s = p.run(at, {});
        CHECK(near(s.color.z, s.roughness, 1e-5f) && near(s.color.x, 1 - s.roughness, 1e-5f));
        low = std::min(low, s.roughness);
        high = std::max(high, s.roughness);
    }
    CHECK(low >= 0 && low < 0.25f && high <= 1 && high > 0.75f);

    // No circles, and one link into each input.
    const int a = graph.add("add", {}), b = graph.add("add", {});
    CHECK(graph.connect(a, 0, b, 0) && !graph.connect(b, 0, a, 0) && !graph.connect(a, 0, a, 1) && !graph.connect(a, 3, b, 0) && !graph.connect(a, 0, b, 9));
    CHECK(graph.connect(noise, 0, b, 0) && graph.into(b, 0)->from == noise);

    // Saved and read again it is the same.
    const Json saved = graph.save();
    MaterialGraph copy;
    std::string trouble;
    CHECK(copy.load(saved, &trouble) && copy.save() == saved && compileGraph(copy).words == compileGraph(graph).words);
    graph.remove(noise);
    CHECK(graph.find(noise) == nullptr && graph.into(b, 0) == nullptr);

    // Bricks: a gap is as wide across as along.
    MaterialGraph wall;
    const int out = wall.add("surface", {});
    const int bricks = wall.add("bricks", {});
    wall.find(bricks)->values[1] = {2, 4, 0, 0};
    wall.connect(bricks, 0, out, 0);
    p = compileGraph(wall);
    const auto brick = [&](float u, float v) {
        GraphPoint at;
        at.uv = {u, v};
        return color(p, at).x;
    };
    CHECK(brick(0.25f, 0.125f) == 1 && brick(0.001f, 0.125f) == 0 && brick(0.25f, 0.001f) == 0 && brick(0.001f, 0.375f) == 1 && brick(0.251f, 0.375f) == 0);
    CHECK(brick(0.02f, 0.125f) == 1 && brick(0.25f, 0.02f) == 1 && brick(0.008f, 0.125f) == 0 && brick(0.25f, 0.008f) == 0);

    // Alpha has a program of its own, with only what it needs. Up to four pictures.
    MaterialGraph holes;
    const int surface = holes.add("surface", {});
    const int cells = holes.add("cells", {});
    holes.connect(cells, 0, surface, 4);
    int last = holes.add("picture", {});
    holes.find(last)->picture = "p0.png";
    for (int i = 1; i < 4; ++i) {
        const int next = holes.add("picture", {});
        holes.find(next)->picture = "p" + std::to_string(i) + ".png";
        const int times = holes.add("multiply", {});
        holes.connect(last, 0, times, 0);
        holes.connect(next, 0, times, 1);
        last = times;
    }
    holes.connect(last, 0, surface, 0);
    p = compileGraph(holes);
    CHECK(p.trouble.empty() && p.pictures.size() == 4 && p.colorPicture == 0 && !p.alpha.empty() && p.alpha.size() < p.words.size());
    GraphPoint at;
    at.place = {0.3f, 0.2f, 0.9f};
    CHECK(p.run(p.alpha, at, {}).alpha == p.run(at, {}).alpha && p.run(at, {}).alpha > 0);
    const int fifth = holes.add("picture", {});
    holes.find(fifth)->picture = "p4.png";
    holes.connect(fifth, 1, surface, 1);
    CHECK(!compileGraph(holes).trouble.empty() && compileGraph(holes).words.empty());

    // Too long, too wide, and no end.
    MaterialGraph tower;
    const int top = tower.add("surface", {});
    int step = tower.add("uv", {});
    for (int i = 0; i < 120; ++i) {
        const int next = tower.add(i % 2 == 0 ? "sine" : "multiply", {});
        if (i % 2 == 1) tower.find(next)->values[1] = {1.5f, 1.5f, 1.5f, 0};
        tower.connect(step, 0, next, 0);
        step = next;
    }
    tower.connect(step, 0, top, 0);
    CHECK(!compileGraph(tower).trouble.empty());
    CHECK(!compileGraph(MaterialGraph{}).trouble.empty());

    // Random graphs: no crash, no numbers that are none, and damaged files are read as far as possible.
    std::mt19937 random(7);
    int worked = 0;
    for (int round = 0; round < 400; ++round) {
        MaterialGraph g;
        g.add("surface", {});
        for (int i = 0; i < 14; ++i) g.add(nodeKinds()[1 + random() % (nodeKinds().size() - 1)].name, {});
        for (int i = 0; i < 40; ++i) g.connect(1 + static_cast<int>(random() % 15), static_cast<int>(random() % 3), 1 + static_cast<int>(random() % 15), static_cast<int>(random() % 7));
        const MaterialProgram q = compileGraph(g);
        if (!q.trouble.empty()) continue;
        ++worked;
        for (const auto& w : q.words) CHECK(&w != q.words.data() || w[0] <= 96);
        const GraphSurface s = q.average();
        CHECK(std::isfinite(s.color.x) && std::isfinite(s.roughness) && s.roughness >= 0 && s.roughness <= 1);
        std::string text = g.save().dump();
        for (int i = 0; i < 3; ++i) text[random() % text.size()] = static_cast<char>(' ' + random() % 90);
        const Json broken = Json::parse(text, nullptr, false);
        MaterialGraph read;
        if (!broken.is_discarded()) read.load(broken);
        compileGraph(read);
    }
    CHECK(worked > 300);
}

// Stages follow each other strictly, and every block of each is done once.
void testStages() {
    for (int round = 0; round < 200; ++round) {
        const std::vector<std::uint32_t> blocks{1, 40, 0, 3, 17, 1, 64};
        std::vector<std::atomic<int>> done(blocks.size());
        std::vector<std::atomic<int>> times(256);
        std::atomic<int> wrong{0};
        Jobs::stages(blocks, [&](std::uint32_t stage, std::uint32_t block) {
            for (std::uint32_t s = 0; s < stage; ++s) wrong += done[s] != static_cast<int>(blocks[s]);
            for (std::uint32_t s = stage + 1; s < blocks.size(); ++s) wrong += done[s] != 0;
            wrong += block >= blocks[stage];
            if (stage == 6) ++times[block];
            ++done[stage];
        });
        for (std::size_t s = 0; s < blocks.size(); ++s) CHECK(done[s] == static_cast<int>(blocks[s]));
        for (std::size_t b = 0; b < 64; ++b) CHECK(times[b] == 1);
        CHECK(wrong == 0);
    }
    Jobs::stages({}, [](std::uint32_t, std::uint32_t) { CHECK(false); });
}

// A heap in which everything touches everything else, which several threads solve together.
void testHeap() {
    const auto run = [](bool print) {
        World w;
        Scene& s = w.scene;
        s.seedUuids(4);
        const Entity floor = s.create("Floor");
        s.add<Collider>(floor).size = Vec3{80, 1, 80};
        s.transform(floor).position = Vec3{0, -0.5f, 0};
        s.markDirty(floor);
        std::vector<Entity> boxes;
        std::vector<Vec3> built;
        // A wall with a bond, which stands, and loose things that fall on it and beside it.
        for (int y = 0; y < 10; ++y) {
            for (int x = 0; x < 24 - y % 2; ++x) {
                const Entity e = s.create("Brick");
                s.add<Collider>(e).size = Vec3{1, 0.5f, 0.5f};
                s.add<RigidBody>(e);
                s.transform(e).position = Vec3{static_cast<float>(x) - 12 + (y % 2 == 0 ? 0 : 0.5f), 0.25f + static_cast<float>(y) * 0.5f, 0};
                s.markDirty(e);
                boxes.push_back(e);
                built.push_back(s.transform(e).position);
            }
        }
        w.startPlay(1);
        for (int i = 0; i < 240; ++i) w.tick();
        const int contacts = w.physics.stats().contacts;
        float worst = 0;
        float sag = 0;
        for (std::size_t i = 0; i < boxes.size(); ++i) {
            const Vec3 off = s.transform(boxes[i]).position - built[i];
            sag = std::max(sag, std::fabs(off.y));
            worst = std::max(worst, std::hypot(off.x, off.z));
        }
        CHECK(worst < 0.03f && sag < 0.08f && w.physics.stats().awake == 0);
        std::vector<Entity> loose;
        for (int i = 0; i < 300; ++i) {
            const Entity e = s.create("Loose");
            s.add<Collider>(e).shape = i % 3 == 0 ? Collider::Sphere : Collider::Box;
            s.add<RigidBody>(e);
            s.transform(e).position = Vec3{static_cast<float>(i % 10) - 5, 7 + static_cast<float>(i / 50) * 1.2f, static_cast<float>(i / 10 % 5) - 2};
            s.markDirty(e);
            loose.push_back(e);
        }
        for (int i = 0; i < 300; ++i) w.tick();
        float lowest = 10;
        for (const Entity e : loose) lowest = std::min(lowest, s.transform(e).position.y);
        if (print) std::printf("  a wall of 235 with %d contacts is off by %.1f mm and sags by %.1f, the lowest of 300 on top is at %.3f m\n", contacts, static_cast<double>(worst) * 1000, static_cast<double>(sag) * 1000, static_cast<double>(lowest));
        CHECK(contacts > 1000 && lowest > 0.45f);
        const std::uint64_t result = w.fingerprint();
        w.stopPlay();
        return result;
    };
    const std::uint64_t first = run(true);
    CHECK(first == run(false) && first == run(false));
}

// A walk along houses that are only there while the camera is near.
// Whatever goes into a packer comes out the same, down to the type of each number.
void testJsonPacker() {
    std::mt19937 rng(4);
    const auto any = [&](const auto& self, int depth) -> Json {
        static const char* const names[] = {"position", "rotation", "Transform", "id", "x", "", "a name with \"quotes\" and \xC3\xA4"};
        switch (rng() % (depth > 0 ? 12 : 9)) {
            case 0: return nullptr;
            case 1: return rng() % 2 == 0;
            case 2: return static_cast<std::int64_t>(rng()) * (rng() % 2 == 0 ? 1 : -1) * (rng() % 2 == 0 ? 1 : 1000000000ll);
            case 3: return std::numeric_limits<std::uint64_t>::max() - rng() % 3;
            case 4: return static_cast<double>(static_cast<float>(rng()) * 0.001f);
            case 5: return static_cast<double>(rng()) / 3.0;
            case 6: return rng() % 2 == 0 ? -0.0 : 1e300;
            case 7: return names[rng() % std::size(names)];
            case 8: return rng() % 2 == 0 ? uuidToString(rng() * 77777777777ull) : std::string(rng() % 300, static_cast<char>('a' + rng() % 20));
            case 9: {
                Json list = Json::array();
                for (std::uint32_t i = rng() % 5; i > 0; --i) list.push_back(rng() % 2 == 0 ? Json(static_cast<double>(static_cast<float>(i) * 0.1f)) : self(self, depth - 1));
                return list;
            }
            default: {
                Json o = Json::object();
                for (std::uint32_t i = rng() % 5; i > 0; --i) o[names[rng() % std::size(names)]] = self(self, depth - 1);
                return o;
            }
        }
    };
    JsonPacker packer;
    std::vector<std::pair<Json, std::vector<std::uint8_t>>> all;
    for (int i = 0; i < 4000; ++i) {
        Json j = any(any, 5);
        std::vector<std::uint8_t> bytes = packer.pack(j);
        all.emplace_back(std::move(j), std::move(bytes));
    }
    bool same = true;
    for (const auto& [json, bytes] : all) {
        const Json back = packer.unpack(bytes);
        same = same && back == json && back.dump() == json.dump() && back.type() == json.type();
    }
    CHECK(same && packer.shared() > 20);
}

void testZones() {
    const TempFolder folder("zones");
    fs::create_directories(folder.path / "scripts");
    folder.write("scripts/door.lua", R"(
local D = { properties = { step = 1 } }
function D:start(kept) self.count = kept and kept.count or 0; self.back = kept ~= nil end
function D:update() self.count = self.count + self.step; self.entity.position = vec3(0, self.count * 0.001, 0) end
function D:pack() return { count = self.count, note = "x" } end
return D)");
    const auto walk = [&](bool print) {
        World w;
        w.assets.setRoot(folder.path);
        Scene& s = w.scene;
        s.seedUuids(9);
        const Entity eye = s.create("Eye");
        s.add<Camera>(eye);
        std::vector<Entity> zones;
        std::uint64_t doorId = 0;
        std::uint64_t ballId = 0;
        for (int z = 0; z < 20; ++z) {
            const Entity house = s.create("House");
            s.add<Zone>(house).distance = 30;
            s.transform(house).position = Vec3{static_cast<float>(z) * 50, 0, 0};
            s.markDirty(house);
            for (int k = 0; k < 40; ++k) {
                const Entity brick = s.create("Brick", house);
                s.add<Collider>(brick);
                s.transform(brick).position = Vec3{static_cast<float>(k % 8), 0, static_cast<float>(k / 8)};
                s.markDirty(brick);
                s.add<MeshRenderer>(s.create("Look", brick));
            }
            const Entity door = s.create("Door", house);
            s.add<Script>(door).file = "scripts/door.lua";
            const Entity ball = s.create("Ball", house);
            s.add<Collider>(ball).shape = Collider::Sphere;
            s.add<RigidBody>(ball);
            s.transform(ball).position = Vec3{3, 3, 2};
            s.markDirty(ball);
            if (z == 0) {
                doorId = s.info(door).uuid;
                ballId = s.info(ball).uuid;
            }
            zones.push_back(house);
        }
        const std::size_t all = s.entityCount();
        w.startPlay(1);
        CHECK(w.zones.packedZones() == 19 && w.zones.packedEntities() == 19 * 82 && s.entityCount() == all - 19 * 82);
        const auto go = [&](float x) {
            s.transform(eye).position = Vec3{x, 2, 0};
            s.markDirty(eye);
            w.tick();
        };
        for (int i = 0; i < 60; ++i) go(0);
        CHECK(w.physics.stats().bodies == 41);
        const float rested = s.transform(s.findUuid(ballId)).position.y;
        CHECK(near(rested, 1.0f, 0.06f));
        const float opened = s.transform(s.findUuid(doorId)).position.y;
        // There at 15 m/s. Never more than a few houses, and always the ones that are near.
        std::size_t most = 0;
        for (int i = 0; i <= 3600; ++i) {
            const float x = static_cast<float>(i) * 0.25f;
            go(x);
            most = std::max(most, s.entityCount());
            const std::size_t here = std::min<std::size_t>(static_cast<std::size_t>((x + 25) / 50), 19);
            CHECK(s.transform(zones[here]).children.size() == 42);
        }
        if (print) std::printf("  %zu entities in all, at most %zu at a time\n", all, most);
        CHECK(most < 21 + 4 * 82 && s.findUuid(doorId) == kNoEntity && w.zones.packedZones() >= 17);
        // Back in one jump: it is there with the next tick, as it was left.
        go(0);
        const Entity door = s.findUuid(doorId);
        const Entity ball = s.findUuid(ballId);
        CHECK(s.valid(door) && s.valid(ball) && s.transform(door).parent == zones[0]);
        if (!s.valid(door) || !s.valid(ball)) return std::uint64_t{0};
        CHECK(near(s.transform(ball).position.y, rested, 0.01f) && w.physics.stats().bodies >= 41);
        CHECK(s.transform(door).position.y > opened && w.scripts.errors() == 0);
        w.stopPlay();
        return w.fingerprint();
    };
    const std::uint64_t once = walk(true);
    CHECK(once != 0 && once == walk(false));
}

// A large scene is packed while it is read. What is there afterwards is the same as if all of it had been there once.
void testLargeScene() {
    const TempFolder folder("large");
    const std::string file = (folder.path / "world.scene").string();
    std::size_t all = 0;
    Entity far = kNoEntity;
    {
        Scene s;
        s.seedUuids(4);
        s.environment.fogDensity = 0.0123f;
        const Entity city = s.create("City");
        for (int z = 0; z < 300; ++z) {
            const Entity house = s.create("House " + std::to_string(z), z % 3 == 0 ? city : kNoEntity);
            s.add<Zone>(house).distance = 50;
            s.transform(house).position = Vec3{static_cast<float>(z % 20) * 40, 0, static_cast<float>(z / 20) * 40};
            for (int k = 0; k < 30; ++k) {
                const Entity wall = s.create("Wall", house);
                s.transform(wall).position = Vec3{static_cast<float>(k % 6) * 1.5f, static_cast<float>(k / 6), 0};
                s.add<MeshRenderer>(wall);
                s.add<Collider>(wall);
                if (k % 5 == 0) s.add<RigidBody>(s.create("Loose", wall));
            }
            far = house;
        }
        // The camera comes last.
        const Entity eye = s.create("Eye");
        s.add<Camera>(eye);
        s.transform(eye).position = Vec3{200, 2, 200};
        for (const Entity e : s.pool<Transform>().entities()) s.markDirty(e);
        s.updateTransforms();
        all = s.entityCount();
        CHECK(s.saveFile(file));
    }
    CHECK(far != kNoEntity);
    World whole;
    whole.assets.setRoot(folder.path);
    CHECK(whole.scene.loadFile(file));
    World lean;
    lean.assets.setRoot(folder.path);
    CHECK(lean.loadScene("world.scene"));
    CHECK(whole.scene.entityCount() == all && lean.scene.entityCount() < all / 5 && lean.scene.environment.fogDensity == whole.scene.environment.fogDensity);
    whole.startPlay(1);
    lean.startPlay(1);
    const auto listed = [](World& w) {
        std::map<std::string, std::string> out;
        const Json json = w.scene.save();
        for (const Json& e : json["entities"]) out[e["id"].get<std::string>()] = e.dump();
        return out;
    };
    bool same = true;
    std::size_t most = 0;
    for (int i = 0; i < 400; ++i) {
        for (World* w : {&whole, &lean}) {
            const Entity eye = w->scene.find("Eye");
            w->scene.transform(eye).position = Vec3{static_cast<float>(i) * 2, 2, static_cast<float>(i)};
            w->scene.markDirty(eye);
            w->tick();
        }
        most = std::max(most, lean.scene.entityCount());
        if (i % 40 == 0) same = same && listed(whole) == listed(lean);
        same = same && whole.scene.entityCount() == lean.scene.entityCount() && whole.zones.packedEntities() == lean.zones.packedEntities() && whole.physics.stats().bodies == lean.physics.stats().bodies;
    }
    CHECK(same && most < all / 5);
    std::printf("  %zu entities, at most %zu at a time, %zu kB packed\n", all, most, lean.zones.packedBytes() / 1024);
    // A file in another order is read as a whole instead.
    Json json;
    std::ifstream(file) >> json;
    std::reverse(json["entities"].begin(), json["entities"].end());
    std::ofstream(folder.path / "other.scene") << json;
    CHECK(lean.loadScene("other.scene") && lean.scene.entityCount() == all);
    folder.write("broken.scene", "{\"entities\": [{\"components\": {\"Zone\": {}}}, 7");
    CHECK(!lean.loadScene("broken.scene"));
}

// Bodies follow the scene piece by piece. The result has to be that of a world that starts with the scene as it is.
void testBodyChanges() {
    const auto run = [](bool compare) {
        World w;
        Scene& s = w.scene;
        s.seedUuids(5);
        std::mt19937 rng(11);
        const auto random = [&](float a, float b) { return a + (b - a) * static_cast<float>(rng() % 10000) / 10000.0f; };
        const Entity floor = s.create("Floor");
        s.add<Collider>(floor).size = Vec3{60, 1, 60};
        s.transform(floor).position = Vec3{0, -0.5f, 0};
        s.markDirty(floor);
        std::vector<Entity> made;
        w.startPlay(3);
        for (int tick = 0; tick < 400; ++tick) {
            for (int k = 0; k < 3; ++k) {
                const std::uint32_t what = rng() % 8;
                const Entity some = made.empty() ? kNoEntity : made[rng() % made.size()];
                if (what < 3 || !s.valid(some)) {
                    const Entity e = s.create("Thing");
                    s.add<Collider>(e).shape = rng() % 2 == 0 ? Collider::Box : Collider::Sphere;
                    if (rng() % 3 != 0) s.add<RigidBody>(e);
                    s.transform(e).position = Vec3{random(-8, 8), random(1, 6), random(-8, 8)};
                    s.markDirty(e);
                    if (made.size() > 3 && rng() % 4 == 0) {
                        Joint& j = s.add<Joint>(e);
                        j.type = Joint::Ball;
                    }
                    made.push_back(e);
                } else if (what < 5) {
                    s.destroy(some);
                } else if (what == 5) {
                    s.setActive(some, !s.info(some).active);
                } else if (what == 6) {
                    if (s.get<RigidBody>(some) != nullptr) s.remove<RigidBody>(some);
                    else s.add<RigidBody>(some);
                } else {
                    s.get<Collider>(some)->size = Vec3{random(0.3f, 2), random(0.3f, 2), random(0.3f, 2)};
                    s.pool<Collider>().touch(some);
                }
            }
            w.tick();
            if (!compare || tick % 20 != 0) continue;
            PhysicsWorld fresh;
            fresh.start(s);
            w.physics.refresh(s);
            for (int k = 0; k < 40; ++k) {
                const Vec3 at{random(-9, 9), random(0, 6), random(-9, 9)};
                std::vector<Entity> a, b;
                w.physics.overlapSphere(at, 1.5f, a);
                fresh.overlapSphere(at, 1.5f, b);
                std::sort(a.begin(), a.end());
                std::sort(b.begin(), b.end());
                CHECK(a == b);
                RayHit x, y;
                const Vec3 direction = normalizedOrZero(Vec3{random(-1, 1), random(-1, 1), random(-1, 1)});
                const bool hitA = w.physics.raycast(at, direction, 30, x);
                const bool hitB = fresh.raycast(at, direction, 30, y);
                CHECK(hitA == hitB && (!hitA || near(x.distance, y.distance, 1e-3f)));
            }
        }
        return w.fingerprint();
    };
    const std::uint64_t once = run(false);
    CHECK(once == run(false));
    run(true);
}

// The tree has to find what a look at every single box finds, after any amount of coming, going and moving.
void testBodyTree() {
    struct Item {
        Vec3 low, high;
        int leaf = -1;
    };
    std::mt19937 rng(5);
    const auto random = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
    const auto place = [&](Item& item) {
        const Vec3 c{random(-50, 50), random(-5, 5), random(-50, 50)};
        const Vec3 h{random(0.1f, 3), random(0.1f, 3), random(0.1f, 3)};
        item.low = c - h;
        item.high = c + h;
    };
    // A floor under many things must not make every search go through all of them.
    {
        BodyTree wide;
        wide.insert(0, Vec3{-150, -1, -150}, Vec3{150, 0, 150});
        for (int i = 1; i < 10000; ++i) {  // In rows, which is the worst order to put things into a tree.
            const Vec3 at{static_cast<float>(i % 100) * 3 - 150, 0, static_cast<float>(i / 100) * 3 - 150};
            wide.insert(i, at, at + Vec3{1, 1, 1});
        }
        std::printf("  10000 bodies on a floor, %d levels, %.0f boxes looked at per search\n", wide.height(), static_cast<double>(wide.cost()));
        CHECK(wide.height() < 60 && wide.cost() < 100);
    }
    BodyTree tree;
    std::vector<Item> items(1500);
    for (std::size_t round = 0; round < 6000; ++round) {
        const std::size_t i = rng() % items.size();
        Item& item = items[i];
        if (item.leaf < 0) {
            place(item);
            item.leaf = tree.insert(static_cast<int>(i), item.low, item.high);
        } else if (rng() % 4 == 0) {
            tree.remove(item.leaf);
            item.leaf = -1;
        } else {
            place(item);
            tree.move(item.leaf, item.low, item.high);
        }
    }
    CHECK(tree.height() < 40);
    int hits = 0;
    for (int n = 0; n < 500; ++n) {
        Item probe;
        place(probe);
        std::vector<bool> found(items.size(), false);
        int twice = 0;
        tree.query(probe.low, probe.high, [&](int i) {
            twice += found[static_cast<std::size_t>(i)];
            found[static_cast<std::size_t>(i)] = true;
        });
        CHECK(twice == 0);
        // One ray, along an axis every third time, where dividing by zero could go wrong.
        const Vec3 from{random(-60, 60), random(-6, 6), random(-60, 60)};
        const Vec3 direction = n % 3 == 0 ? Vec3{1, 0, 0} : normalizedOrZero(Vec3{random(-1, 1), random(-0.2f, 0.2f), random(-1, 1)});
        const auto enter = [&](const Item& b) {
            float near = 0, far = 80;
            for (const auto& [o, d, low, high] : {std::array{from.x, direction.x, b.low.x, b.high.x}, std::array{from.y, direction.y, b.low.y, b.high.y}, std::array{from.z, direction.z, b.low.z, b.high.z}}) {
                if (d == 0) {
                    if (o < low || o > high) return 1e9f;
                    continue;
                }
                near = std::max(near, std::min((low - o) / d, (high - o) / d));
                far = std::min(far, std::max((low - o) / d, (high - o) / d));
            }
            return near <= far ? near : 1e9f;
        };
        float best = 1e9f;
        float seen = 1e9f;
        for (std::size_t i = 0; i < items.size(); ++i) {
            const Item& b = items[i];
            if (b.leaf < 0) {
                CHECK(!found[i]);
                continue;
            }
            const bool touches = b.low.x <= probe.high.x && b.high.x >= probe.low.x && b.low.y <= probe.high.y && b.high.y >= probe.low.y && b.low.z <= probe.high.z && b.high.z >= probe.low.z;
            CHECK(!touches || found[i]);
            best = std::min(best, enter(b));
        }
        tree.ray(from, direction, 80, [&](int i) {
            seen = std::min(seen, enter(items[static_cast<std::size_t>(i)]));
            return std::min(seen, 80.0f);
        });
        CHECK(near(best, seen, 1e-4f));
        hits += best < 1e9f;
    }
    CHECK(hits > 250);
}

// Few characters are posed on one thread, many on all of them. Nobody may look different because of that.
void testCrowd() {
    std::vector<PaletteMatrix> palettes[2];
    const auto bones = [](int people, std::vector<PaletteMatrix>& palette) {
        World w;
        w.assets.setRoot(fs::path(ORANGE_PROJECTS) / "templates" / "third_person");
        Scene& s = w.scene;
        const Entity floor = s.create("Floor");
        s.add<Collider>(floor).size = Vec3{400, 1, 400};
        s.transform(floor).position = Vec3{0, -0.5f, 0};
        s.transform(floor).rotation = axisAngle(Vec3{1, 0, 0}, radians(4.0f));
        s.markDirty(floor);
        std::vector<Entity> heroes;
        std::vector<Entity> bodies;
        for (int i = 0; i < people; ++i) {
            const Entity hero = s.create("Hero");
            s.add<CharacterController>(hero);
            s.transform(hero).position = Vec3{static_cast<float>(i % 12) * 3, 3, static_cast<float>(i / 12) * 3};
            s.markDirty(hero);
            const Entity body = s.create("Body", hero);
            s.add<Animator>(body).rig = "models/character.glb";
            s.get<Animator>(body)->clip = i % 2 == 0 ? "Idle" : "Walk";
            s.add<Limbs>(body);
            heroes.push_back(hero);
            bodies.push_back(body);
        }
        w.startPlay();
        std::vector<Mat4> all;
        std::vector<Mat4> nodes;
        for (int t = 0; t < 90; ++t) {
            for (const Entity hero : heroes) {
                Vec3& v = s.get<CharacterController>(hero)->velocity;
                v = Vec3{0.5f, v.y - 9.81f * World::kTick, 0};
                w.physics.moveCharacter(s, hero, World::kTick);
            }
            w.tick();
            for (std::size_t i = 0; i < 6; ++i) {
                w.animation.poseOf(s, w.assets, bodies[i], 0, nodes);
                all.insert(all.end(), nodes.begin(), nodes.end());
            }
        }
        // What the graphics card gets, of the same six.
        w.animation.buildPalettes(s, w.assets, Vec3{}, 0.3f);
        palette = w.animation.palettes();
        CHECK(!palette.empty() && palette.size() % static_cast<std::size_t>(people) == 0);
        palette.resize(palette.size() / static_cast<std::size_t>(people) * 6);
        return all;
    };
    const std::vector<Mat4> few = bones(6, palettes[0]);
    const std::vector<Mat4> many = bones(96, palettes[1]);
    CHECK(palettes[0].size() == palettes[1].size() && std::memcmp(palettes[0].data(), palettes[1].data(), palettes[0].size() * sizeof(PaletteMatrix)) == 0);
    CHECK(few.size() > 6 * 90 && few.size() == many.size());
    CHECK(few.size() == many.size() && std::memcmp(few.data(), many.data(), few.size() * sizeof(Mat4)) == 0);
}

void testLimbs() {
    // One foot on a step, the other beside it, then a slope.
    World w;
    w.assets.setRoot(fs::path(ORANGE_PROJECTS) / "templates" / "third_person");
    Scene& s = w.scene;
    const auto block = [&](const char* name, const Vec3& size, const Vec3& at, const Quat& turn) {
        const Entity e = s.create(name);
        s.add<Collider>(e).size = size;
        s.transform(e).position = at;
        s.transform(e).rotation = turn;
        s.markDirty(e);
        return e;
    };
    block("Floor", {60, 1, 60}, {0, -0.5f, 0}, Quat{});
    block("Step", {2, 0.25f, 4}, {-1, 0.125f, 0}, Quat{});
    const Quat slope = axisAngle(Vec3{1, 0, 0}, radians(20.0f));
    block("Slope", {4, 1, 8}, {10, 0, 0}, slope);
    const auto person = [&](const char* name, const Vec3& at) {
        const Entity hero = s.create(name);
        s.add<CharacterController>(hero);
        s.transform(hero).position = at;
        const Entity body = s.create("Body", hero);
        s.add<Animator>(body).rig = "models/character.glb";
        s.get<Animator>(body)->clip = "Idle";
        s.add<Limbs>(body);
        return body;
    };
    const Entity onStep = person("A", {0, 0.4f, 0});
    const Entity onSlope = person("B", {10, 1.0f, 0});
    const auto tick = [&] {
        for (const Entity body : {onStep, onSlope}) {
            const Entity hero = s.transform(body).parent;
            Vec3& v = s.get<CharacterController>(hero)->velocity;
            v = Vec3{0, v.y - 9.81f * World::kTick, 0};
            w.physics.moveCharacter(s, hero, World::kTick);
        }
        w.tick();
    };
    w.startPlay();
    for (int i = 0; i < 150; ++i) tick();
    const Rig& rig = *w.assets.rig("models/character.glb");
    std::vector<Mat4> rest;
    rig.pose(-1, 0, -1, 0, 1, rest);
    const float ankle = translationOf(rest[static_cast<std::size_t>(rig.findNode("Foot.L"))]).y;
    const auto bone = [&](Entity e, const char* name) {
        Mat4 m;
        CHECK(w.animation.boneTransform(s, w.assets, e, name, m));
        return m;
    };
    const auto place = [&](Entity e, const char* name) { return translationOf(bone(e, name)); };
    const auto turned = [&](Entity e, const char* name) {  // Which way up a bone is now.
        Vec3 p, k;
        Quat q, r;
        decomposeTransform(bone(e, name), p, q, k);
        decomposeTransform(rest[static_cast<std::size_t>(rig.findNode(name))], p, r, k);
        return q * conjugate(r);
    };
    const float left = place(onStep, "Foot.L").y;
    const float right = place(onStep, "Foot.R").y;
    std::printf("  feet stand at %.3f and %.3f m, the ground is at 0.250 and 0\n", static_cast<double>(left - ankle), static_cast<double>(right - ankle));
    CHECK(near(left - ankle, 0.25f, 0.03f) && near(right - ankle, 0, 0.03f));
    // Legs keep their length.
    for (const char* side : {"L", "R"}) {
        const std::string foot = std::string("Foot.") + side, shin = std::string("LowerLeg.") + side, thigh = std::string("UpperLeg.") + side;
        CHECK(near(length(place(onStep, foot.c_str()) - place(onStep, shin.c_str())), 0.41f, 1e-3f) && near(length(place(onStep, shin.c_str()) - place(onStep, thigh.c_str())), 0.41f, 1e-3f));
        // And knees bend forward, which is where the character looks.
        CHECK(place(onStep, shin.c_str()).z < 0.5f * (place(onStep, foot.c_str()).z + place(onStep, thigh.c_str()).z) + 1e-3f);
    }
    const Vec3 up = rotate(turned(onSlope, "Foot.L"), Vec3{0, 1, 0});
    CHECK(dot(up, rotate(slope, Vec3{0, 1, 0})) > 0.99f);

    // A hand that reaches, and lets go again.
    const Vec3 button = place(onStep, "UpperArm.R") + Vec3{0.1f, 0.05f, -0.4f};
    const int hand = rig.findNode("Hand.R");
    w.limbs.hold(onStep, hand, button, 0.2f);
    for (int i = 0; i < 20; ++i) tick();
    CHECK(length(place(onStep, "Hand.R") - button) < 0.01f);
    w.limbs.hold(onStep, hand, button + Vec3{0, 0, -5}, 0.2f);  // Too far: stretched, not torn.
    tick();
    CHECK(near(length(place(onStep, "Hand.R") - place(onStep, "UpperArm.R")), 0.52f, 0.01f));
    w.limbs.letGo(onStep, hand, 0.2f);
    for (int i = 0; i < 20; ++i) tick();
    CHECK(place(onStep, "Hand.R").y < button.y - 0.2f);

    // The head follows a point to the side, and ignores what is behind.
    const auto gaze = [&] { return rotate(turned(onStep, "Head"), Vec3{0, 0, -1}); };
    const Vec3 thing = place(onStep, "Head") + Vec3{3, 0.5f, -3};
    w.limbs.lookAt(onStep, thing);
    Vec3 last = gaze();
    float most = 0;
    for (int i = 0; i < 120; ++i) {
        tick();
        most = std::max(most, length(gaze() - last));
        last = gaze();
    }
    CHECK(dot(last, normalizedOrZero(thing - place(onStep, "Head"))) > 0.99f && most < 0.12f);
    w.limbs.lookAt(onStep, place(onStep, "Head") + Vec3{0, 0, 4});
    for (int i = 0; i < 120; ++i) tick();
    CHECK(dot(gaze(), Vec3{0, 0, -1}) > 0.95f);
}

void testRagdoll() {
    const auto fall = [](bool print) {
        World w;
        w.assets.setRoot(fs::path(ORANGE_PROJECTS) / "templates" / "third_person");
        Scene& s = w.scene;
        const Entity floor = s.create("Floor");
        s.add<Collider>(floor).size = Vec3{60, 1, 60};
        s.transform(floor).position = Vec3{0, -0.5f, 0};
        s.markDirty(floor);
        const Entity ledge = s.create("Ledge");
        s.add<Collider>(ledge).size = Vec3{2, 0.8f, 1};
        s.transform(ledge).position = Vec3{0, 0.4f, -2.5f};
        s.markDirty(ledge);
        const Entity hero = s.create("Hero");
        s.add<CharacterController>(hero);
        const Entity body = s.create("Body", hero);
        s.add<Animator>(body).rig = "models/character.glb";
        s.get<Animator>(body)->clip = "Run";
        CHECK(w.assets.rig("models/character.glb") != nullptr);
        for (const MeshAsset& m : w.assets.meshes()) {
            if (!m.skin.empty()) s.add<MeshRenderer>(s.create("Skin", body)).mesh = m.name;
        }
        w.startPlay();
        for (int i = 0; i < 30; ++i) w.tick();
        const auto bone = [&](const char* name) {
            Mat4 m;
            CHECK(w.animation.boneTransform(s, w.assets, body, name, m));
            return translationOf(m);
        };
        const Vec3 head = bone("Head");
        const Vec3 hand = bone("Hand.L");
        const Vec3 foot = bone("Foot.R");
        RagdollOptions options;
        options.velocity = Vec3{0, 1, -6};
        CHECK(w.ragdolls.start(s, w.assets, w.physics, w.animation, body, options));
        CHECK((length(bone("Head") - head) < 1e-3f) && (length(bone("Hand.L") - hand) < 1e-3f) && (length(bone("Foot.R") - foot) < 1e-3f));  // Nothing jumps.
        const std::size_t parts = s.pool<Joint>().size();
        CHECK(parts >= 9 && parts <= 15);
        float mass = 0;
        for (const RigidBody& b : s.pool<RigidBody>().data()) mass += b.mass;
        CHECK(near(mass, 70, 0.5f));
        float gap = 0;   // How far joints are pulled apart.
        float lean = 0;  // How far past its limit any joint went.
        int asleep = -1;
        for (int i = 0; i < 600; ++i) {
            w.tick();
            for (std::size_t k = 0; k < s.pool<Joint>().size(); ++k) {
                const Entity e = s.pool<Joint>().entities()[k];
                const Joint& j = s.pool<Joint>().data()[k];
                lean = std::max(lean, w.physics.jointLean(e) - j.swing);
                gap = std::max(gap, w.physics.jointGap(e));
            }
            if (asleep < 0 && w.physics.stats().awake == 0) asleep = i;
        }
        if (print) std::printf("  %zu joints, gap %.3f m, %.1f degrees past the limits, at rest after %d ticks\n", parts, static_cast<double>(gap), static_cast<double>(lean), asleep);
        CHECK(gap < 0.05f && lean < 25 && asleep > 0);
        const Vec3 lying = bone("Head");
        CHECK(lying.y > 0.02f && lying.y < 1.1f && std::isfinite(lying.x) && lying.z < -0.5f);
        const Vec3 where = translationOf(s.transform(hero).world);
        CHECK(std::fabs(where.y) < 0.9f && length(where - bone("Hips")) < 1.2f);  // The character came along.
        // Up again: the pose blends, the parts are gone.
        w.ragdolls.stop(s, w.assets, w.animation, body, 0.5f);
        CHECK((length(bone("Head") - lying) < 0.02f) && s.pool<Joint>().size() == 0);
        for (int i = 0; i < 40; ++i) {
            w.physics.moveCharacter(s, hero, 1.0f / 60);
            w.tick();
        }
        CHECK(bone("Head").y > where.y + 1.2f && s.get<CharacterController>(hero)->grounded);
        // Gone together.
        CHECK(w.ragdolls.start(s, w.assets, w.physics, w.animation, body, options));
        w.requestDestroy(hero);
        w.tick();
        w.tick();
        CHECK(s.pool<Joint>().size() == 0 && s.pool<RigidBody>().size() == 0);
        return lying;
    };
    const Vec3 one = fall(true);
    const Vec3 two = fall(false);
    CHECK(one.x == two.x && one.y == two.y && one.z == two.z);
}

// The graph of the third person template: states, mixes, layers, triggers and changes of mind.
void testAnimationGraph() {
    World w;
    w.assets.setRoot(fs::path(ORANGE_PROJECTS) / "templates" / "third_person");
    const Entity e = w.scene.create("Body");
    w.scene.add<Animator>(e).rig = "models/character.glb";
    w.scene.get<Animator>(e)->graph = "models/character.anim";
    const AnimGraph* graph = w.assets.animGraph("models/character.anim");
    const Rig* rig = w.assets.rig("models/character.glb");
    CHECK(graph != nullptr && rig != nullptr);
    if (graph == nullptr || rig == nullptr) return;
    AnimGraph copy;
    copy.read(graph->write());
    CHECK(copy.write() == graph->write() && copy.link().empty());
    w.startPlay();
    std::vector<std::string> events;
    float jumped = 0;  // The furthest any bone went in one tick.
    std::vector<Vec3> last;
    const auto bones = [&] {
        std::vector<Vec3> at;
        for (const Rig::Node& n : rig->nodes) {
            Mat4 m;
            CHECK(w.animation.boneTransform(w.scene, w.assets, e, n.name, m));
            at.push_back(translationOf(m));
        }
        return at;
    };
    const auto run = [&](int ticks) {
        for (int i = 0; i < ticks; ++i) {
            w.tick();
            for (const auto& [who, name] : w.animation.events()) events.push_back(name);
            const std::vector<Vec3> now = bones();
            for (std::size_t b = 0; b < last.size(); ++b) jumped = std::max(jumped, length(now[b] - last[b]));
            last = now;
        }
    };
    const auto set = [&](const char* name, float v) { CHECK(w.animation.setParameter(w.assets, *w.scene.get<Animator>(e), name, v)); };
    const auto state = [&](std::size_t layer = 0) { return graph->layers[layer].states[static_cast<std::size_t>(w.scene.get<Animator>(e)->playback.layers[layer].state)].name; };
    run(5);
    CHECK(state() == "Idle" && state(1) == "Nothing");
    CHECK(!w.animation.setParameter(w.assets, *w.scene.get<Animator>(e), "nonsense", 1));
    // Walking takes one second per round and two steps, running 0.64 seconds.
    set("speed", 1.55f);
    run(20);
    CHECK(state() == "Move");
    events.clear();
    run(120);
    CHECK(events.size() == 4 && events[0] == "step");
    set("speed", 5.6f);
    run(20);
    events.clear();
    jumped = 0;
    run(192);
    CHECK(events.size() == 10);
    const float running = jumped;  // The fastest thing it does by itself.
    jumped = 0;
    // Waving moves the right arm only, and ends by itself.
    set("speed", 0);
    run(60);
    CHECK(state() == "Idle");
    const auto bone = [&](const char* name) { return last[static_cast<std::size_t>(rig->findNode(name))]; };
    const Vec3 hand = bone("Hand.R");
    const Vec3 other = bone("Hand.L");
    set("wave", 1);
    run(60);
    CHECK(state(1) == "Wave" && bone("Hand.R").y > hand.y + 0.4f && length(bone("Hand.L") - other) < 0.05f);
    run(90);
    CHECK(state(1) == "Nothing" && length(bone("Hand.R") - hand) < 0.05f);
    // Jump is a trigger: it is used up, falls over into Fall and ends on the ground.
    set("jump", 1);
    set("grounded", 0);
    run(2);
    CHECK(state() == "Jump");
    run(35);
    CHECK(state() == "Fall");
    set("grounded", 1);
    run(2);
    CHECK(state() == "Land");
    run(40);
    CHECK(state() == "Idle");
    // A 0.08 s fade into a jump may move a foot by half a meter, which peaks at 0.15 m per tick on top of running.
    CHECK(jumped < running + 0.16f);
    // Whatever happens and however fast it changes its mind, no bone teleports.
    jumped = 0;
    std::mt19937 random(5);
    for (int i = 0; i < 400; ++i) {
        set("speed", static_cast<float>(random() % 7));
        set("grounded", static_cast<float>(random() % 4 != 0));
        if (random() % 5 == 0) set("jump", 1);
        if (random() % 5 == 0) set("wave", 1);
        run(1 + static_cast<int>(random() % 9));
    }
    std::printf("  furthest a bone moved in a tick: %.3f m, running %.3f m\n", static_cast<double>(jumped), static_cast<double>(running));
    CHECK(jumped < running + 0.16f);
    // An edit of the graph while it plays keeps the values and the state.
    copy.layers[0].states[1].speed = 2;
    set("speed", 1.55f);
    run(60);
    w.assets.setAnimGraph("models/character.anim", copy);
    events.clear();
    run(120);
    CHECK(state() == "Move" && events.size() >= 7);
}

void testJoints() {
    World w;
    const auto joint = [&](Entity e, int type, const char* other, const Vec3& anchor) -> Joint& {
        Joint& j = w.scene.add<Joint>(e);
        j.type = type;
        j.connected = other;
        j.anchor = anchor;
        return j;
    };
    // A hanging chain of 12 links keeps its length.
    for (int i = 0; i < 12; ++i) {
        const Entity e = box(w.scene, Vec3{static_cast<float>(i) * 0.5f + 0.25f, 10, 0}, Vec3{0.5f, 0.1f, 0.1f}, true);
        w.scene.info(e).name = "Link" + std::to_string(i);
        joint(e, Joint::Ball, i == 0 ? "" : ("Link" + std::to_string(i - 1)).c_str(), Vec3{-0.5f, 0, 0});
    }
    // A door with a motor stops at its limit. The hinge sits on its edge.
    const Entity door = box(w.scene, Vec3{20.5f, 1, 0}, Vec3{1, 2, 0.1f}, true);
    Joint& hinge = joint(door, Joint::Hinge, "", Vec3{-0.5f, 0, 0});
    hinge.limited = true;
    hinge.lowerAngle = 0;
    hinge.upperAngle = 70;
    hinge.motorSpeed = 90;
    hinge.motorTorque = 50;
    // A wheel spins at motor speed, a spring settles where the forces balance, a fixed pair acts as one.
    const Entity wheel = box(w.scene, Vec3{30, 5, 0}, Vec3{1, 1, 1}, true);
    Joint& axle = joint(wheel, Joint::Hinge, "", Vec3{});
    axle.axis = Vec3{0, 0, 1};
    axle.motorSpeed = 180;
    axle.motorTorque = 100;
    const Entity weight = box(w.scene, Vec3{40, 5, 0}, Vec3{1, 1, 1}, true);
    Joint& spring = joint(weight, Joint::Distance, "", Vec3{});
    spring.length = 2;
    spring.frequency = 1;
    spring.damping = 1;
    box(w.scene, Vec3{50, 5, 0}, Vec3{1, 1, 1}, false);
    w.scene.info(w.scene.pool<Collider>().entities().back()).name = "Wall";
    const Entity arm = box(w.scene, Vec3{51.5f, 5, 0}, Vec3{2, 0.2f, 0.2f}, true);
    joint(arm, Joint::Fixed, "Wall", Vec3{-0.5f, 0, 0});
    const Entity weak = box(w.scene, Vec3{60, 5, 0}, Vec3{1, 1, 1}, true);
    joint(weak, Joint::Ball, "", Vec3{0, 0.5f, 0}).breakForce = 2;
    w.startPlay();
    for (int i = 0; i < 900; ++i) w.tick();
    Vec3 previous{0, 10, 0};
    float worst = 0;
    for (int i = 0; i < 12; ++i) {
        const Transform& t = w.scene.transform(w.scene.find("Link" + std::to_string(i)));
        worst = std::max(worst, length(transformPoint(t.world, Vec3{-0.5f, 0, 0}) - previous));
        previous = transformPoint(t.world, Vec3{0.5f, 0, 0});
    }
    CHECK(worst < 0.02f && previous.y < 9);  // Undamped, so it may still swing.
    CHECK(near(toEuler(w.scene.transform(door).rotation).y, 70, 1.5f));
    CHECK(length(transformPoint(w.scene.transform(door).world, Vec3{-0.5f, 0, 0}) - Vec3{20, 1, 0}) < 0.01f);
    const Vec3 spun = w.physics.angularVelocity(wheel);
    CHECK(near(spun.z, kPi, 0.05f) && near(w.scene.transform(wheel).position.y, 5, 0.01f));
    CHECK(near(w.scene.transform(weight).position.y, 5 + w.scene.environment.gravity.y / (4 * kPi * kPi), 0.005f));
    CHECK(near(w.scene.transform(arm).position.x, 51.5f, 0.02f) && near(w.scene.transform(arm).position.y, 5, 0.03f));
    CHECK(w.scene.transform(weak).position.y < 0 && w.scene.get<Joint>(weak)->broken);
    // Turning the motor round wakes the door and closes it.
    w.scene.get<Joint>(door)->motorSpeed = -90;
    w.scene.pool<Joint>().touch();
    for (int i = 0; i < 200; ++i) w.tick();
    CHECK(near(toEuler(w.scene.transform(door).rotation).y, 0, 1.5f));
}

void testAudit() {
    {
        // A prefab whose name is none, as somebody may have left behind in a file.
        World w;
        TempFolder folder("audit_prefab");
        w.assets.setRoot(folder.path);
        for (const char* name : {"65", "\"\"", "\"scenes\"", "[1]"}) {
            fs::create_directories(folder.path / "scenes");
            folder.write("scenes/odd.scene", std::string(R"({"entities":[{"id":"a1","prefab":)") + name + R"(,"changes":{"b1":{"name":"Left"}}}]})");
            CHECK(w.scene.loadFile((folder.path / "scenes/odd.scene").string()) && w.scene.entityCount() == 1);
            auditScene(w.scene, w.assets, false);
            const Json saved = w.scene.save();
            w.scene.load(saved);
            CHECK(w.scene.entityCount() == 1);
        }
    }
    // The shipped scenes have no broken references.
    for (const char* project : {ORANGE_DEFAULT_PROJECT, ORANGE_TEMPLATES "/third_person", ORANGE_TEMPLATES "/first_person", ORANGE_TEMPLATES "/top_down"}) {
        for (const fs::directory_entry& e : fs::directory_iterator(fs::path(project) / "scenes")) {
            World w;
            w.assets.setRoot(project);
            CHECK(w.scene.loadFile(e.path().string()));
            CHECK(auditScene(w.scene, w.assets).errors() == 0);
        }
    }
    World w;
    w.scene.add<MeshRenderer>(w.scene.create("A")).mesh = "models/nowhere.glb";
    w.scene.add<Script>(w.scene.create("B")).file = "scripts/nowhere.lua";
    CHECK(auditScene(w.scene, w.assets).errors() == 2);
}

void testDeterminism() {
    int errors = 0;
    const std::vector<Vec3> a = runArena(7, 1800, errors);
    CHECK(errors == 0);
    const std::vector<Vec3> b = runArena(7, 1800, errors);
    CHECK(a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(Vec3)) == 0);
    const std::vector<Vec3> c = runArena(8, 1800, errors);
    CHECK(a.size() != c.size() || std::memcmp(a.data(), c.data(), a.size() * sizeof(Vec3)) != 0);
}

void testFrameRate() {
    // The same amount of time gives the same state, whatever the display does.
    const auto run = [](int fps) {
        World w;
        box(w.scene, Vec3{0, -0.5f, 0}, Vec3{50, 1, 50}, false);
        const Entity e = box(w.scene, Vec3{0, 10, 0}, Vec3{1, 1, 1}, true);
        w.scene.get<RigidBody>(e)->initialVelocity = Vec3{3, 0, 0};
        w.startPlay();
        while (w.ticks < 100) w.frame(1.0f / static_cast<float>(fps));
        while (w.ticks < 104) w.tick();
        return std::pair(w.ticks, w.scene.transform(e).position);
    };
    const auto a = run(60);
    const auto b = run(144);
    CHECK(a.first == b.first && std::memcmp(&a.second, &b.second, sizeof(Vec3)) == 0);
}

void testDecals() {
    const TempFolder folder("decals");
    folder.write("scripts/mark.lua", R"(
local Mark = {}
function Mark:start()
    self.a = Scene.decal("materials/hole.mat", vec3(0, 1, 0), vec3(1, 0, 0), {size = 0.5, life = 0.5, angle = 30})
    self.b = Scene.decal("materials/hole.mat", vec3(0, 2, 0), nil, {on = Scene.find("Wall"), size = 0.5})
end
return Mark
)");
    World w;
    w.assets.setRoot(folder.path);
    const Entity wall = box(w.scene, Vec3{0, 0, 0}, Vec3{10, 4, 0.3f}, false);
    w.scene.info(wall).name = "Wall";
    const Entity e = w.scene.create("Marker");
    w.scene.add<Script>(e).file = "scripts/mark.lua";
    w.startPlay();
    w.tick();
    CHECK(w.scene.pool<Decal>().size() == 2);
    const Entity a = w.scene.pool<Decal>().entities()[0];
    const Entity b = w.scene.pool<Decal>().entities()[1];
    const Vec3 up = normalizedOrZero(transformDirection(w.scene.transform(a).world, Vec3{0, 1, 0}));
    CHECK(near(up.x, 1) && near(up.y, 0) && near(up.z, 0));
    CHECK(w.scene.transform(b).parent == wall && near(translationOf(w.scene.transform(b).world).y, 2) && near(w.scene.get<Decal>(b)->fixed.x, 0.5f));
    for (int i = 0; i < 40; ++i) w.tick();
    CHECK(w.scene.pool<Decal>().size() == 1 && !w.scene.valid(a) && w.scene.valid(b));  // Its life is over.
    const Vec3 flipped = rotate(fromTo(Vec3{0, 1, 0}, Vec3{0, -1, 0}), Vec3{0, 1, 0});
    CHECK(near(flipped.y, -1));
}

void testWater() {
    const TempFolder folder("water");
    folder.write("scripts/swim.lua", R"(
local Swim = {}
function Swim:update(dt) self.entity:move(vec3(0, 0, 0)) self.level = Water.height(0, 0) self.deep = Water.depth(vec3(0, -4, 0)) end
return Swim
)");
    World w;
    w.assets.setRoot(folder.path);
    Scene& s = w.scene;
    const Entity lake = s.create("Lake");
    s.transform(lake).position = Vec3{0, 2, 0};
    s.transform(lake).rotation = fromEuler(Vec3{0, 30, 0});
    Water& water = s.add<Water>(lake);
    water.width = 40;
    water.length = 20;
    s.markDirty(lake);
    s.updateTransforms();
    // The normal and the height belong together.
    float a = 0, b = 0, c = 0;
    Vec3 n;
    CHECK(waterAt(s, 3.7, 4, 3, a, &n) && waterAt(s, 3.7, 4.01f, 3, b) && waterAt(s, 3.7, 4, 3.01f, c));
    CHECK(near((b - a) / 0.01f, -n.x / n.y, 0.06f) && near((c - a) / 0.01f, -n.z / n.y, 0.06f));
    CHECK(std::fabs(a - 2) < water.waveHeight && !waterAt(s, 0, 30, 0, a) && !waterAt(s, 0, 0, 14, a));
    float most = 0;
    for (int i = 0; i < 400; ++i) {
        waterAt(s, i * 0.37, 1, 1, a);
        most = std::max(most, std::fabs(a - 2));
    }
    CHECK(most > water.waveHeight * 0.25f && most < water.waveHeight);

    water.waveHeight = 0;
    box(s, Vec3{0, -5.5f, 0}, Vec3{60, 1, 60}, false);
    const Entity light = box(s, Vec3{-5, 4, 0}, Vec3{1, 1, 1}, true);
    const Entity heavy = box(s, Vec3{5, 4, 0}, Vec3{1, 1, 1}, true);
    s.get<RigidBody>(heavy)->buoyancy = 0.5f;
    const Entity ball = box(s, Vec3{0, 0, 5}, Vec3{1, 1, 1}, true);
    s.get<Collider>(ball)->shape = Collider::Sphere;
    s.get<RigidBody>(ball)->buoyancy = 4;
    const Entity swimmer = s.create("Swimmer");
    s.transform(swimmer).position = Vec3{0, 3, 0};
    s.add<CharacterController>(swimmer);
    s.add<Script>(swimmer).file = "scripts/swim.lua";
    s.markDirty(swimmer);
    w.startPlay();
    for (int i = 0; i < 900; ++i) w.tick();
    const auto y = [&](Entity e) { return translationOf(s.transform(e).world).y; };
    CHECK(near(y(light), 2, 0.05f));
    CHECK(near(y(heavy), -4.5f, 0.05f));
    CHECK(y(ball) > 2.05f && y(ball) < 2.5f);  // Only a quarter of it stays below.
    const float sunk = s.get<CharacterController>(swimmer)->submerged;
    CHECK(sunk > 0.75f && sunk < 0.92f);
    CHECK(near(static_cast<float>(std::atof(w.scripts.evaluate("Scene.find('Swimmer'):script().level").c_str())), 2) && w.scripts.evaluate("Scene.find('Swimmer'):script().deep") == "6.0");
    CHECK(w.scripts.evaluate("Water.height(500, 0) == nil") == "true");
    w.stopPlay();

    // Agents walk around a pond, not through it.
    World v;
    box(v.scene, Vec3{0, -0.5f, 0}, Vec3{20, 1, 20}, false);
    const Entity pond = v.scene.create("Pond");
    v.scene.transform(pond).position = Vec3{0, 1, 0};
    v.scene.add<Water>(pond).width = 6;
    v.scene.get<Water>(pond)->length = 6;
    v.scene.markDirty(pond);
    const Entity area = v.scene.create("Area");
    v.scene.add<NavArea>(area).size = Vec3{20, 6, 20};
    v.scene.updateTransforms();
    NavMap map;
    map.build(v.scene, v.assets, *v.scene.get<NavArea>(area), Vec3{});
    const std::size_t dry = map.spanCount();
    v.scene.get<NavArea>(area)->maxWater = 2;
    map.build(v.scene, v.assets, *v.scene.get<NavArea>(area), Vec3{});
    CHECK(map.spanCount() > dry + 400);
}

void testSequence() {
    const TempFolder folder("sequence");
    folder.write("scripts/film.lua", R"(
local Film = {}
function Film:start() self.heard = "" self.ends = 0 end
function Film:on_sequence(name) self.heard = self.heard .. name .. "@" .. string.format("%.1f", Sequence.time(self.entity) or -1) .. " " end
function Film:on_sequence_end() self.ends = self.ends + 1 end
return Film
)");
    World w;
    w.assets.setRoot(folder.path);
    Scene& s = w.scene;
    const Entity film = s.create("Film");
    s.add<Script>(film).file = "scripts/film.lua";
    const Entity door = s.create("Door", film);
    const Entity lamp = s.create("Lamp");
    s.add<Light>(lamp).intensity = 1;
    const Entity eye = s.create("Eye");
    s.transform(eye).position = Vec3{0, 0, 10};
    s.markDirty(eye);
    s.add<Camera>(eye);
    const Entity other = s.create("Other");
    s.transform(other).position = Vec3{8, 0, 10};
    s.markDirty(other);
    s.add<Camera>(other).primary = false;
    const auto ref = [&](Entity e) { return Json{{"id", uuidToString(s.info(e).uuid)}, {"name", s.info(e).name}}; };
    Sequence& q = s.add<Sequence>(film);
    q.length = 2;
    q.playOnStart = true;
    Json move = ref(door);
    move.update({{"component", "Transform"}, {"field", "position"}, {"keys", {{{"t", 0}, {"v", {0, 0, 0}}, {"ease", "linear"}}, {{"t", 1}, {"v", {4, 0, 0}}}, {{"t", 2}, {"v", {4, 2, 0}}}}}});
    Json turn = ref(door);
    turn.update({{"component", "Transform"}, {"field", "rotation"}, {"keys", {{{"t", 0}, {"v", {0, 0, 0, 1}}, {"ease", "linear"}}, {{"t", 1}, {"v", {0, -0.70710678, 0, -0.70710678}}}}}});
    Json light = ref(lamp);
    light.update({{"component", "Light"}, {"field", "intensity"}, {"keys", {{{"t", 0}, {"v", 1}, {"ease", "hold"}}, {{"t", 1}, {"v", 5}}}}});
    Json hide = ref(lamp);
    hide.update({{"component", "Entity"}, {"field", "active"}, {"keys", {{{"t", 0}, {"v", true}}, {{"t", 1.5}, {"v", false}}}}});
    Json cut = ref(other);
    cut.update({{"t", 1.0}, {"blend", 0.5}});
    q.tracks = Json::array({move, turn, light, hide, {{"kind", "camera"}, {"keys", {cut}}}, {{"kind", "event"}, {"keys", {{{"t", 0}, {"v", "begin"}}, {{"t", 1.25}, {"v", "bang"}}}}}, {{"kind", "text"}, {"keys", {{{"t", 0.5}, {"v", "Hello"}, {"length", 0.25}}}}}});
    s.updateTransforms();
    const Json saved = s.save();
    CHECK(saved["entities"][0]["components"]["Sequence"]["tracks"].size() == 7);

    w.startPlay();
    const auto run = [&](int ticks) {
        for (int i = 0; i < ticks; ++i) w.tick();
    };
    run(1);
    CHECK(near(s.transform(door).position.x, 0) && w.sequences.shot.active == false);
    run(30);
    CHECK(near(s.transform(door).position.x, 2, 1e-2f) && near(std::fabs(toEuler(s.transform(door).rotation).y), 45, 1) && near(s.get<Light>(lamp)->intensity, 1));
    CHECK(!w.ui.empty() && w.ui.back().text == "Hello");
    run(31);
    CHECK(near(s.get<Light>(lamp)->intensity, 5) && w.ui.empty());
    run(14);
    CameraView view;
    CHECK(w.activeCamera(view) && near(view.position.x, 4, 0.05f));  // Half way from one camera to the other.
    run(30);
    CHECK(w.activeCamera(view) && near(view.position.x, 8) && !s.info(lamp).active);
    run(20);
    CHECK(near(s.transform(door).position.y, 2) && w.activeCamera(view) && near(view.position.x, 0));
    CHECK(w.scripts.evaluate("Scene.find('Film'):script().heard") == "begin@0.0 bang@1.3 ");
    CHECK(w.scripts.evaluate("Scene.find('Film'):script().ends") == "1" && w.scripts.evaluate("Sequence.time(Scene.find('Film')) == nil") == "true");

    // Skipping leaves everything as the end would, and tells the script what it missed.
    s.transform(door).position = Vec3{};
    s.setActive(lamp, true);
    w.scripts.evaluate("Sequence.play(Scene.find('Film'), 0.5)");
    run(5);
    w.scripts.evaluate("Sequence.skip(Scene.find('Film'))");
    run(2);
    CHECK(near(s.transform(door).position.y, 2) && !s.info(lamp).active && w.scripts.evaluate("Scene.find('Film'):script().ends") == "2");
    CHECK(w.scripts.evaluate("#Scene.find('Film'):script().heard") == std::to_string(std::string("begin@0.0 bang@1.3 bang@-1.0 ").size()));
    w.stopPlay();

    // A copy moves its own door.
    s.load(saved);
    const Entity twin = s.loadSubtree(s.saveSubtree(s.find("Film")));
    const SequenceTracks tracks = SequenceTracks::read(s, twin);
    CHECK(tracks.tracks[0].target != kNoEntity && s.transform(tracks.tracks[0].target).parent == twin && tracks.tracks[2].target == s.find("Lamp"));

    // Values that turn back do not swing past their keys.
    float most = 0;
    for (float t = 0; t < 2; t += 0.01f) most = std::max(most, sampleKeys(tracks.tracks[0], t).x);
    CHECK(most < 4.0001f);
}

void testNavigation() {
    const TempFolder folder("navigation");
    World w;
    w.assets.setRoot(folder.path);
    Scene& s = w.scene;
    const auto wall = [&](const Vec3& at, const Vec3& size, const Vec3& turn = {}) {
        const Entity e = box(s, at, size, false);
        s.transform(e).rotation = fromEuler(turn);
        return e;
    };
    // Two rooms with a door, a table to go around, a ramp to an upper floor above the first room, and an island.
    wall({0, -0.5f, 0}, {40, 1, 40});
    wall({0, 1.5f, -11}, {0.1f, 3, 18});  // Thinner than a cell. The door is from z -2 to 2.
    wall({0, 1.5f, 11}, {0.1f, 3, 18});
    const Entity table = wall({-6, 0.5f, 0}, {4, 1, 4});
    wall({12, 2.9f, -10}, {10, 0.2f, 10});                 // Floor at 3, with room below.
    wall({12, 1.4f, 0.55f}, {3, 0.2f, 11.61f}, {15, 0, 0});  // From 0 at z 6 to 3 at z -5.
    wall({40, -0.5f, 0}, {6, 1, 6});
    const Entity area = s.create("Navigation");
    s.add<NavArea>(area).size = Vec3{90, 20, 50};
    const Json saved = s.save();
    w.startPlay();
    NavMap& map = w.navigation.map;
    CHECK(map.spanCount() > 20000 && map.buildMs() < 2000);
    const auto valid = [&](const std::vector<Vec3>& path) {
        Vec3 on = path[0];
        for (std::size_t i = 1; i < path.size(); ++i) {
            for (float t = 0; t <= 1; t += 0.02f) {
                Vec3 p = path[i - 1] + (path[i] - path[i - 1]) * t;
                p.y = on.y;  // The path is straight from above only.
                if (!map.nearest(p, 0.8f, on)) return false;
                // Nothing solid at the height of the chest.
                std::vector<Entity> near;
                w.physics.overlapSphere(on + Vec3{0, 1, 0}, 0.25f, near);
                if (!near.empty()) return false;
            }
        }
        return true;
    };
    const auto lengthOf = [](const std::vector<Vec3>& path) {
        float sum = 0;
        for (std::size_t i = 1; i < path.size(); ++i) sum += length(path[i] - path[i - 1]);
        return sum;
    };
    std::vector<Vec3> path;
    bool complete = false;
    CHECK(map.path({-12, 0, -12}, {-3, 0, -14}, path, &complete) && complete && path.size() == 2);
    CHECK(map.path({-3, 0, -12}, {3, 0, -12}, path, &complete) && complete && valid(path));
    CHECK(path.size() >= 3 && lengthOf(path) > 20 && lengthOf(path) < 24);  // Through the door.
    CHECK(map.path({-12, 0, 0}, {-1, 0, 0}, path, &complete) && complete && valid(path) && lengthOf(path) < 13.6f);
    CHECK(map.path({12, 0, -12}, {12, 3, -12}, path, &complete) && complete && valid(path) && path.size() > 3);  // Up, from right below.
    CHECK(near(path.back().y, 3, 0.05f) && lengthOf(path) > 25);
    CHECK(map.path({10, 0, 10}, {40, 0, 0}, path, &complete) && !complete && path.back().x > 19 && path.back().x < 20);
    CHECK(!map.path({0, 0, 200}, {0, 0, 0}, path));
    CHECK(!map.clear({-3, 0, -12}, {3, 0, -12}) && map.clear({-3, 0, 0}, {3, 0, 0}));
    for (std::uint64_t i = 0; i < 50; ++i) {
        Vec3 p;
        CHECK(map.randomPoint({-10, 0, 10}, 8, i, p) && length(p - Vec3{-10, 0, 10}) < 11);
    }
    // Far targets are reached leg by leg.
    {
        World far;
        box(far.scene, Vec3{0, -0.5f, 0}, Vec3{300, 1, 300}, false);
        for (int i = 0; i < 12; ++i) box(far.scene, Vec3{i % 2 == 0 ? 20.0f : -20.0f, 1.5f, static_cast<float>(i) * 20 - 110}, Vec3{260, 3, 1}, false);
        far.scene.add<NavArea>(far.scene.create("Navigation")).size = Vec3{300, 10, 300};
        const Entity e = far.scene.create("Agent");
        far.scene.transform(e).position = Vec3{0, 0, -140};
        far.scene.add<NavAgent>(e).speed = 40;
        far.scene.get<NavAgent>(e)->acceleration = 400;
        far.startPlay();
        std::vector<Vec3> all;
        bool partial = false;
        bool reach = false;
        CHECK(far.navigation.map.path({0, 0, -140}, {0, 0, 140}, all, &reach) && reach && length(all.back() - Vec3{0, 0, 140}) < 0.3f);
        const float whole = lengthOf(all);
        CHECK(far.navigation.map.path({0, 0, -140}, {0, 0, 140}, all, &reach, &partial) && reach && partial);
        CHECK(far.navigation.send(far.scene, e, Vec3{0, 0, 140}));
        int ticks = 0;
        while (ticks < 6000 && far.scene.get<NavAgent>(e)->state != NavAgent::Arrived) {
            far.navigation.update(far.scene, far.physics, World::kTick);
            ++ticks;
        }
        printf("far: %.0f m, walked %.0f m\n", static_cast<double>(whole), ticks / 60.0 * 40);
        CHECK(static_cast<float>(ticks) / 60.0f * 40 < whole * 1.15f && length(translationOf(far.scene.transform(e).world) - Vec3{0, 0, 140}) < 1.5f);
    }
    // A closed door closes the way, for a while.
    const Entity door = wall({0, 1.5f, 0}, {0.3f, 3, 5});
    w.navigation.rebuild(s, w.assets, {-1, 0, -3}, {1, 3, 3});
    CHECK(map.path({-3, 0, -12}, {3, 0, -12}, path, &complete) && !complete);
    s.destroy(door);
    w.navigation.rebuild(s, w.assets, {-1, 0, -3}, {1, 3, 3});
    CHECK(map.path({-3, 0, -12}, {3, 0, -12}, path, &complete) && complete);
    s.destroy(table);
    w.navigation.rebuild(s, w.assets, {-9, 0, -3}, {-3, 3, 3});
    CHECK(map.clear({-12, 0, 0}, {-1, 0, 0}));
    w.stopPlay();
    CHECK(map.empty());

    // A crowd changes rooms through the door. Everyone arrives, nobody walks through a wall or another one,
    // and it happens the same way every time.
    folder.write("walker.lua", "local W = {}\nfunction W:start() self.entity:go_to(self.goal) end\nfunction W:on_arrive(complete) self.arrived = complete end\nreturn W\n");
    std::vector<Vec3> ends;
    for (int run = 0; run < 2; ++run) {
        s.load(saved);
        std::vector<Entity> crowd;
        for (int i = 0; i < 40; ++i) {
            const bool left = i % 2 == 0;
            const Entity e = s.create("Agent");
            s.transform(e).position = Vec3{(left ? -5.0f : 5.0f) + static_cast<float>(i / 2 % 4) * (left ? -1.2f : 1.2f), 0.91f, 8.0f + static_cast<float>(i / 8) * 1.5f};
            s.add<NavAgent>(e);
            if (i % 4 < 2) s.add<CharacterController>(e);
            crowd.push_back(e);
        }
        w.startPlay();
        for (std::size_t i = 0; i < crowd.size(); ++i) {
            const Vec3 at = s.transform(crowd[i]).position;
            CHECK(w.navigation.send(s, crowd[i], Vec3{-at.x, 0, -at.z}));
        }
        float closest = 100;
        double worst = 0;
        for (int t = 0; t < 1500; ++t) {
            const auto begin = std::chrono::steady_clock::now();
            w.navigation.update(s, w.physics, World::kTick);
            worst = std::max(worst, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count());
            for (std::size_t a = 0; a < crowd.size(); ++a) {
                const Vec3 p = translationOf(s.transform(crowd[a]).world);
                CHECK(std::fabs(p.x) > 0.15f || std::fabs(p.z) < 2.0f);
                for (std::size_t b = 0; b < a; ++b) closest = std::min(closest, length(p - translationOf(s.transform(crowd[b]).world)));
            }
        }
        int arrived = 0;
        for (const Entity e : crowd) arrived += s.get<NavAgent>(e)->state == NavAgent::Arrived ? 1 : 0;
        printf("crowd: %d arrived, closest %.2f m, slowest tick %.2f ms, map %.1f ms\n", arrived, static_cast<double>(closest), worst, map.buildMs());
        CHECK(arrived == 40 && closest > 0.35f);
        for (std::size_t i = 0; i < crowd.size(); ++i) {
            const Vec3 p = translationOf(s.transform(crowd[i]).world);
            if (run == 0) ends.push_back(p);
            else CHECK(p.x == ends[i].x && p.y == ends[i].y && p.z == ends[i].z);
        }
        w.stopPlay();
    }
}

// The same bits on every computer. Should this number ever change, then so has the protocol for playing together, and
// old recordings no longer fit.
void testCalc() {
    std::uint64_t all = 14695981039346656037ull;
    const auto take = [&](double v) {
        const std::uint64_t bits = std::isnan(v) ? 1 : std::bit_cast<std::uint64_t>(v);
        all = (all ^ bits) * 1099511628211ull;
        all ^= all >> 29;
    };
    std::mt19937_64 random(7);
    const auto between = [&](double a, double b) { return a + (b - a) * (static_cast<double>(random() >> 11) * 0x1p-53); };
    double worst = 0;
    const auto compare = [&](double ours, double system) {
        take(ours);
        if (std::isfinite(system) && std::fabs(system) > 1e-290) worst = std::max(worst, std::fabs(ours / system - 1));
    };
    for (int i = 0; i < 20000; ++i) {
        const double a = between(-20, 20), b = between(-1e7, 1e7), unit = between(-1, 1), plus = calc::exp(between(-30, 30));
        compare(calc::sin(a), std::sin(a));
        compare(calc::cos(a), std::cos(a));
        compare(calc::tan(a), std::tan(a));
        compare(calc::sin(b), std::sin(b));
        compare(calc::cos(b), std::cos(b));
        compare(calc::atan(a), std::atan(a));
        compare(calc::atan2(a, b), std::atan2(a, b));
        compare(calc::asin(unit), std::asin(unit));
        compare(calc::acos(unit), std::acos(unit));
        compare(calc::exp(a), std::exp(a));
        compare(calc::log(plus), std::log(plus));
        compare(calc::log2(plus), std::log2(plus));
        compare(calc::log10(plus), std::log10(plus));
        compare(calc::pow(plus, a), std::pow(plus, a));
        compare(calc::hypot(a, b), std::hypot(a, b));
        take(calc::pow(static_cast<float>(plus), static_cast<float>(unit)));
        take(calc::sin(static_cast<float>(a)));
    }
    std::printf("  at most %.1f units of the last digit from the system, all together %016llx\n", worst * 0x1p53, static_cast<unsigned long long>(all));
#ifdef __GLIBC__
    CHECK(worst < 1e-15);  // Others are not that good themselves.
#endif
    CHECK(all == 0xfdc7e24bbcc1210full);
    CHECK(calc::pow(10.0, 3.0) == 1000 && calc::pow(2.0, -3.0) == 0.125 && calc::pow(9.0, 0.5) == 3 && calc::pow(-2.0, 3.0) == -8 && calc::pow(10.0f, 2.0f) == 100.0f);
    CHECK(calc::log10(1000.0) == 3 && calc::log2(8.0) == 3 && calc::exp(0.0) == 1 && calc::cos(0.0) == 1 && calc::acos(1.0) == 0);
    CHECK(std::isnan(calc::acos(1.5)) && std::isnan(calc::pow(-2.0, 0.5)) && std::isnan(calc::log(-1.0)) && std::isinf(calc::log(0.0)) && calc::atan2(0.0, -1.0) > 3.14);
}

const std::pair<const char*, void (*)()> kTests[] = {{"scene", testScene}, {"prefabs", testPrefabs}, {"serialization", testSerialization}, {"physics", testPhysics}, {"characters", testCharacters}, {"mesh_colliders", testMeshColliders}, {"animation", testAnimation}, {"animation_graph", testAnimationGraph}, {"terrain", testTerrain}, {"scatter", testScatter}, {"decals", testDecals}, {"water", testWater}, {"sequence", testSequence}, {"ragdoll", testRagdoll}, {"limbs", testLimbs}, {"crowd", testCrowd}, {"body_tree", testBodyTree}, {"body_changes", testBodyChanges}, {"zones", testZones}, {"large_scene", testLargeScene}, {"json_packer", testJsonPacker}, {"stages", testStages}, {"particles", testParticles},
    {"calc", testCalc},
    {"material_graph", testMaterialGraph}, {"sculpting", testSculpting}, {"flow", testFlow}, {"unwrapping", testUnwrapping}, {"shape_bones", testShapeBones}, {"text_field", testTextField}, {"bending_lods", testBendingLods}, {"shapes", testShapes}, {"paths", testPaths}, {"navigation_start", testNavigationStart}, {"secret", testSecret}, {"together", testTogether}, {"prediction", testPrediction}, {"fair_aim", testFairAim}, {"lobby", testLobby}, {"strangers", testStrangers}, {"relay", testRelay}, {"heap", testHeap}, {"tape", testTape}, {"world_state", testWorldState}, {"lua_order", testLuaOrder}, {"island_game", testIslandGame}, {"navigation", testNavigation}, {"joints", testJoints}, {"audio", testAudio}, {"acoustics", testAcoustics}, {"scripts", testScripts}, {"script_budget", testScriptBudget}, {"script_kit", testScriptKit}, {"assets", testAssets}, {"textures", testTextures}, {"import", testImport}, {"blender_import", testBlenderImport}, {"model_export", testModelExport}, {"shape_keys", testShapeKeys}, {"compressed_models", testCompressedModels}, {"import_hash", testHash}, {"jobs", testJobs},
                                                     {"render_graph", testRenderGraph}, {"audit", testAudit}, {"determinism", testDeterminism}, {"frame_rate", testFrameRate}};

}  // namespace

int main(int argc, char** argv) {
    bool found = false;
    for (const auto& [name, run] : kTests) {
        if (argc > 1 && std::strcmp(argv[1], name) != 0) continue;
        found = true;
        const int before = failures;
        run();
        std::printf("%-14s %s\n", name, failures == before ? "ok" : "FAILED");
        std::fflush(stdout);
    }
    return found && failures == 0 ? 0 : 1;
}
