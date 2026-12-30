// Engine tests that need no GPU. Run one with "orange_tests <name>", all of them without arguments.
#include <stb_image_write.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>

#include "engine/core/Log.h"
#include "engine/graphics/RenderGraph.h"
#include "engine/runtime/Project.h"
#include "engine/runtime/World.h"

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

Entity box(Scene& s, const Vec3& position, const Vec3& scale, bool dynamic) {
    const Entity e = s.create("Box");
    s.transform(e).position = position;
    s.transform(e).scale = scale;
    s.add<Collider>(e);
    if (dynamic) s.add<RigidBody>(e);
    s.markDirty(e);
    return e;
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

const std::pair<const char*, void (*)()> kTests[] = {{"scene", testScene}, {"serialization", testSerialization}, {"physics", testPhysics}, {"characters", testCharacters}, {"scripts", testScripts}, {"assets", testAssets}, {"textures", testTextures},
                                                     {"render_graph", testRenderGraph}, {"determinism", testDeterminism}, {"frame_rate", testFrameRate}};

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
