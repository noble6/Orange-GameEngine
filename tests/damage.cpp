// Damages the files of a project in many ways and loads and plays the result. Nothing may crash, hang or read memory
// that is not its own, so this says most when it is built with the address sanitizer.
// orange_damage PROJECT ROUNDS [FIRST]
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

#include "engine/core/Log.h"
#include "engine/runtime/Project.h"
#include "engine/runtime/SceneAudit.h"
#include "engine/runtime/Tape.h"
#include "engine/runtime/World.h"

namespace fs = std::filesystem;
using namespace orange;

namespace {

std::string read(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Something else in the place of one value somewhere in the file.
void damageValue(Json& j, std::mt19937& random) {
    Json* at = &j;
    while (at->is_structured() && !at->empty() && random() % 12 != 0) {
        const std::size_t k = random() % at->size();
        if (at->is_array()) at = &(*at)[k];
        else at = &std::next(at->begin(), static_cast<std::ptrdiff_t>(k)).value();
    }
    static const Json values[] = {nullptr, true, 0, -1, 1, 1e30, -1e30, 1e-30, 2147483647, -2147483648ll, 4294967296ll, 18446744073709551615ull, 0.5, 65, 1000000, "", "x", "builtin:cube", "../../../etc/passwd", "0000000000000001", Json::array(), Json::object(), {1, 2}, {nullptr, "a", 3}, {{"x", 1}}, {1e38, 1e38, 1e38, 1e38}, {0, 0, 0, 0}};
    const Json& value = values[random() % std::size(values)];
    if (at->is_array() && random() % 4 == 0) at->push_back(value);
    else *at = value;
}

void damageBytes(std::string& bytes, std::mt19937& random) {
    if (bytes.empty()) return;
    const auto place = [&] { return random() % 3 == 0 ? random() % std::min<std::size_t>(bytes.size(), 200) : random() % bytes.size(); };
    switch (random() % 5) {
        case 0: bytes.resize(place()); break;
        case 1: bytes.insert(place(), std::string(1 + random() % 64, static_cast<char>(random()))); break;
        case 2: bytes.erase(place(), 1 + random() % 64); break;
        default:
            for (std::size_t n = 1 + random() % 8; n > 0; --n) {
                static const unsigned char edges[] = {0, 1, 127, 128, 255};
                bytes[place()] = static_cast<char>(random() % 2 == 0 ? edges[random() % 5] : random() & 255);
            }
    }
}

void use(const fs::path& root) {
    Project project;
    if (!project.load(root)) return;
    World w;
    w.assets.setRoot(root);
    w.audio.load(project.audio);
    w.input.setActions(project.input);
    std::error_code ec;
    for (const char* name : {"scenes/main.scene", "scenes/game.scene", "scenes/island.scene"}) {
        if (!fs::exists(root / name, ec) || !w.scene.loadFile((root / name).string())) continue;
        w.frame(0.016f);
        auditScene(w.scene, w.assets, false);
        const Json saved = w.scene.save();
        w.startPlay(1);
        for (int i = 0; i < 5; ++i) w.tick();
        w.stopPlay();
        w.scene.load(saved);
    }
    for (fs::recursive_directory_iterator it(root, ec), end; it != end; it.increment(ec)) {
        const std::string kind = it->path().extension().string();
        const std::string name = fs::relative(it->path(), root, ec).generic_string();
        if (kind == ".glb" || kind == ".gltf" || kind == ".obj") {
            w.assets.importModel(name);
            w.assets.rig(name);
            w.assets.collision(name + "#mesh0.0");
        }
        if (kind == ".shape" && w.assets.mesh(name) > 0) w.assets.collision(name);
        if (kind == ".png" || kind == ".jpg" || kind == ".tga") w.assets.texture(name, true);
        if (kind == ".mat") w.assets.material(name);
        if (kind == ".ogg" || kind == ".wav" || kind == ".sfx") w.audio.play(name, {});
    }
    w.assets.finish();
    w.audio.finishLoading();
    std::vector<float> sound(2 * 512);
    for (int i = 0; i < 40; ++i) w.audio.mix(sound.data(), 512);
}

// Recordings and saved progress are passed around between people as well.
void makeRecording(const fs::path& root, const fs::path& tapeFile, const fs::path& saveFile) {
    Project project;
    project.load(root);
    World w;
    w.assets.setRoot(root);
    w.input.setActions(project.input);
    if (!w.scene.loadFile((root / project.startScene).string())) return;
    w.saves.open(saveFile.string());
    Tape tape;
    tape.record(w, 1);
    for (int i = 0; i < 90; ++i) {
        w.input.setKey(Input::scancode(i % 20 < 10 ? "W" : "D"), i % 3 != 0);
        w.input.addMouse(static_cast<float>(i % 7), 1);
        if (i % 30 == 0) w.input.type("text");
        w.tick();
    }
    tape.save(tapeFile.string());
    tape.eject(w);
    w.stopPlay();
    std::ofstream(saveFile) << R"({"address": "host", "level": 3, "best": {"time": 12.5, "names": ["a", "b"]}})";
}

void useRecording(const fs::path& root, const fs::path& tapeFile, const fs::path& saveFile) {
    World w;
    w.assets.setRoot(root);
    w.saves.open(saveFile.string());
    Tape tape;
    if (!tape.load(tapeFile.string())) return;
    tape.rewind(w);
    for (int i = 0; i < 100; ++i) w.tick();
    tape.eject(w);
    w.stopPlay();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const fs::path source = argv[1];
    const unsigned rounds = static_cast<unsigned>(std::atoi(argv[2]));
    const unsigned first = argc > 3 ? static_cast<unsigned>(std::atoi(argv[3])) : 0;
    const fs::path root = fs::temp_directory_path() / ("orange_damage_" + std::to_string(std::random_device{}()));
    fs::copy(source, root, fs::copy_options::recursive);
    {
        PolyRecipe recipe;
        recipe.kind = PolyRecipe::Cylinder;
        ShapeAsset shape;
        shape.mesh = make(recipe);
        shape.mesh.faces[0].slot = 1;
        shape.materials = {"builtin:grid"};
        fs::create_directories(root / "shapes");
        shape.write(root / "shapes/round.shape");
    }
    std::vector<fs::path> files;
    for (const fs::directory_entry& e : fs::recursive_directory_iterator(root)) {
        const std::string kind = e.path().extension().string();
        if (e.is_regular_file() && kind != ".lua") files.push_back(e.path());
    }
    std::sort(files.begin(), files.end());
    std::vector<fs::path> kinds;
    for (const fs::path& f : files) kinds.push_back(f.extension());
    std::sort(kinds.begin(), kinds.end());
    kinds.erase(std::unique(kinds.begin(), kinds.end()), kinds.end());
    const fs::path tapeFile = root / "session.tape";
    const fs::path saveFile = root / "progress.json";
    makeRecording(root, tapeFile, saveFile);
    double slowest = 0;
    for (unsigned round = first; round < first + rounds; ++round) {
        std::mt19937 random(round * 7919u + 1);
        if (round % 8 == 7) {
            const fs::path& file = random() % 4 == 0 ? saveFile : tapeFile;
            const std::string good = read(file);
            std::string bad = good;
            // Most of a recording is its scene, so half of the damage is aimed at what comes after that.
            const std::size_t ticks = good.find('\n', 7);
            Json head = file == tapeFile && ticks != std::string::npos ? Json::parse(good.substr(7, ticks - 7), nullptr, false) : Json();
            if (head.is_object() && random() % 3 == 0) {
                // The few values besides the scene, or anything in it.
                if (random() % 2 == 0) damageValue(head, random);
                else damageValue(std::next(head.begin(), static_cast<std::ptrdiff_t>(random() % head.size())).value(), random);
                bad = good.substr(0, 7) + head.dump() + good.substr(ticks);
            } else if (file == tapeFile && ticks != std::string::npos && random() % 2 == 0) {
                std::string end = good.substr(ticks + 1);
                damageBytes(end, random);
                bad = good.substr(0, ticks + 1) + end;
            } else {
                damageBytes(bad, random);
            }
            std::ofstream(file, std::ios::binary) << bad;
            std::fprintf(stdout, "round %u: %s\n", round, file.filename().string().c_str());
            std::fflush(stdout);
            useRecording(root, tapeFile, saveFile);
            std::ofstream(file, std::ios::binary) << good;
            continue;
        }
        // Every kind of file gets its turn, however many there are of it. Scenes are most of what can go wrong.
        std::vector<fs::path> same;
        const fs::path kind = random() % 4 == 0 ? fs::path(".scene") : kinds[random() % kinds.size()];
        for (const fs::path& f : files) {
            if (f.extension() == kind) same.push_back(f);
        }
        const fs::path file = same[random() % same.size()];
        const std::string good = read(file);
        std::string bad = good;
        Json json = Json::parse(good, nullptr, false);
        if (json.is_structured() && random() % 4 != 0) {
            for (std::size_t n = 1 + random() % 6; n > 0; --n) damageValue(json, random);
            bad = json.dump();
        } else {
            damageBytes(bad, random);
        }
        std::ofstream(file, std::ios::binary) << bad;
        // The last line of a run that crashed says what to repeat.
        std::fprintf(stdout, "round %u: %s\n", round, fs::relative(file, root).string().c_str());
        std::fflush(stdout);
        const auto started = std::chrono::steady_clock::now();
        use(root);
        slowest = std::max(slowest, std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
        std::ofstream(file, std::ios::binary) << good;
    }
    std::error_code ec;
    fs::remove_all(root, ec);
    std::printf("%u damaged projects, the slowest took %.1f s\n", rounds, slowest);
    return 0;
}
