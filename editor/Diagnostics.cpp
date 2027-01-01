#include <imgui.h>
#include <imgui_internal.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <fstream>
#include <sstream>

#include "editor/Editor.h"
#include "engine/core/CpuProfiler.h"
#include "engine/core/Log.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace fs = std::filesystem;

namespace orange {
namespace {

ImU32 passColor(const std::string& name) {
    std::uint32_t h = 2166136261u;
    for (const char c : name) h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
    return ImColor::HSV(static_cast<float>(h % 1000) / 1000.0f, 0.52f, 0.88f);
}

void tile(const char* label, const char* value, const char* detail, float width) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 size(width, 58);
    ImDrawList* list = ImGui::GetWindowDrawList();
    list->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), IM_COL32(255, 255, 255, 9), 5);
    list->PushClipRect(p, ImVec2(p.x + size.x, p.y + size.y), true);
    list->AddText(nullptr, 12, ImVec2(p.x + 9, p.y + 6), ImGui::GetColorU32(ImGuiCol_TextDisabled), label);
    list->AddText(nullptr, 19, ImVec2(p.x + 9, p.y + 20), ImGui::GetColorU32(ImGuiCol_Text), value);
    list->AddText(nullptr, 11, ImVec2(p.x + 9, p.y + 42), ImGui::GetColorU32(ImGuiCol_TextDisabled), detail);
    list->PopClipRect();
    ImGui::Dummy(size);
}

}  // namespace

void Editor::drawConsole() {
    if (!beginPanel("Console")) return;
    static const char* const icons[] = {ICON_FA_CIRCLE_INFO, ICON_FA_TRIANGLE_EXCLAMATION, ICON_FA_CIRCLE_XMARK};
    static const ImU32 colors[] = {IM_COL32(170, 175, 185, 255), IM_COL32(255, 200, 90, 255), IM_COL32(255, 108, 92, 255)};
    const std::vector<LogEntry> log = Log::snapshot();
    int counts[3] = {};
    for (const LogEntry& e : log) counts[static_cast<int>(e.level)] += e.repeat;
    if (ImGui::Button("Clear")) Log::clear();
    for (int i = 0; i < 3; ++i) {
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, logLevels_[i] ? colors[i] : ImGui::GetColorU32(ImGuiCol_TextDisabled));
        char label[48];
        std::snprintf(label, sizeof(label), "%s %d###level%d", icons[i], counts[i], i);
        if (ImGui::Button(label)) logLevels_[i] = !logLevels_[i];
        ImGui::PopStyleColor();
    }
    if (ImGui::BeginChild("log", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() - 2), ImGuiChildFlags_Borders)) {
        ImGui::PushFont(app_.monoFont, 14);
        for (const LogEntry& e : log) {
            const int level = static_cast<int>(e.level);
            if (!logLevels_[level]) continue;
            ImGui::PushStyleColor(ImGuiCol_Text, colors[level]);
            if (e.repeat > 1) ImGui::TextWrapped("%s  (x%d)", e.text.c_str(), e.repeat);
            else ImGui::TextWrapped("%s", e.text.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::PopFont();
        if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 4) ImGui::SetScrollHereY(1);
    }
    ImGui::EndChild();
    ImGui::SetNextItemWidth(-1);
    const auto recall = [](ImGuiInputTextCallbackData* d) {
        Editor& self = *static_cast<Editor*>(d->UserData);
        const int count = static_cast<int>(self.consoleHistory_.size());
        if (count == 0) return 0;
        if (self.consoleIndex_ < 0) self.consoleIndex_ = count;
        self.consoleIndex_ = std::clamp(self.consoleIndex_ + (d->EventKey == ImGuiKey_UpArrow ? -1 : 1), 0, count);
        d->DeleteChars(0, d->BufTextLen);
        if (self.consoleIndex_ < count) d->InsertChars(0, self.consoleHistory_[static_cast<std::size_t>(self.consoleIndex_)].c_str());
        return 0;
    };
    if (ImGui::InputTextWithHint("##run", "Run Lua in the game, for example: Scene.find(\"Player\").position", &consoleInput_, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackHistory, recall, this) &&
        !consoleInput_.empty()) {
        ORANGE_INFO("> %s", consoleInput_.c_str());
        const std::string result = world_.scripts.evaluate(consoleInput_);
        if (!result.empty()) ORANGE_INFO("%s", result.c_str());
        consoleHistory_.push_back(consoleInput_);
        consoleIndex_ = -1;
        consoleInput_.clear();
        ImGui::SetKeyboardFocusHere(-1);
    }
    ImGui::End();
}

