// Opens .blend files: Blender itself, without its window, turns them into .glb files next to them.
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#include "editor/Editor.h"
#include "engine/core/Log.h"

namespace fs = std::filesystem;

namespace orange {
namespace {

// Modifiers are applied here and not by the exporter, which would drop shape keys and with them all other objects' too.
const char* const kConvert = R"PY(
import sys, bpy
out = sys.argv[sys.argv.index("--") + 1]
if bpy.context.object and bpy.context.object.mode != "OBJECT":
    bpy.ops.object.mode_set(mode="OBJECT")
done = {}
for o in list(bpy.context.scene.objects):
    if o.type != "MESH" or o.data.shape_keys or not any(m.type != "ARMATURE" and m.show_viewport for m in o.modifiers):
        continue
    bends = [m for m in o.modifiers if m.type == "ARMATURE" and m.show_viewport]
    for m in bends:
        m.show_viewport = False
    graph = bpy.context.evaluated_depsgraph_get()
    mesh = bpy.data.meshes.new_from_object(o.evaluated_get(graph), preserve_all_data_layers=True, depsgraph=graph)
    name = o.data.name
    done.setdefault(name, []).append((o, mesh, bends))
for name, all in done.items():
    for o, mesh, bends in all:
        old = o.data
        o.data = mesh
        if old.users == 0:
            old.name = name + " before"
        mesh.name = name if len(all) == 1 else o.name
        for m in list(o.modifiers):
            if m.type != "ARMATURE":
                o.modifiers.remove(m)
        for m in bends:
            m.show_viewport = True
known = bpy.ops.export_scene.gltf.get_rna_type().properties.keys()
wanted = dict(export_format="GLB", use_renderable=True, export_yup=True, export_lights=True, export_cameras=True,
              export_morph=True, export_skins=True, export_animations=True, export_try_sparse_sk=False)
bpy.ops.export_scene.gltf(filepath=out, **{k: v for k, v in wanted.items() if k in known})
)PY";

std::string findBlender() {
    std::vector<fs::path> places;
    if (const char* own = std::getenv("ORANGE_BLENDER"); own != nullptr) places.emplace_back(own);
    if (const char* path = std::getenv("PATH"); path != nullptr) {
        std::stringstream list(path);
        for (std::string folder; std::getline(list, folder, ':');) {
            if (!folder.empty()) places.emplace_back(fs::path(folder) / "blender");
        }
    }
    if (const char* home = std::getenv("HOME"); home != nullptr) places.emplace_back(fs::path(home) / ".local/bin/blender");
    for (const char* other : {"/usr/bin/blender", "/usr/local/bin/blender", "/opt/blender/blender", "/snap/bin/blender", "/var/lib/flatpak/exports/bin/org.blender.Blender"}) places.emplace_back(other);
    for (const fs::path& p : places) {
        std::error_code ec;
        if (fs::is_regular_file(p, ec) && access(p.c_str(), X_OK) == 0) return p.string();
    }
    return {};
}

int start(std::vector<std::string> words, const std::string& log) {
    std::vector<char*> raw;
    for (std::string& w : words) raw.push_back(w.data());
    raw.push_back(nullptr);
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    if (!log.empty()) {
        posix_spawn_file_actions_addopen(&files, STDOUT_FILENO, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        posix_spawn_file_actions_adddup2(&files, STDOUT_FILENO, STDERR_FILENO);
    }
    pid_t id = 0;
    const int error = posix_spawn(&id, words[0].c_str(), &files, nullptr, raw.data(), environ);
    posix_spawn_file_actions_destroy(&files);
    if (error != 0) ORANGE_ERROR("Cannot start %s: %s", words[0].c_str(), std::strerror(error));
    return error == 0 ? id : 0;
}

// Older than everything if it does not exist. Zero is a day in the future here.
fs::file_time_type timeOf(const fs::path& file) {
    std::error_code ec;
    const auto t = fs::last_write_time(file, ec);
    return ec ? fs::file_time_type::min() : t;
}

}  // namespace

// Remembers the .blend files that were converted before, so that saving in Blender is enough to update them.
void Editor::findBlends() {
    blends_.clear();
    std::error_code ec;
    for (fs::recursive_directory_iterator it(project_.root, fs::directory_options::skip_permission_denied, ec), end; it != end && !ec; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (it->is_directory(ec)) {
            if (name == "build" || name[0] == '.') it.disable_recursion_pending();
        } else if (it->path().extension() == ".blend" && fs::exists(it->path().string() + ".glb", ec)) {
            blends_[it->path().lexically_relative(project_.root).generic_string()];
        }
    }
}

// The model made of a .blend file, or nothing while it is being made, which ends with the call.
std::string Editor::blendModel(const std::string& name, std::function<void()> then) {
    const fs::path file = project_.root / name;
    const std::string made = name + ".glb";
    Blend& b = blends_[name];
    if (timeOf(project_.root / made) >= timeOf(file) && fs::exists(project_.root / made)) return made;
    if (then) b.waiting.push_back(std::move(then));
    if (b.process == 0) b.reading = {};  // Whoever asks again gets another try.
    pollBlends();
    return {};
}

void Editor::pollBlends() {
    for (auto& [name, b] : blends_) {
        const fs::path file = project_.root / name;
        const fs::path made = file.string() + ".glb";
        const fs::path fresh = project_.root / ".blender" / (std::to_string(std::hash<std::string>{}(name)) + ".glb");
        const std::string log = fresh.string() + ".log";
        std::error_code ec;
        if (b.process != 0) {
            int status = 0;
            if (waitpid(b.process, &status, WNOHANG) == 0) continue;
            b.process = 0;
            if (WIFEXITED(status) && WEXITSTATUS(status) == 0 && fs::file_size(fresh, ec) > 0 && !ec) {
                // As old as what was read. If the .blend file was saved meanwhile, it is newer and read again.
                fs::last_write_time(fresh, b.reading, ec);
                fs::rename(fresh, made, ec);
                fs::remove(log, ec);
                ORANGE_INFO("Converted %s", name.c_str());
            } else {
                std::ifstream in(log);
                std::string line;
                std::string why;
                while (std::getline(in, line)) {
                    if (line.find("Error") != std::string::npos || line.find("error") != std::string::npos) why = line;
                }
                ORANGE_ERROR("Blender cannot convert %s: %s", name.c_str(), why.empty() ? log.c_str() : why.c_str());
                b.waiting.clear();
            }
            continue;
        }
        const auto saved = timeOf(file);
        if (saved == fs::file_time_type::min()) continue;
        if (timeOf(made) >= saved) {
            for (std::function<void()>& next : std::exchange(b.waiting, {})) deferred_.push_back(std::move(next));
            continue;
        }
        if (b.reading == saved) continue;  // Did not work, and is still the same.
        const std::string program = findBlender();
        b.reading = saved;
        if (program.empty()) {
            ORANGE_ERROR("%s needs Blender, which was not found. Install it, or name its program in ORANGE_BLENDER", name.c_str());
            b.waiting.clear();
            continue;
        }
        fs::create_directories(fresh.parent_path(), ec);
        fs::remove(fresh, ec);
        // Scripts inside of the file are not run.
        b.process = start({program, "--background", "--factory-startup", "--disable-autoexec", "--python-exit-code", "1", file.string(), "--python-expr", kConvert, "--", fresh.string()}, log);
        if (b.process != 0) ORANGE_INFO("Blender reads %s", name.c_str());
    }
}

void Editor::openBlender(const std::string& name) {
    const std::string program = findBlender();
    if (program.empty()) {
        ORANGE_ERROR("Blender was not found. Install it, or name its program in ORANGE_BLENDER");
        return;
    }
    blends_[name];  // From now on, saving there updates it here.
    if (const int id = start({program, (project_.root / name).string()}, {}); id != 0) games_.push_back(id);
}

}  // namespace orange
