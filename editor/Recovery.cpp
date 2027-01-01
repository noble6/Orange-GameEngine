// Keeps unsaved work outside of the project, so that it survives a crash. Every minute if something changed, and always
// before a game starts, as scripts are what brings an editor down most easily. Saving or closing the editor the normal way
// removes it. What is left when a project is opened was lost, and is offered.

#include <signal.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>

#include "editor/Editor.h"
#include "engine/assets/ImportCache.h"
#include "engine/core/Jobs.h"
#include "engine/core/Log.h"

namespace orange {
namespace fs = std::filesystem;

namespace {

double seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Another one each time the computer starts. Process ids are only good until then.
std::string bootId() {
    std::ifstream in("/proc/sys/kernel/random/boot_id");
    std::string id;
    in >> id;
    return id;
}

}  // namespace

std::string Editor::recoveryBase() const {
    if (settingsDirectory_.empty() || project_.root.empty()) return {};
    std::error_code ec;
    const std::string root = fs::weakly_canonical(project_.root, ec).string();
    return settingsDirectory_ + "recovery/" + uuidToString(ImportCache::hash(root.data(), root.size()));
}

void Editor::keepWork(const Json* scene) {
    if (kept_ != nullptr || recoveryBase().empty()) return;  // An offer is still open.
    if (scene == nullptr) {
        if (playing() || editing_) return;
        if (undo_.size() == savedAt_) {
            if (hasKept_) forgetWork();
            return;
        }
        if (seconds() < nextKeep_) return;
    }
    const std::pair<std::uint64_t, std::size_t> state{edits_, undo_.size()};
    if (undo_.size() == savedAt_ || (hasKept_ && state == keptState_)) return;
    const double started = seconds();
    keptState_ = state;
    hasKept_ = true;
    const std::string base = recoveryBase();
    std::error_code ec;
    fs::create_directories(fs::path(base).parent_path(), ec);
    Json j{{"scene", scenePath_}, {"time", static_cast<std::int64_t>(std::time(nullptr))}, {"process", static_cast<int>(getpid())}, {"boot", bootId()}, {"terrains", Json::array()}, {"shapes", Json::array()}};
    for (const std::string& name : dirtyTerrains_) {
        const TerrainAsset* t = world_.assets.terrain(name);
        const std::string file = base + "-" + std::to_string(j["terrains"].size()) + ".terrain";
        if (t != nullptr && t->write(file)) j["terrains"].push_back({{"name", name}, {"file", file}});
    }
    for (const std::string& name : dirtyShapes_) {
        // Small enough to go into the same file.
        if (const ShapeAsset* s = world_.assets.shape(name); s != nullptr) j["shapes"].push_back({{"name", name}, {"shape", s->save()}});
    }
    if (scene != nullptr) {
        j["content"] = *scene;
    } else {
        const Unposed plain(*this);
        j["content"] = world_.scene.save();
    }
    // Turning it into text takes longest, and that can happen on the side.
    std::uint64_t mine = 0;
    {
        const std::lock_guard lock(keeper_->mutex);
        mine = ++keeper_->turn;
    }
    Jobs::run([keeper = keeper_, mine, file = base + ".json", j = std::move(j)] {
        const std::string text = j.dump();
        const std::lock_guard lock(keeper->mutex);
        if (keeper->turn != mine) return;  // Saved or kept again in the meantime.
        {
            std::ofstream out(file + ".tmp", std::ios::binary);
            out << text;
            if (!out.flush()) {
                ORANGE_WARN("Unsaved work cannot be kept in %s", file.c_str());
                return;
            }
        }
        std::error_code failed;
        fs::rename(file + ".tmp", file, failed);
    });
    // A huge scene takes a moment to collect. Then less often, so that it stays below half a percent of the time.
    nextKeep_ = seconds() + std::max(keepEvery_, (seconds() - started) * 200);
}

void Editor::forgetWork() {
    const std::string base = recoveryBase();
    hasKept_ = false;
    kept_.reset();
    if (base.empty()) return;
    const std::lock_guard lock(keeper_->mutex);
    ++keeper_->turn;
    std::error_code ec;
    fs::remove(base + ".json", ec);
    for (int i = 0; fs::remove(base + "-" + std::to_string(i) + ".terrain", ec); ++i) {
    }
}

void Editor::findWork() {
    kept_.reset();
    hasKept_ = false;
    nextKeep_ = seconds() + keepEvery_;
    const std::string base = recoveryBase();
    std::ifstream in(base + ".json");
    if (base.empty() || !in) return;
    Json j = Json::parse(in, nullptr, false);
    const auto is = [&](const char* key, bool (Json::*kind)() const noexcept) { return j.contains(key) && (j[key].*kind)(); };
    if (!j.is_object() || !is("scene", &Json::is_string) || !is("time", &Json::is_number_integer) || !is("process", &Json::is_number_integer) || !is("boot", &Json::is_string) || !is("content", &Json::is_object) || !is("terrains", &Json::is_array)) return;
    // Another editor may have this project open right now.
    const int process = j["process"].get<int>();
    if (process > 0 && process != static_cast<int>(getpid()) && j["boot"] == bootId() && (kill(process, 0) == 0 || errno == EPERM)) return;
    kept_ = std::make_unique<Json>(std::move(j));
}

bool Editor::restoreWork() {
    if (kept_ == nullptr) return false;
    const Json j = std::move(*kept_);
    kept_.reset();
    const std::string scene = j["scene"].get<std::string>();
    std::error_code ec;
    if (!scene.empty() && fs::exists(world_.assets.resolve(scene), ec)) openScene(scene);
    else newScene();
    std::string error;
    if (!world_.scene.load(j["content"], &error)) {
        ORANGE_ERROR("The kept scene cannot be read: %s", error.c_str());
        return false;
    }
    scenePath_ = scene;
    for (const Json& t : j["terrains"]) {
        if (!t.is_object() || !t.contains("name") || !t.contains("file") || !t["name"].is_string() || !t["file"].is_string()) continue;
        const std::string name = t["name"].get<std::string>();
        if (world_.assets.restoreTerrain(name, t["file"].get<std::string>())) dirtyTerrains_.insert(name);
    }
    for (const Json& t : j.value("shapes", Json::array())) {
        ShapeAsset s;
        if (!t.is_object() || !t.contains("name") || !t["name"].is_string() || !t.contains("shape") || !s.load(t["shape"])) continue;
        const std::string name = t["name"].get<std::string>();
        if (!AssetLibrary::isShape(name)) continue;
        world_.assets.putShape(name, std::move(s.mesh), std::move(s.materials));
        dirtyShapes_.insert(name);
    }
    selection_.clear();
    savedAt_ = static_cast<std::size_t>(-1);  // It still has to be saved.
    ++edits_;
    hasKept_ = true;  // The file stays until then.
    keptState_ = {edits_, undo_.size()};
    ORANGE_INFO("Restored %s. Save it to keep it", scene.empty() ? "the untitled scene" : scene.c_str());
    return true;
}

std::string Editor::keptTitle() const {
    if (kept_ == nullptr) return {};
    const std::time_t when = static_cast<std::time_t>((*kept_)["time"].get<std::int64_t>());
    std::tm local{};
    localtime_r(&when, &local);
    char text[64];
    std::strftime(text, sizeof text, "%d %B, %H:%M", &local);
    const std::string scene = (*kept_)["scene"].get<std::string>();
    return (scene.empty() ? std::string("The untitled scene") : scene) + " as it was on " + text;
}

}  // namespace orange