void Editor::recordHistory() {
    gpuHistory_.push_back(static_cast<float>(app_.renderer.stats().gpuMs));
    frameHistory_.push_back(app_.frameMs);
    if (gpuHistory_.size() > 400) gpuHistory_.pop_front();
    if (frameHistory_.size() > 400) frameHistory_.pop_front();
}

// The mixer: what every group does right now, how loud it is meant to be, and the room the listener is in.
void Editor::drawSound() {
    if (!beginPanel("Sound")) return;
    AudioEngine& a = world_.audio;
    const AudioStats now = a.stats();
    if (!a.active()) ImGui::TextDisabled("No sound device");
    const float fall = ImGui::GetIO().DeltaTime * 1.2f;
    bool changed = false;
    const auto strip = [&](const char* name, float level, float& meter, float& volume) {
        meter = std::max(level, meter - fall);
        ImGui::PushID(name);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(name);
        ImGui::SameLine(92);
        ImGui::SetNextItemWidth(150);
        ImGui::SliderFloat("##volume", &volume, 0, 1.5f, "%.2f");
        changed |= ImGui::IsItemDeactivatedAfterEdit();
        ImGui::SameLine();
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const ImVec2 size(std::max(ImGui::GetContentRegionAvail().x, 60.0f), ImGui::GetFrameHeight());
        ImDrawList* list = ImGui::GetWindowDrawList();
        const float y = p.y + size.y * 0.5f;
        // In decibels, from -48 to 0.
        const float part = meter > 1e-4f ? std::clamp(1 + 20 * std::log10(meter) / 48, 0.0f, 1.0f) : 0.0f;
        list->AddRectFilled(ImVec2(p.x, y - 4), ImVec2(p.x + size.x, y + 4), IM_COL32(255, 255, 255, 14), 4);
        if (part > 0) list->AddRectFilled(ImVec2(p.x, y - 4), ImVec2(p.x + size.x * part, y + 4), part > 0.97f ? IM_COL32(255, 90, 70, 255) : kAccent, 4);
        ImGui::Dummy(size);
        ImGui::PopID();
    };
    strip("Master", now.peak, meters_[SoundGroup::Count], a.masterVolume);
    ImGui::Separator();
    for (std::size_t g = 0; g < SoundGroup::Count; ++g) strip(SoundGroup::kNames[g], now.levels[g], meters_[g], a.groupVolume[g]);
    ImGui::Separator();
    ImGui::SetNextItemWidth(150);
    ImGui::SliderFloat("Music while somebody speaks", &a.duck, 0, 1, "%.2f");
    changed |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SetNextItemWidth(150);
    ImGui::SliderFloat("Echo of rooms", &a.echo, 0, 1.5f, "%.2f");
    changed |= ImGui::IsItemDeactivatedAfterEdit();
    // While the game runs these are only tried out, like everything else that is changed then.
    if (changed && !playing()) {
        project_.audio = a.settings();
        project_.save();
    }
    ImGui::Text("%d sounds, %d of them mixed%s", now.voices, now.mixed, now.limiter < 0.98f ? ", held down because it is too loud" : "");
    if (playing()) {
        const Acoustics& r = world_.acoustics;
        ImGui::Text("The listener's room: walls %.0f m away, %.0f%% open, %.1f s of echo", static_cast<double>(r.size), static_cast<double>(r.open * 100), static_cast<double>(r.seconds));
    } else {
        ImGui::TextDisabled("Echo and walls between sounds and the camera are found from the colliders while the game runs");
    }
    ImGui::End();
}

