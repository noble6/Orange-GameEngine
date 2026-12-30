#include <imgui.h>
#include <spawn.h>
#include <sys/wait.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "editor/Editor.h"
#include "engine/core/Log.h"
#include "engine/runtime/IconsFontAwesome6.h"

extern char** environ;

namespace fs = std::filesystem;

namespace orange {
namespace {

constexpr int kSettleFrames = 8;   // Results arrive a few frames late, and caches refill after a switch.
constexpr int kSampleFrames = 24;

double median(std::vector<double> v) {
    if (v.empty()) return 0;
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2), v.end());
    return v[v.size() / 2];
}

// Runs a program without a shell, so file names need no quoting.
bool runProgram(std::vector<std::string> arguments) {
    std::vector<char*> argv;
    for (std::string& a : arguments) argv.push_back(a.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    if (posix_spawn(&pid, argv[0], nullptr, nullptr, argv.data(), environ) != 0) return false;
    int status = 0;
    return waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

const char* levelIcon(Finding::Level level) {
    return level == Finding::Error ? ICON_FA_CIRCLE_XMARK : (level == Finding::Warning ? ICON_FA_TRIANGLE_EXCLAMATION : ICON_FA_LIGHTBULB);
}

ImU32 levelColor(Finding::Level level) {
    return level == Finding::Error ? IM_COL32(255, 104, 88, 255) : (level == Finding::Warning ? IM_COL32(255, 196, 70, 255) : IM_COL32(120, 190, 255, 255));
}

}  // namespace

// Every option that trades quality for time, ordered by how much of the picture it costs.
void Editor::buildExperiments() {
    using R = RenderSettings;
    experiments_ = {
        {"Occlusion culling", "Skips objects hidden behind others", 0, [](R& r) { r.occlusionCulling = false; }, [](const R& r) { return r.occlusionCulling; }},
        {"Temporal, scale 0.8", "Rebuilds the picture from 64% of the pixels", 1, [](R& r) { r.renderScale = 0.8f; }, [](const R& r) { return r.antialiasing && r.temporal && r.renderScale > 0.85f; }},
        {"Detail error 2 px", "Simplified meshes a little earlier", 1, [](R& r) { r.lodPixelError = 2; }, [](const R& r) { return r.lodPixelError < 2; }},
        {"Shadow map 1024", "Softer sun shadow edges", 2, [](R& r) { r.shadowResolution = 1024; }, [](const R& r) { return r.shadows && r.shadowResolution > 1024; }},
        {"Bloom", "Glow around bright things", 3, [](R& r) { r.bloom = false; }, [](const R& r) { return r.bloom; }},
        {"Screen reflections", "Smooth surfaces mirror what is on screen", 3, [](R& r) { r.reflections = false; }, [](const R& r) { return r.antialiasing && r.temporal && r.reflections; }},
        {"Light in fog", "Shafts of sunlight and glow around lamps", 4, [](R& r) { r.airLight = false; }, [](const R& r) { return r.fog && r.airLight; }},
        {"Grass density 50%", "Half as many blades", 5, [](R& r) { r.grassDensity *= 0.5f; }, [](const R& r) { return r.grass && r.grassDensity > 0.6f; }},
        {"Local light shadows", "Shadows of point and spot lights", 4, [](R& r) { r.localShadows = false; }, [](const R& r) { return r.shadows && r.localShadows; }},
        {"Ambient occlusion", "Soft shading in corners", 5, [](R& r) { r.ambientOcclusion = false; }, [](const R& r) { return r.ambientOcclusion; }},
        {"Bounce light", "Light that surfaces pass on, and darker interiors", 6, [](R& r) { r.bounceLight = false; }, [](const R& r) { return r.bounceLight; }},
        {"Render scale 0.85", "72% of the pixels", 6, [](R& r) { r.renderScale *= 0.85f; }, [](const R& r) { return r.renderScale > 0.6f; }},
        {"Antialiasing", "Smooth edges", 7, [](R& r) { r.antialiasing = false; }, [](const R& r) { return r.antialiasing; }},
        {"Sun shadows", "All shadows, sun and lamps", 8, [](R& r) { r.shadows = false; }, [](const R& r) { return r.shadows; }},
    };
}

void Editor::startMeasuring() {
    if (experimentStep_ >= 0) return;
    buildExperiments();
    experimentBase_ = app_.renderer.settings;
    std::erase_if(experiments_, [&](const Experiment& e) { return !e.relevant(experimentBase_); });
    experimentVsync_ = app_.vsync;
    if (experimentVsync_) app_.setVsync(false);  // Waiting lets the GPU clock down, which would distort the numbers.
    experimentStep_ = 0;
    experimentFrame_ = 0;
    experimentSamples_.clear();
    experimentMedians_.clear();
    fitMessage_.clear();
}

// One call per frame. Measures A B A B A, so a drifting clock shows up as noise and not as a saving.
void Editor::updateMeasuring() {
    if (experimentStep_ < 0) return;
    const int steps = static_cast<int>(experiments_.size()) * 2 + 1;
    if (experimentFrame_ == 0) {
        RenderSettings next = experimentBase_;
        if (experimentStep_ % 2 == 1) experiments_[static_cast<std::size_t>(experimentStep_ / 2)].apply(next);
        next.dynamicResolution = false;  // It would hide the difference.
        app_.renderer.settings = next;
    } else if (experimentFrame_ > kSettleFrames) {
        experimentSamples_.push_back(app_.renderer.stats().gpuMs);
    }
    if (++experimentFrame_ <= kSettleFrames + kSampleFrames) return;
    experimentMedians_.push_back(median(std::exchange(experimentSamples_, {})));
    experimentFrame_ = 0;
    if (++experimentStep_ < steps) return;

    experimentStep_ = -1;
    app_.renderer.settings = experimentBase_;
    if (experimentVsync_) app_.setVsync(true);
    double base = 0;
    for (std::size_t i = 0; i < experiments_.size(); ++i) {
        const double before = experimentMedians_[i * 2];
        const double after = experimentMedians_[i * 2 + 2];
        experiments_[i].saving = (before + after) * 0.5 - experimentMedians_[i * 2 + 1];
        experiments_[i].noise = std::fabs(before - after) * 0.5;
        base += before;
    }
    measuredBase_ = experiments_.empty() ? experimentMedians_[0] : base / static_cast<double>(experiments_.size());
}

// Applies the least visible measured savings until the prediction fits, and nothing more.
void Editor::fitBudget() {
    const double budget = static_cast<double>(app_.renderer.settings.budgetMs) * 0.95;
    double predicted = measuredBase_;
    std::string changed;
    for (Experiment& e : experiments_) {
        if (predicted <= budget) break;
        if (e.loss == 0 || e.saving <= std::max(e.noise * 2, 0.01) || !e.relevant(app_.renderer.settings)) continue;
        e.apply(app_.renderer.settings);
        predicted -= e.saving;
        changed += (changed.empty() ? "" : ", ") + std::string(e.name);
    }
    char text[128];
    std::snprintf(text, sizeof(text), "Predicted %.2f ms of %.2f ms. ", predicted, static_cast<double>(app_.renderer.settings.budgetMs));
    fitMessage_ = text + (changed.empty() ? std::string(predicted <= budget ? "Nothing had to change." : "Nothing measured here helps.") : "Changed: " + changed + ".");
    if (predicted > budget && !changed.empty()) fitMessage_ += " Still over: the scene itself has to get cheaper.";
}

void Editor::runAudit() {
    audit_ = auditScene(world_.scene, world_.assets);
    audited_ = true;
}

void Editor::fixFinding(const Finding& finding) {
    if (finding.fix) {
        updateEdit();
        std::vector<Entity> touched;
        for (const Entity e : finding.entities) {
            if (world_.scene.valid(e)) touched.push_back(e);
        }
        const Snapshot before = capture(touched);
        finding.fix(world_.scene);
        record(finding.fixLabel, before, {});
    } else if (finding.code == "raw-texture") {
        compressTexture(finding.asset);
    }
    runAudit();
}

// Writes an .ogt beside the image and points every material of the project at it. The image stays.
bool Editor::compressTexture(const std::string& name) {
    const fs::path tool = fs::path(App::executableDirectory()) / "orange_texcomp";
    if (!fs::exists(tool)) {
        ORANGE_ERROR("orange_texcomp is not next to the editor");
        return false;
    }
    std::vector<std::string> materials;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(project_.root, fs::directory_options::skip_permission_denied, ec), end; it != end && !ec; it.increment(ec)) {
        const std::string file = it->path().filename().string();
        if (it->is_directory(ec) && (file == "build" || file[0] == '.')) it.disable_recursion_pending();
        else if (assetType(it->path()) == AssetType::Material) materials.push_back(it->path().lexically_relative(project_.root).generic_string());
    }
    std::string kind = "--linear";
    const auto material = [&](const std::string& m) -> MaterialAsset& { return world_.assets.materials()[static_cast<std::size_t>(world_.assets.material(m))]; };
    for (const std::string& m : materials) {
        if (material(m).albedoMap == name) kind = "--color";
        else if (material(m).normalMap == name) kind = "--normal";
    }
    const std::string target = fs::path(name).replace_extension(".ogt").generic_string();
    if (!runProgram({tool.string(), world_.assets.resolve(name).string(), world_.assets.resolve(target).string(), kind})) {
        ORANGE_ERROR("Could not compress %s", name.c_str());
        return false;
    }
    int changed = 0;
    for (const std::string& m : materials) {
        MaterialAsset& a = material(m);
        bool used = false;
        for (std::string* map : {&a.albedoMap, &a.normalMap, &a.ormMap}) {
            if (*map != name) continue;
            *map = target;
            used = true;
        }
        if (used && world_.assets.saveMaterial(m)) ++changed;
    }
    world_.assets.touchMaterials();
    ORANGE_INFO("Compressed %s, %d materials updated", name.c_str(), changed);
    return true;
}

