#include "engine/runtime/Project.h"

#include <fstream>

#include "engine/core/Log.h"

namespace orange {

bool Project::load(const std::filesystem::path& directory) {
    std::ifstream in(directory / "project.json");
    if (!in) {
        ORANGE_ERROR("No project.json in %s", directory.string().c_str());
        return false;
    }
    try {
        const nlohmann::json j = nlohmann::json::parse(in);
        name = j.value("name", std::string("Untitled"));
        startScene = j.value("startScene", std::string());
        about = j.value("about", std::string());
        render = j.value("render", nlohmann::json());
        root = std::filesystem::absolute(directory).lexically_normal();
        return true;
    } catch (const std::exception& e) {
        ORANGE_ERROR("project.json: %s", e.what());
        return false;
    }
}

bool Project::save() const {
    std::ofstream out(root / "project.json");
    nlohmann::json j{{"name", name}, {"startScene", startScene}};
    if (!about.empty()) j["about"] = about;
    if (render.is_object()) j["render"] = render;
    out << j.dump(2) << '\n';
    return static_cast<bool>(out.flush());
}

}  // namespace orange