void Editor::drawProfiler() {
    if (!beginPanel("Profiler")) return;
    const RenderStats& s = app_.renderer.stats();
    const std::vector<PassTiming>& passes = app_.renderer.timings();
    const float budget = app_.renderer.settings.budgetMs;
    const float width = ImGui::GetContentRegionAvail().x;
    char value[64];
    char detail[96];
    const float w = std::max(118.0f, (width - 5 * 6) / 6);
    const auto next = [] { ImGui::SameLine(0, 6); };
    std::snprintf(value, sizeof(value), "%.2f ms", s.gpuMs);
    std::snprintf(detail, sizeof(detail), "%.0f%% of the %.1f ms budget", s.gpuMs / static_cast<double>(budget) * 100, static_cast<double>(budget));
    tile("GPU", value, detail, w);
    next();
    std::snprintf(value, sizeof(value), "%.2f ms", s.recordMs);
    std::snprintf(detail, sizeof(detail), "%u mesh batches", s.meshBatches);
    tile("CPU recording", value, detail, w);
    next();
    std::snprintf(value, sizeof(value), "%u", s.drawnEarly + s.drawnLate);
    std::snprintf(detail, sizeof(detail), "of %u, %u out of view, %u hidden", s.instances, s.frustumCulled, s.occluded);
    tile("Objects drawn", value, detail, w);
    next();
    std::snprintf(value, sizeof(value), "%.2f M", s.triangles / 1e6);
    std::snprintf(detail, sizeof(detail), "of %.2f M, plus %.2f M in shadows", static_cast<double>(s.sceneTriangles) / 1e6, s.shadowTriangles / 1e6);
    tile("Triangles", value, detail, w);
    next();
    std::snprintf(value, sizeof(value), "%.3f", s.screenPixels > 0 ? static_cast<double>(s.shadedPixels) / static_cast<double>(s.screenPixels) : 0.0);
    tile("Shading per pixel", value, "1.000 means no overdraw", w);
    next();
    std::snprintf(value, sizeof(value), "%.0f MB", static_cast<double>(s.gpuMemory) / 1048576.0);
    std::snprintf(detail, sizeof(detail), "textures %.0f MB, %.0f MB without streaming", static_cast<double>(s.textureBytes) / 1048576.0, static_cast<double>(s.textureBytesAll) / 1048576.0);
    tile("GPU memory", value, detail, w);

    if (ImGui::BeginTable("columns", 2, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV)) {
        ImGui::TableNextColumn();
        // Frame history
        const ImVec2 p = ImGui::GetCursorScreenPos();
        const ImVec2 size(ImGui::GetContentRegionAvail().x, 92);
        ImDrawList* list = ImGui::GetWindowDrawList();
        list->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), IM_COL32(255, 255, 255, 7), 4);
        float top = budget * 1.25f;
        for (const float v : gpuHistory_) top = std::max(top, v * 1.1f);
        const auto plot = [&](const std::deque<float>& data, ImU32 color, float thickness) {
            ImVector<ImVec2> points;
            for (std::size_t i = 0; i < data.size(); ++i) {
                points.push_back(ImVec2(p.x + size.x * static_cast<float>(i) / 399.0f, p.y + size.y * (1 - std::min(data[i] / top, 1.0f))));
            }
            list->AddPolyline(points.Data, points.Size, color, thickness);
        };
        plot(frameHistory_, IM_COL32(150, 170, 205, 130), 1.0f);
        plot(gpuHistory_, kAccent, 1.8f);
        const float by = p.y + size.y * (1 - budget / top);
        list->AddLine(ImVec2(p.x, by), ImVec2(p.x + size.x, by), IM_COL32(255, 90, 70, 170));
        std::snprintf(value, sizeof(value), "budget %.1f ms", static_cast<double>(budget));
        list->AddText(nullptr, 11, ImVec2(p.x + 6, by - 14), IM_COL32(255, 130, 110, 220), value);
        list->AddText(nullptr, 11, ImVec2(p.x + 6, p.y + size.y - 15), kAccent, "GPU");
        list->AddText(nullptr, 11, ImVec2(p.x + 38, p.y + size.y - 15), IM_COL32(150, 170, 205, 220), "frame");
        ImGui::Dummy(size);

        ImGui::SeparatorText("CPU, last frame");
        const std::vector<CpuScope>& scopes = CpuProfiler::get().lastFrame();
        double total = 0.1;
        for (const CpuScope& c : scopes) total = std::max(total, c.startMs + c.durationMs);
        const ImVec2 f = ImGui::GetCursorScreenPos();
        int depth = 0;
        for (const CpuScope& c : scopes) {
            depth = std::max(depth, c.depth + 1);
            const float x0 = f.x + size.x * static_cast<float>(c.startMs / total);
            const float x1 = std::max(x0 + 1, f.x + size.x * static_cast<float>((c.startMs + c.durationMs) / total));
            const float y = f.y + static_cast<float>(c.depth) * 19;
            const ImVec2 a(x0, y);
            const ImVec2 b(x1 - 1, y + 18);
            list->AddRectFilled(a, b, passColor(c.name), 2);
            list->PushClipRect(a, b, true);
            list->AddText(nullptr, 12, ImVec2(x0 + 4, y + 2), IM_COL32(15, 15, 18, 255), c.name);
            list->PopClipRect();
            if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(a, b)) ImGui::SetTooltip("%s\n%.3f ms", c.name, c.durationMs);
        }
        ImGui::Dummy(ImVec2(size.x, static_cast<float>(depth) * 19));

        ImGui::TableNextColumn();
        double longest = 0.05;
        for (const PassTiming& t : passes) longest = std::max(longest, t.smoothMs);
        ImGui::TextDisabled("GPU passes, measured with timestamps");
        for (const PassTiming& t : passes) {
            const ImVec2 q = ImGui::GetCursorScreenPos();
            const float full = ImGui::GetContentRegionAvail().x;
            const float label = 130;
            const float bar = std::max(20.0f, full - label - 64);
            list->AddText(nullptr, 13, ImVec2(q.x, q.y), ImGui::GetColorU32(ImGuiCol_Text), t.name.c_str());
            list->AddRectFilled(ImVec2(q.x + label, q.y + 2), ImVec2(q.x + label + bar, q.y + 13), IM_COL32(255, 255, 255, 8), 2);
            list->AddRectFilled(ImVec2(q.x + label, q.y + 2), ImVec2(q.x + label + std::max(1.0f, bar * static_cast<float>(t.smoothMs / longest)), q.y + 13), passColor(t.name), 2);
            std::snprintf(value, sizeof(value), "%.3f ms", t.smoothMs);
            list->AddText(nullptr, 13, ImVec2(q.x + label + bar + 8, q.y), ImGui::GetColorU32(ImGuiCol_TextDisabled), value);
            ImGui::Dummy(ImVec2(full, 13));
        }
        ImGui::EndTable();
    }
    ImGui::End();
}