void Editor::drawOptimizer() {
    if (!beginPanel("Optimizer")) return;
    RenderSettings& settings = app_.renderer.settings;
    if (!audited_) runAudit();
    const bool measuring = experimentStep_ >= 0;
    if (ImGui::BeginTable("split", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
        ImGui::TableNextColumn();
        ImGui::BeginDisabled(measuring);
        if (ImGui::Button(ICON_FA_STOPWATCH "  Measure this view")) startMeasuring();
        ImGui::SetItemTooltip("Switches every feature off and on again and reads the GPU timers. Takes a few seconds. Keep the camera still.");
        ImGui::SameLine();
        ImGui::BeginDisabled(measuredBase_ <= 0);
        if (ImGui::Button(ICON_FA_GAUGE_HIGH "  Fit the budget")) fitBudget();
        ImGui::SetItemTooltip("Applies the least visible savings until this view fits the frame budget");
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::SetNextItemWidth(92);
        ImGui::DragFloat("##budget", &settings.budgetMs, 0.05f, 0.5f, 100, "%.2f ms", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("Frame budget");
        ImGui::SameLine();
        if (ImGui::Button("Save to project")) {
            project_.render = settings.save();
            if (project_.save()) ORANGE_INFO("Quality settings saved. Exported games use them too");
        }
        ImGui::EndDisabled();
        if (measuring) {
            const float all = static_cast<float>(experiments_.size() * 2 + 1);
            const float part = static_cast<float>(experimentFrame_) / static_cast<float>(kSettleFrames + kSampleFrames);
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, kAccent);
            ImGui::ProgressBar((static_cast<float>(experimentStep_) + part) / all, ImVec2(-1, 0), "Measuring");
            ImGui::PopStyleColor();
        } else if (measuredBase_ > 0) {
            ImGui::Text("This view takes %.2f ms on the GPU", measuredBase_);
            if (!fitMessage_.empty()) ImGui::TextWrapped("%s", fitMessage_.c_str());
            double longest = 0.05;
            for (const Experiment& e : experiments_) longest = std::max(longest, std::fabs(e.saving));
            if (ImGui::BeginTable("costs", 4, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
                ImGui::TableSetupColumn("What", ImGuiTableColumnFlags_WidthFixed, 150);
                ImGui::TableSetupColumn("Bar", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthFixed, 128);
                ImGui::TableSetupColumn("Do", ImGuiTableColumnFlags_WidthFixed, 62);
                for (std::size_t i = 0; i < experiments_.size(); ++i) {
                    const Experiment& e = experiments_[i];
                    ImGui::PushID(static_cast<int>(i));
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(e.name);
                    ImGui::SetItemTooltip("%s", e.detail);
                    ImGui::TableNextColumn();
                    const bool sure = std::fabs(e.saving) > e.noise * 2 && std::fabs(e.saving) > 0.005;
                    const ImVec2 p = ImGui::GetCursorScreenPos();
                    const float w = std::max(4.0f, ImGui::GetContentRegionAvail().x);
                    const bool earns = e.loss == 0;
                    const ImU32 color = !sure ? IM_COL32(120, 120, 126, 160) : (earns ? IM_COL32(110, 214, 120, 255) : kAccent);
                    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, p.y + 6), ImVec2(p.x + std::max(2.0f, w * static_cast<float>(std::fabs(e.saving) / longest)), p.y + 16), color, 2);
                    ImGui::Dummy(ImVec2(w, 20));
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    if (!sure) ImGui::TextDisabled("no difference");
                    else if (earns) ImGui::Text("%s %.2f ms", e.saving < 0 ? "saves you" : "costs", std::fabs(e.saving));
                    else ImGui::Text("%.2f ms  %.0f%%", e.saving, e.saving / measuredBase_ * 100);
                    ImGui::SetItemTooltip("Repeated measurements differ by %.3f ms", e.noise);
                    ImGui::TableNextColumn();
                    const bool available = e.relevant(settings);
                    ImGui::BeginDisabled(!available || (earns && e.saving <= 0));
                    if (ImGui::Button(available ? "Apply" : "Done", ImVec2(-1, 0))) e.apply(settings);
                    ImGui::EndDisabled();
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
        } else {
            ImGui::TextWrapped("Other profilers show where time goes. This one shows what you would get back: each feature is switched off and on, in your scene, on your GPU, and the difference is measured.");
        }

        ImGui::TableNextColumn();
        if (ImGui::Button(ICON_FA_MAGNIFYING_GLASS "  Check the scene")) runAudit();
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Meshes %.1f MB, textures %.1f MB", static_cast<double>(audit_.meshBytes) / 1048576.0, static_cast<double>(audit_.textureBytes) / 1048576.0);
        if (audit_.findings.empty()) ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.5f, 1), ICON_FA_CIRCLE_CHECK "  Nothing broken and nothing wasted");
        for (std::size_t i = 0; i < audit_.findings.size(); ++i) {
            const Finding& f = audit_.findings[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::Separator();
            ImGui::TextColored(ImColor(levelColor(f.level)), "%s", levelIcon(f.level));
            ImGui::SameLine();
            ImGui::TextWrapped("%s", f.title.c_str());
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetColorU32(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", f.detail.c_str());
            ImGui::PopStyleColor();
            if (!f.entities.empty()) {
                if (ImGui::SmallButton("Select")) {
                    selection_.clear();
                    for (const Entity e : f.entities) {
                        if (world_.scene.valid(e)) selection_.push_back(e);
                    }
                }
                ImGui::SameLine();
            }
            if (!f.fixLabel.empty()) {
                ImGui::BeginDisabled(playing());
                if (ImGui::SmallButton(f.fixLabel.c_str())) deferred_.push_back([this, f] { fixFinding(f); });
                ImGui::EndDisabled();
            } else {
                ImGui::NewLine();
            }
            ImGui::PopID();
        }
        ImGui::Spacing();
        if (ImGui::CollapsingHeader("Geometry, most expensive first") && ImGui::BeginTable("meshes", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV, ImVec2(0, 190))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Mesh", ImGuiTableColumnFlags_WidthStretch);
            for (const char* h : {"Uses", "Triangles", "Total", "Levels"}) ImGui::TableSetupColumn(h, ImGuiTableColumnFlags_WidthFixed, 66);
            ImGui::TableHeadersRow();
            for (const MeshCost& c : audit_.meshes) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if (ImGui::Selectable(c.mesh.c_str(), false, ImGuiSelectableFlags_SpanAllColumns)) {
                    selection_.clear();
                    for (const Entity e : c.entities) {
                        if (world_.scene.valid(e)) selection_.push_back(e);
                    }
                }
                ImGui::TableNextColumn();
                ImGui::Text("%u", c.instances);
                ImGui::TableNextColumn();
                ImGui::Text("%llu", static_cast<unsigned long long>(c.triangles));
                ImGui::TableNextColumn();
                ImGui::Text("%.2f M", static_cast<double>(c.triangles * c.instances) / 1e6);
                ImGui::TableNextColumn();
                ImGui::Text("%d", c.lods);
            }
            ImGui::EndTable();
        }
        ImGui::EndTable();
    }
    ImGui::End();
}

}  // namespace orange
