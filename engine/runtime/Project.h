#pragma once

#include <filesystem>
#include <string>

namespace orange {

struct Project {
    std::string name = "Untitled";
    std::string startScene;
    std::filesystem::path root;

    bool load(const std::filesystem::path& directory);
    bool save() const;
};

}  // namespace orange
