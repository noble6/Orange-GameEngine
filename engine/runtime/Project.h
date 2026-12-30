#pragma once

#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>

namespace orange {

struct Project {
    std::string name = "Untitled";
    std::string startScene;
    std::string about;
    nlohmann::json render;  // RenderSettings, null for the defaults.
    std::filesystem::path root;

    bool load(const std::filesystem::path& directory);
    bool save() const;
};

}  // namespace orange