namespace {

const char* stateLabel(RenderResourceState s) {
    static const char* const names[] = {"undefined", "color target", "depth target", "depth read", "shader read", "compute write", "copy source", "copy target", "present", "indirect"};
    return names[static_cast<int>(s)];
}

}  // namespace

void Editor::drawRenderGraph() {
    if (!beginPanel("Render Graph", ImGuiWindowFlags_HorizontalScrollbar)) return;
    const RenderGraph& graph = app_.renderer.graph();
    const std::vector<RenderPassNodeDesc>& nodes = graph.nodes();
    const std::vector<CompiledRenderPass>& compiled = graph.compiledPasses();
    std::size_t barriers = 0;
    for (const CompiledRenderPass& c : compiled) barriers += c.prePassBarriers.size();
    ImGui::Text("%zu passes, %zu barriers, all derived from declared reads and writes", compiled.size(), barriers);
    ImGui::SameLine();
    if (ImGui::SmallButton("Copy as Graphviz")) ImGui::SetClipboardText(graph.emitDebugGraphviz().c_str());

    // Column = longest dependency chain in front of the pass.
    std::unordered_map<std::string, std::size_t> index;
    for (std::size_t i = 0; i < nodes.size(); ++i) index[nodes[i].name] = i;
    std::vector<int> column(nodes.size(), 0);
    for (const std::size_t i : graph.executionOrder()) {
        for (const char* d : nodes[i].dependencies) {
            if (const auto it = index.find(d); it != index.end()) column[i] = std::max(column[i], column[it->second] + (nodes[it->second].enabled ? 1 : 0));
        }
    }
    const ImVec2 box(168, 58);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    std::map<int, int> perColumn;
    int deepest = 0;
    for (const CompiledRenderPass& c : compiled) deepest = std::max(deepest, ++perColumn[column[c.originalIndex]]);
    // Long chains continue on the next band instead of running off the side.
    const float gap = 44;
    const int perBand = std::max(2, static_cast<int>((ImGui::GetContentRegionAvail().x - 10) / (box.x + gap)));
    const float band = static_cast<float>(deepest) * (box.y + 26) + 48;
    std::map<int, int> rows;
    std::vector<ImVec2> place(nodes.size());
    int widest = 0;
    for (const CompiledRenderPass& c : compiled) {
        const int row = rows[column[c.originalIndex]]++;
        widest = std::max(widest, column[c.originalIndex]);
        const int col = column[c.originalIndex];
        place[c.originalIndex] = ImVec2(origin.x + 10 + static_cast<float>(col % perBand) * (box.x + gap), origin.y + 16 + static_cast<float>(col / perBand) * band + static_cast<float>(row) * (box.y + 26) + (col % 2 != 0 ? 22.0f : 0.0f));
    }
    ImDrawList* list = ImGui::GetWindowDrawList();
    std::size_t hovered = nodes.size();
    for (const CompiledRenderPass& c : compiled) {
        const ImVec2 p = place[c.originalIndex];
        if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(p, ImVec2(p.x + box.x, p.y + box.y))) hovered = c.originalIndex;
    }
    // An edge for every resource that flows from its last writer to a reader.
    std::unordered_map<std::string, std::size_t> writer;
    for (const CompiledRenderPass& c : compiled) {
        std::vector<std::size_t> linked;
        for (const RenderResourceUsage& r : nodes[c.originalIndex].resources) {
            const auto it = writer.find(r.name);
            if (r.access != RenderResourceAccess::Write && it != writer.end() && std::find(linked.begin(), linked.end(), it->second) == linked.end()) {
                linked.push_back(it->second);
                const bool lit = hovered == c.originalIndex || hovered == it->second;
                const ImVec2 a(place[it->second].x + box.x, place[it->second].y + box.y * 0.5f);
                const ImVec2 b(place[c.originalIndex].x, place[c.originalIndex].y + box.y * 0.5f);
                const float bend = std::max(24.0f, std::fabs(b.x - a.x) * 0.45f);
                list->AddBezierCubic(a, ImVec2(a.x + bend, a.y), ImVec2(b.x - bend, b.y), b, lit ? kAccent : IM_COL32(130, 140, 160, 70), lit ? 2.4f : 1.4f);
            }
        }
        for (const RenderResourceUsage& r : nodes[c.originalIndex].resources) {
            if (r.access != RenderResourceAccess::Read) writer[r.name] = c.originalIndex;
        }
    }
    for (const CompiledRenderPass& c : compiled) {
        const ImVec2 p = place[c.originalIndex];
        const ImVec2 q(p.x + box.x, p.y + box.y);
        double ms = 0;
        for (const PassTiming& t : app_.renderer.timings()) {
            if (t.name == c.name) ms = t.smoothMs;
        }
        list->AddRectFilled(p, q, IM_COL32(36, 38, 43, 255), 6);
        list->AddRectFilled(p, ImVec2(p.x + 4, q.y), passColor(c.name), 6, ImDrawFlags_RoundCornersLeft);
        list->AddRect(p, q, hovered == c.originalIndex ? kAccent : IM_COL32(62, 65, 73, 255), 6, 1.2f);
        list->AddText(nullptr, 14, ImVec2(p.x + 14, p.y + 8), IM_COL32(232, 233, 237, 255), c.name.c_str());
        char text[64];
        std::snprintf(text, sizeof(text), "%.3f ms    %zu barriers", ms, c.prePassBarriers.size());
        list->AddText(nullptr, 12, ImVec2(p.x + 14, p.y + 32), IM_COL32(150, 154, 165, 255), text);
    }
    if (hovered < nodes.size() && ImGui::BeginTooltip()) {
        ImGui::TextColored(ImColor(kAccent), "%s", nodes[hovered].name);
        for (const RenderResourceUsage& r : nodes[hovered].resources) {
            const char* verb = r.access == RenderResourceAccess::Read ? "reads" : (r.access == RenderResourceAccess::Write ? "writes" : "updates");
            ImGui::Text("%s %s as %s", verb, r.name, stateLabel(r.requiredState));
        }
        for (const CompiledRenderPass& c : compiled) {
            if (c.originalIndex != hovered) continue;
            for (const RenderGraphBarrier& b : c.prePassBarriers) ImGui::TextDisabled("barrier %s: %s to %s", b.resourceName.c_str(), stateLabel(b.stateBefore), stateLabel(b.stateAfter));
        }
        ImGui::EndTooltip();
    }
    ImGui::Dummy(ImVec2(static_cast<float>(std::min(widest + 1, perBand)) * (box.x + gap), static_cast<float>(widest / perBand + 1) * band));
    ImGui::End();
}

