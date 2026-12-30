#pragma once

#include <nlohmann/json.hpp>
#include <optional>
#include <string>

namespace orange {

// What a game keeps between runs. Lives in memory, and in a file when there is a path. The file is replaced as a
// whole, so a crash while writing leaves the old one.
class SaveData {
public:
    nlohmann::json values = nlohmann::json::object();

    void open(const std::string& path);  // An empty path keeps everything in memory only.
    void touch() { dirty_ = true; }
    bool dirty() const { return dirty_; }
    bool flush();
    const std::string& path() const { return path_; }
    bool frozen = false;  // Nothing reaches the file, as when a recording is played.
    // For a game on somebody else's progress: the own is put aside, untouched, until it is given back.
    void setAside();
    void giveBack();

private:
    std::string path_;
    bool dirty_ = false;
    std::optional<nlohmann::json> aside_;
};

}  // namespace orange
