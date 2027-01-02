#include "engine/runtime/SaveData.h"

#include <filesystem>
#include <fstream>

#include "engine/core/Log.h"
#include "engine/core/Files.h"

namespace orange {

void SaveData::setAside() {
    if (aside_) return;
    flush();
    aside_ = values;
    frozen = true;
}

void SaveData::giveBack() {
    if (!aside_) return;
    values = std::move(*aside_);
    aside_.reset();
    dirty_ = false;
    frozen = false;
}

void SaveData::open(const std::string& path) {
    flush();
    path_ = path;
    dirty_ = false;
    values = nlohmann::json::object();
    if (path.empty()) return;
    std::ifstream in(path);
    if (!in) return;
    nlohmann::json j = nlohmann::json::parse(in, nullptr, false);
    if (j.is_object()) {
        values = std::move(j);
        return;
    }
    in.close();
    // Keep it: someone may want to repair it.
    std::error_code ec;
    std::filesystem::rename(path, path + ".broken", ec);
    ORANGE_WARN("%s could not be read, the game starts fresh. The old file is next to it", path.c_str());
}

bool SaveData::flush() {
    if (!dirty_) return true;
    dirty_ = false;
    if (path_.empty() || frozen) return true;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path_).parent_path(), ec);
    const std::string next = path_ + ".new";
    {
        std::ofstream out(next);
        out << values.dump(1, ' ', false, nlohmann::json::error_handler_t::replace) << '\n';
        if (!out.flush()) {
            ORANGE_ERROR("Cannot write %s", next.c_str());
            return false;
        }
    }
    replaceFile(next, path_, ec);
    if (ec) ORANGE_ERROR("Cannot write %s: %s", path_.c_str(), ec.message().c_str());
    return !ec;
}

}  // namespace orange