void Editor::drawRenderSettings() {
    if (!beginPanel("Render Settings")) return;
    RenderSettings& r = app_.renderer.settings;
    ImGui::TextDisabled("Watch the GPU time change as you toggle.");
    ImGui::Text("GPU  %.2f ms", app_.renderer.stats().gpuMs);
    ImGui::SeparatorText("Features");
    ImGui::Checkbox("Sun shadows", &r.shadows);
    ImGui::Checkbox("Point and spot light shadows", &r.localShadows);
    ImGui::Checkbox("Ambient occlusion", &r.ambientOcclusion);
    ImGui::Checkbox("Bloom", &r.bloom);
    ImGui::Checkbox("Fog", &r.fog);
    ImGui::Checkbox("Light in fog", &r.airLight);
    ImGui::SetItemTooltip("Shafts of sunlight and glow around lamps, wherever the scene has fog");
    ImGui::Checkbox("Depth of field, motion blur", &r.lens);
    ImGui::SetItemTooltip("Only where the camera asks for them");
    ImGui::Checkbox("Water", &r.water);
    ImGui::Checkbox("Decals", &r.decals);
    ImGui::Checkbox("Grass", &r.grass);
    if (r.grass) {
        ImGui::SetNextItemWidth(150);
        ImGui::SliderFloat("Grass distance", &r.grassDistance, 10, 200, "%.0f m");
        ImGui::SetNextItemWidth(150);
        ImGui::SliderFloat("Grass density", &r.grassDensity, 0.05f, 1, "%.2f");
    }
    ImGui::Checkbox("Bounce light", &r.bounceLight);
    ImGui::BeginDisabled(!r.bounceLight || !r.ambientOcclusion);
    ImGui::Checkbox("Fine bounces", &r.fineBounces);
    ImGui::SetItemTooltip("Light that small things throw on what is next to them. Needs ambient occlusion and Temporal");
    ImGui::EndDisabled();
    ImGui::Checkbox("Screen reflections", &r.reflections);
    ImGui::Checkbox("Antialiasing", &r.antialiasing);
    ImGui::BeginDisabled(!r.antialiasing);
    ImGui::Checkbox("Temporal", &r.temporal);
    ImGui::SetItemTooltip("Collects samples over several frames. Below render scale 1 it rebuilds the full resolution.");
    ImGui::BeginDisabled(!r.temporal);
    ImGui::Checkbox("Dynamic resolution", &r.dynamicResolution);
    ImGui::SetItemTooltip("Draws the scene smaller while the GPU needs longer than the budget.");
    if (r.dynamicResolution) {
        ImGui::SliderFloat("Smallest scale", &r.minimumScale, 0.25f, 1, "%.2f");
        ImGui::TextDisabled("Now at %.0f%%", static_cast<double>(app_.renderer.stats().renderScale) * 100);
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::SeparatorText("Culling and detail");
    ImGui::Checkbox("Texture streaming", &r.textureStreaming);
    ImGui::SetItemTooltip("Loads only the detail of textures that can be seen");
    if (r.textureStreaming) {
        ImGui::SetNextItemWidth(150);
        ImGui::SliderInt("Texture memory", &r.textureMemory, 0, 8192, r.textureMemory == 0 ? "a third of the GPU" : "%d MB");
        const RenderStats& now = app_.renderer.stats();
        ImGui::TextDisabled("%.0f MB in use, %.0f MB to show everything in view", static_cast<double>(now.textureBytes) / 1048576.0, static_cast<double>(now.textureBytesWanted) / 1048576.0);
        if (now.textureBias > 0) ImGui::TextColored(ImColor(kAccent), "Not enough: some textures are blurry");
    }
    ImGui::Checkbox("Occlusion culling", &r.occlusionCulling);
    ImGui::Checkbox("Freeze culling", &r.frustumFreeze);
    ImGui::SetItemTooltip("Keep culling from the current view, then fly around to see what was skipped");
    ImGui::SetNextItemWidth(150);
    ImGui::SliderFloat("Detail error", &r.lodPixelError, 0.25f, 8, "%.2f px");
    ImGui::SetItemTooltip("How far a simplified mesh may deviate on screen");
    ImGui::SetNextItemWidth(150);
    ImGui::SliderInt("Force detail level", &r.forcedLod, -1, kMaxLods - 1, r.forcedLod < 0 ? "auto" : "%d");
    ImGui::SeparatorText("Quality");
    ImGui::SetNextItemWidth(150);
    ImGui::SliderFloat("Render scale", &r.renderScale, 0.25f, 2, "%.2f");
    static const int sizes[] = {1024, 2048, 4096};
    int current = r.shadowResolution == 1024 ? 0 : (r.shadowResolution == 4096 ? 2 : 1);
    ImGui::SetNextItemWidth(150);
    if (ImGui::Combo("Shadow map", &current, "1024\0" "2048\0" "4096\0")) r.shadowResolution = sizes[current];
    ImGui::SetNextItemWidth(150);
    ImGui::SliderInt("Local shadow updates", &r.localShadowUpdates, 1, 16, "%d per frame");
    ImGui::SetItemTooltip("Cached views redrawn per frame at most. Lower spreads the work over more frames");
    ImGui::SeparatorText("Performance");
    ImGui::SetNextItemWidth(150);
    ImGui::DragFloat("Frame budget", &r.budgetMs, 0.05f, 0.5f, 100, "%.2f ms");
    bool vsync = app_.vsync;
    if (ImGui::Checkbox("Wait for display (vsync)", &vsync)) app_.setVsync(vsync);
    ImGui::End();
}

// The actions of the project and what triggers them.
void Editor::drawInput() {
    if (!beginPanel("Input")) {
        listening_.clear();
        return;
    }
    Input& input = playing() ? inputSetup_ : world_.input;
    if (playing()) ImGui::TextDisabled("Changes count from the next start on.");
    bool changed = false;
    std::string remove;
    std::string from;
    std::string to;
    for (auto& [name, controls] : input.actions) {
        ImGui::PushID(name.c_str());
        std::string edited = name;
        ImGui::SetNextItemWidth(130);
        ImGui::InputText("##name", &edited);
        if (ImGui::IsItemDeactivatedAfterEdit() && !edited.empty() && edited != name && input.actions.count(edited) == 0) {
            from = name;
            to = edited;
        }
        for (std::size_t i = 0; i < controls.size(); ++i) {
            ImGui::SameLine();
            if (ImGui::GetContentRegionAvail().x < ImGui::CalcTextSize(controls[i].c_str()).x + 60) {
                ImGui::NewLine();
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 138);
            }
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Button((controls[i] + "  " ICON_FA_XMARK).c_str())) {
                controls.erase(controls.begin() + static_cast<std::ptrdiff_t>(i));
                changed = true;
            }
            ImGui::SetItemTooltip("Remove");
            ImGui::PopID();
        }
        ImGui::SameLine();
        const bool waiting = listening_ == name;
        if (ImGui::Button(waiting ? "Press something" : ICON_FA_PLUS)) listening_ = waiting ? "" : name;
        if (!waiting) ImGui::SetItemTooltip("Add a key, mouse button or gamepad control");
        ImGui::SameLine();
        if (ImGui::Button(ICON_FA_TRASH)) remove = name;
        ImGui::SetItemTooltip("Remove this action");
        ImGui::PopID();
    }
    if (!remove.empty()) {
        input.actions.erase(remove);
        changed = true;
    }
    if (!to.empty()) {
        input.actions[to] = std::move(input.actions[from]);
        input.actions.erase(from);
        changed = true;
    }
    if (ImGui::Button(ICON_FA_PLUS "  New action")) {
        std::string name = "action";
        for (int i = 2; input.actions.count(name) != 0; ++i) name = "action" + std::to_string(i);
        input.actions[name];
        changed = true;
    }
    if (input.actions.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Usual set for a character")) {
            input.setActions({{"jump", {"Space", "pad a"}}, {"sprint", {"Left Shift", "pad l3"}}, {"fire", {"mouse 1", "pad rt"}}, {"aim", {"mouse 3", "pad lt"}}, {"use", {"E", "pad x"}}, {"menu", {"Escape", "pad start"}}});
            changed = true;
        }
        ImGui::TextWrapped("%s", "Give the things a player can do a name, and scripts ask for Input.action(\"jump\") instead of a key.");
    }
    if (changed) saveInput(input);
    ImGui::End();
}

