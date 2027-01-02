#include <SDL2/SDL.h>
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <cctype>

#include "editor/Editor.h"
#include "engine/core/Programs.h"
#include "engine/core/Log.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace fs = std::filesystem;

namespace orange {
namespace {

const char* templateIcon(const std::string& id) {
    if (id == "third_person") return ICON_FA_PERSON_RUNNING;
    if (id == "first_person") return ICON_FA_CROSSHAIRS;
    if (id == "top_down") return ICON_FA_CHESS_BOARD;
    return id.empty() ? ICON_FA_CUBE : ICON_FA_PUZZLE_PIECE;
}

std::string folderName(const std::string& name) {
    std::string out;
    for (const char c : name) out += std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_' ? c : '_';
    return out.empty() ? "Game" : out;
}

}  // namespace

fs::path Editor::templatesDirectory() {
    const fs::path beside = fs::path(App::executableDirectory()) / "templates";
    std::error_code ec;
    return fs::exists(beside, ec) ? beside : fs::path(ORANGE_TEMPLATES);
}

std::string Editor::samplesDirectory() {
    const fs::path beside = fs::path(App::executableDirectory()) / "samples";
    std::error_code ec;
    return fs::exists(beside, ec) ? beside.string() : ORANGE_DEFAULT_PROJECT;
}

std::string Editor::lastProject() const {
    std::error_code ec;
    for (const std::string& r : recent_) {
        if (fs::exists(fs::path(r) / "project.json", ec)) return r;
    }
    return samplesDirectory();
}

void Editor::openHub() {
    hub_ = true;
    hubMessage_.clear();
    templates_ = {{"", "Empty", "A floor, a sun and a camera."}};
    std::error_code ec;
    for (const fs::directory_entry& e : fs::directory_iterator(templatesDirectory(), ec)) {
        Project p;
        if (e.is_directory(ec) && fs::exists(e.path() / "project.json", ec) && p.load(e.path())) templates_.push_back({e.path().filename().string(), p.name, p.about});
    }
    // Third person first, it shows the most. Anything a user adds goes last.
    const auto rank = [](const Template& t) { return t.id == "third_person" ? 0 : (t.id == "first_person" ? 1 : (t.id == "top_down" ? 2 : (t.id.empty() ? 3 : 4))); };
    std::sort(templates_.begin(), templates_.end(), [&](const Template& a, const Template& b) { return rank(a) != rank(b) ? rank(a) < rank(b) : a.id < b.id; });
    if (hubName_.empty()) hubName_ = "My Game";
    if (hubFolder_.empty()) {
        const std::string home = programs::home();
        hubFolder_ = (fs::path(home.empty() ? "." : home) / "OrangeProjects").string();
    }
}

void Editor::drawHub() {
    if (!hub_) return;
    const ImGuiViewport* v = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(v->Pos);
    ImGui::SetNextWindowSize(v->Size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, IM_COL32(19, 20, 23, 255));
    ImGui::SetNextWindowFocus();
    ImGui::Begin("##hub", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);

    const float width = std::min(v->Size.x - 48, 1120.0f);
    const float left = (v->Size.x - width) * 0.5f;
    ImGui::SetCursorPos(ImVec2(left, std::max(24.0f, v->Size.y * 0.07f)));
    ImGui::BeginGroup();
    ImGui::PushFont(nullptr, 34);
    ImGui::TextColored(ImColor(kAccent), ICON_FA_LEMON);
    ImGui::SameLine(0, 14);
    ImGui::TextUnformatted("Orange Engine");
    ImGui::PopFont();
    ImGui::TextDisabled("Start from a template, or continue where you left off.");
    ImGui::Dummy(ImVec2(0, 18));

    const float side = 300;
    ImGui::BeginChild("recent", ImVec2(side, v->Size.y - ImGui::GetCursorPosY() - 40));
    ImGui::PushFont(nullptr, 18);
    ImGui::TextUnformatted("Recent projects");
    ImGui::PopFont();
    ImGui::Spacing();
    std::string open;
    std::error_code ec;
    for (const std::string& r : recent_) {
        if (!fs::exists(fs::path(r) / "project.json", ec)) continue;
        ImGui::PushID(r.c_str());
        const ImVec2 p = ImGui::GetCursorScreenPos();
        if (ImGui::Selectable("##open", false, 0, ImVec2(side - 14, 44))) open = r;
        ImDrawList* list = ImGui::GetWindowDrawList();
        list->PushClipRect(p, ImVec2(p.x + side - 16, p.y + 44), true);
        list->AddText(nullptr, 15, ImVec2(p.x + 10, p.y + 6), ImGui::GetColorU32(ImGuiCol_Text), fs::path(r).filename().string().c_str());
        list->AddText(nullptr, 12, ImVec2(p.x + 10, p.y + 25), ImGui::GetColorU32(ImGuiCol_TextDisabled), r.c_str());
        list->PopClipRect();
        ImGui::SetItemTooltip("%s", r.c_str());
        ImGui::PopID();
    }
    ImGui::Spacing();
    if (ImGui::Button(ICON_FA_FLASK "  Open the samples", ImVec2(side - 14, 32))) open = samplesDirectory();
    ImGui::SetNextItemWidth(side - 14 - 70);
    ImGui::InputTextWithHint("##path", "Folder with a project.json", &hubOpen_);
    ImGui::SameLine(0, 6);
    if (ImGui::Button("Open", ImVec2(64, 0)) && !hubOpen_.empty()) open = hubOpen_;
    ImGui::EndChild();

    ImGui::SameLine(0, 34);
    ImGui::BeginGroup();
    ImGui::PushFont(nullptr, 18);
    ImGui::TextUnformatted("New project");
    ImGui::PopFont();
    ImGui::Spacing();
    const float area = width - side - 34;
    const float card = (area - 14) / 2;
    for (int i = 0; i < static_cast<int>(templates_.size()); ++i) {
        const Template& t = templates_[static_cast<std::size_t>(i)];
        if (i % 2 == 1) ImGui::SameLine(0, 14);
        ImGui::PushID(i);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const ImVec2 q(p.x + card, p.y + 116);
        if (ImGui::InvisibleButton("card", ImVec2(card, 116))) hubTemplate_ = i;
        const bool chosen = hubTemplate_ == i;
        ImDrawList* list = ImGui::GetWindowDrawList();
        list->AddRectFilled(p, q, chosen ? IM_COL32(255, 138, 30, 28) : (ImGui::IsItemHovered() ? IM_COL32(255, 255, 255, 18) : IM_COL32(255, 255, 255, 9)), 8);
        list->AddRect(p, q, chosen ? kAccent : IM_COL32(255, 255, 255, 20), 8, chosen ? 2.0f : 1.0f);
        list->AddText(nullptr, 34, ImVec2(p.x + 18, p.y + 20), chosen ? kAccent : IM_COL32(170, 176, 188, 255), templateIcon(t.id));
        list->AddText(nullptr, 18, ImVec2(p.x + 78, p.y + 18), ImGui::GetColorU32(ImGuiCol_Text), t.name.c_str());
        list->AddText(nullptr, 13, ImVec2(p.x + 78, p.y + 44), ImGui::GetColorU32(ImGuiCol_TextDisabled), t.about.c_str(), nullptr, card - 94);
        ImGui::PopID();
    }
    ImGui::Dummy(ImVec2(0, 10));
    ImGui::TextUnformatted("Name");
    ImGui::SetNextItemWidth(area);
    ImGui::InputText("##name", &hubName_);
    ImGui::TextUnformatted("Location");
    ImGui::SetNextItemWidth(area);
    ImGui::InputText("##folder", &hubFolder_);
    const fs::path target = fs::path(hubFolder_) / folderName(hubName_);
    ImGui::TextDisabled("%s", target.string().c_str());
    ImGui::Dummy(ImVec2(0, 6));
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(200, 100, 16, 255));
    const bool create = ImGui::Button("Create project", ImVec2(180, 36));
    ImGui::PopStyleColor();
    if (!project_.root.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Back to the editor", ImVec2(170, 36)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) hub_ = false;
    }
    if (!hubMessage_.empty()) ImGui::TextColored(ImVec4(1, 0.45f, 0.38f, 1), "%s", hubMessage_.c_str());
    ImGui::EndGroup();
    ImGui::EndGroup();
    ImGui::End();

    if (create) {
        if (createProject(target, hubName_, templates_[static_cast<std::size_t>(hubTemplate_)].id)) hub_ = false;
        else hubMessage_ = fs::exists(target / "project.json", ec) ? "There already is a project with that name." : "Could not create the project there.";
    } else if (!open.empty()) {
        if (openProject(open)) hub_ = false;
        else hubMessage_ = "No project in " + open;
    }
}

}  // namespace orange
