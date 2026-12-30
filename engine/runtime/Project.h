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
    nlohmann::json input;   // Actions and their controls, see Input::actions.
    nlohmann::json audio;   // Volumes of the sound groups, see AudioEngine::settings.
    std::filesystem::path root;

    bool load(const std::filesystem::path& directory);
    bool save() const;
    std::string fileName() const;  // The name with only letters, digits and underscores.
};

}  // namespace orange