void Editor::saveInput(const Input& input) {
    project_.input = input.saveActions();
    if (!project_.save()) ORANGE_ERROR("Cannot write project.json");
}

// Recompiles shaders when their sources change. The old pipelines stay in use if anything fails.
void Editor::pollShaders() {
    const fs::path source = ORANGE_SHADER_SOURCE;
    std::error_code ec;
    if (!fs::exists(source / "variants.txt", ec)) return;
    bool changed = false;
    for (const fs::directory_entry& e : fs::directory_iterator(source, ec)) {
        const auto modified = e.last_write_time(ec);
        auto [it, fresh] = shaderTimes_.try_emplace(e.path().string(), modified);
        if (!fresh && it->second != modified) {
            it->second = modified;
            changed = true;
        }
    }
    if (!changed) return;
    const fs::path out = App::executableDirectory() + "shaders";
    std::ifstream variants(source / "variants.txt");
    std::string line;
    std::vector<fs::path> built;
    while (std::getline(variants, line)) {
        std::istringstream words(line);
        std::string name;
        std::string file;
        std::string define;
        if (!(words >> name >> file) || name[0] == '#') continue;
        std::string defines;
        while (words >> define) defines += " " + define;
        const fs::path target = out / (name + ".spv");
        const std::string command = std::string("\"") + ORANGE_GLSLC + "\" --target-env=vulkan1.3 -O" + defines + " \"" + (source / file).string() + "\" -o \"" + target.string() + ".new\" 2>&1";
        std::string output;
        FILE* pipe = popen(command.c_str(), "r");
        if (pipe == nullptr) return;
        char buffer[512];
        while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr) output += buffer;
        if (pclose(pipe) != 0) {
            ORANGE_ERROR("Shader %s did not compile:\n%s", name.c_str(), output.c_str());
            for (const fs::path& b : built) fs::remove(b.string() + ".new", ec);
            return;
        }
        built.push_back(target);
    }
    for (const fs::path& b : built) fs::rename(b.string() + ".new", b, ec);
    if (app_.renderer.reloadShaders()) ORANGE_INFO("Shaders reloaded");
    else ORANGE_ERROR("Shaders compiled but the pipelines were rejected, still using the old ones");
}

}  // namespace orange
