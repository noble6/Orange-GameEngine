// Going back in a play session. Every session is recorded as input, so any moment of it can be simulated again,
// also after a script was changed.
#include <algorithm>
#include <chrono>
#include <filesystem>

#include "editor/Editor.h"
#include "engine/core/Log.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace fs = std::filesystem;

namespace orange {

void Editor::seek(std::int64_t tick, bool again) {
    if (!playing() || tape_.empty()) return;
    tick = std::clamp<std::int64_t>(tick, 0, tape_.length());
    world_.paused = true;
    if (!again && tick == tape_.position()) {
        seekTarget_ = -1;
        return;
    }
    if (again) tape_.forget();  // Scripts are not what they were.
    if (again || tick < tape_.position()) {
        std::vector<std::uint64_t> ids;
        for (const Entity e : selection_) {
            if (world_.scene.valid(e)) ids.push_back(world_.scene.info(e).uuid);
        }
        // What was selected may only appear later on, so it is looked up when the seek is done.
        if (seekTarget_ < 0) seekSelection_ = std::move(ids);
        selection_.clear();
        if (!tape_.jump(world_, static_cast<std::uint32_t>(tick))) tape_.rewind(world_);
        world_.paused = true;
    } else {
        tape_.jump(world_, static_cast<std::uint32_t>(tick));
        world_.paused = true;
    }
    seekTarget_ = tick;
}

void Editor::updateSeek() {
    if (seekTarget_ < 0) return;
    if (!playing()) {
        seekTarget_ = -1;
        return;
    }
    // The window stays alive: a long way is walked over several frames.
    const auto begin = std::chrono::steady_clock::now();
    world_.audio.onlyLoops = true;
    while (tape_.position() < seekTarget_ && tape_.mode() == Tape::Replay && std::chrono::steady_clock::now() - begin < std::chrono::milliseconds(25)) world_.tick();
    world_.audio.onlyLoops = false;
    if (tape_.position() < seekTarget_ && tape_.mode() == Tape::Replay) return;
    seekTarget_ = -1;
    if (!selection_.empty()) seekSelection_.clear();
    for (const std::uint64_t id : seekSelection_) {
        if (const Entity e = world_.scene.findUuid(id); e != kNoEntity) selection_.push_back(e);
    }
    seekSelection_.clear();
}

bool Editor::openRecording(const std::string& path) {
    if (playing()) stop();
    Tape next;
    if (!next.load(path)) return false;
    play();
    tape_.load(path);
    tape_.rewind(world_);
    world_.paused = true;
    gameFocused_ = false;
    return true;
}

std::string Editor::saveRecording() {
    if (!playing() || tape_.empty()) return {};
    std::error_code ec;
    fs::create_directories(project_.root / "recordings", ec);
    fs::path file;
    for (int i = 1; i < 10000; ++i) {
        file = project_.root / "recordings" / ("session " + std::to_string(i) + ".tape");
        if (!fs::exists(file)) break;
    }
    if (!tape_.save(file.string())) return {};
    ORANGE_INFO("Saved %s. Double click it in Assets to see it again, or run orange_player with --replay=FILE", fs::relative(file, project_.root).string().c_str());
    return file.string();
}

bool Editor::drawTimeline(const ImVec2& origin, const ImVec2& size) {
    if (!playing() || tape_.empty() || (!world_.paused && tape_.mode() != Tape::Replay)) return false;
    if (size.x < 420 || size.y < 120) return false;
    const float height = 40;
    const ImVec2 a(origin.x + 10, origin.y + size.y - height - 10);
    const ImVec2 b(origin.x + size.x - 10, a.y + height);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(a, b, IM_COL32(20, 21, 25, 235), 8);
    draw->AddRect(a, b, IM_COL32(255, 255, 255, 26), 8);
    const bool replay = tape_.mode() == Tape::Replay;

    ImGui::PushID("timeline");
    ImGui::SetCursorScreenPos(ImVec2(a.x + 6, a.y + (height - ImGui::GetFrameHeight()) * 0.5f));
    ImGui::BeginGroup();
    const auto button = [](const char* label, const char* tip) {
        const bool hit = ImGui::Button(label);
        ImGui::SetItemTooltip("%s", tip);
        ImGui::SameLine(0, 4);
        return hit;
    };
    const std::int64_t at = seekTarget_ >= 0 ? seekTarget_ : static_cast<std::int64_t>(tape_.position());
    if (button(ICON_FA_BACKWARD_STEP, "Back to the start")) seek(0);
    ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat, true);
    if (button(ICON_FA_CARET_LEFT, "One tick back (F9)")) seek(at - 1);
    ImGui::PopItemFlag();
    if (button(world_.paused ? ICON_FA_PLAY : ICON_FA_PAUSE, replay ? "Watch the recording" : "Play on")) {
        world_.paused = !world_.paused;
        if (!replay) gameFocused_ = !world_.paused;
    }
    ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat, true);
    if (button(ICON_FA_CARET_RIGHT, "One tick on (F10)")) runAction("Step one tick");
    ImGui::PopItemFlag();

    const auto clock = [](std::int64_t ticks, char* out, std::size_t n) {
        std::snprintf(out, n, "%lld:%05.2f", static_cast<long long>(ticks / 3600), static_cast<double>(ticks % 3600) / 60.0);
    };
    char now[32];
    char all[32];
    clock(at, now, sizeof now);
    clock(tape_.length(), all, sizeof all);
    char text[80];
    std::snprintf(text, sizeof text, "%s / %s", now, all);
    const float right = 268;
    int value = static_cast<int>(at);
    ImGui::SetNextItemWidth(std::max(60.0f, b.x - ImGui::GetCursorScreenPos().x - right));
    if (ImGui::SliderInt("##time", &value, 0, std::max(1, static_cast<int>(tape_.length())), "")) seek(value);
    const ImVec2 low = ImGui::GetItemRectMin();
    const ImVec2 high = ImGui::GetItemRectMax();
    if (tape_.differs() >= 0 && tape_.length() > 0) {
        const float x = low.x + (high.x - low.x) * static_cast<float>(tape_.differs()) / static_cast<float>(tape_.length());
        draw->AddRectFilled(ImVec2(x - 1, low.y), ImVec2(x + 1, high.y), IM_COL32(255, 205, 80, 255));
        ImGui::SetItemTooltip("From about the yellow line on, things go another way than when this was played.\nThat is expected after a script or a value was changed.");
    }
    ImGui::SameLine(0, 8);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    ImGui::SetCursorScreenPos(ImVec2(b.x - 112, low.y));
    if (ImGui::Checkbox("##again", &rerunOnChange_)) {}
    ImGui::SetItemTooltip("While paused, a changed script runs the session again up to this moment with the same input");
    ImGui::SameLine(0, 4);
    if (button(ICON_FA_FLOPPY_DISK, "Save this session to the recordings folder")) saveRecording();
    ImGui::BeginDisabled(!replay || seekTarget_ >= 0);
    if (button(ICON_FA_GAMEPAD, "Take over: play on from here. What came after is dropped")) runAction("Take over from here");
    ImGui::EndDisabled();
    ImGui::EndGroup();
    ImGui::PopID();
    return ImGui::IsMouseHoveringRect(a, b);
}

}  // namespace orange
