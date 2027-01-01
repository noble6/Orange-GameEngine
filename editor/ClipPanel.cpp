// The Clips panel: keys of the bones of a shape over time.
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <set>

#include "editor/Editor.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace orange {
namespace {

std::size_t at(int i) { return static_cast<std::size_t>(i); }
constexpr float kFrame = 1.0f / AnimationClip::kRate;
constexpr float kNames = 150;
constexpr float kRow = 20;

}  // namespace

void Editor::drawClips(float dt) {
    Entity e = kNoEntity;
    ShapeAsset* s = playing() ? nullptr : editedShape(&e);
    const bool there = s != nullptr && !s->bones.empty() && rig_.shape == s->name;
    // It goes on while another panel is in front.
    if (there && rig_.playing && rig_.clip >= 0 && rig_.clip < static_cast<int>(s->bones.clips.size())) {
        const ShapeBones::Clip& c = s->bones.clips[at(rig_.clip)];
        rig_.time += std::min(dt, 0.1f);
        if (rig_.time >= c.length) {
            rig_.time = c.loop ? std::fmod(rig_.time, c.length) : c.length;
            rig_.playing = c.loop;
        }
    }
    if (modelTool_ != kPose) rig_.playing = false;
    if (!beginPanel("Clips")) return;
    if (!there) {
        ImGui::TextWrapped("%s", s != nullptr && !s->bones.empty() ? "Edit the parts of this shape to see its clips." : "Select a shape with bones. Bones are added in the Model panel.");
        if (s != nullptr && !s->bones.empty() && ImGui::Button("Edit")) setRigTool(kPose);
        ImGui::End();
        return;
    }
    ShapeBones& bones = s->bones;
    const auto pose = [&] {
        if (modelTool_ != kPose) setRigTool(kPose);
    };

    // ---- Which one
    ImGui::SetNextItemWidth(180);
    if (ImGui::BeginCombo("##clip", rig_.clip >= 0 ? bones.clips[at(rig_.clip)].name.c_str() : "No clip, only trying out")) {
        if (ImGui::Selectable("No clip, only trying out", rig_.clip < 0)) rig_.clip = -1;
        for (int i = 0; i < static_cast<int>(bones.clips.size()); ++i) {
            if (!ImGui::Selectable(bones.clips[at(i)].name.c_str(), i == rig_.clip)) continue;
            rig_.clip = i;
            rig_.time = 0;
            pose();
        }
        ImGui::EndCombo();
    }
    const auto freeName = [&](const std::string& wish) {
        std::string name = wish;
        for (int i = 2; bones.findClip(name) >= 0; ++i) name = wish + " " + std::to_string(i);
        return name;
    };
    ImGui::SameLine();
    if (ImGui::Button(ICON_FA_PLUS " New")) {
        const std::string name = freeName("Clip");
        const ShapeBones::Pose from = rig_.clip < 0 && rig_.pose.size() == bones.bones.size() ? rig_.pose : ShapeBones::Pose(bones.bones.size());
        changeBones("New clip", [&](ShapeState& now) {
            now.bones.clips.push_back({name, 1, true, true, {}});
            // It begins with the pose that was being tried out.
            for (std::size_t i = 0; i < from.size(); ++i) now.bones.setKey(static_cast<int>(now.bones.clips.size()) - 1, static_cast<int>(i), 0, from[i]);
            return true;
        });
        rig_.clip = bones.findClip(name);
        rig_.time = 0;
        pose();
    }
    ImGui::SetItemTooltip("%s", "Begins with the pose that is shown");
    if (rig_.clip < 0 || rig_.clip >= static_cast<int>(bones.clips.size())) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", "A clip keeps poses as keys, and moves from one to the next.");
        ImGui::End();
        return;
    }
    const int clip = rig_.clip;
    ImGui::SameLine();
    if (ImGui::Button("Duplicate")) {
        const std::string name = freeName(bones.clips[at(clip)].name);
        changeBones("Duplicate clip", [&](ShapeState& now) {
            ShapeBones::Clip c = now.bones.clips[at(clip)];
            c.name = name;
            now.bones.clips.push_back(std::move(c));
            return true;
        });
        rig_.clip = bones.findClip(name);
        ImGui::End();
        return;
    }
    ImGui::SameLine();
    if (ImGui::Button("Delete")) {
        changeBones("Delete clip", [&](ShapeState& now) { return now.bones.clips.erase(now.bones.clips.begin() + clip), true; });
        rig_.clip = std::min(clip, static_cast<int>(bones.clips.size()) - 1);
        rig_.playing = false;
        ImGui::End();
        return;
    }
    ImGui::SameLine();
    const Entity owner = AnimationSystem::animatorOf(world_.scene, e);
    Animator* animator = owner != kNoEntity ? world_.scene.get<Animator>(owner) : nullptr;
    const bool used = animator != nullptr && animator->rig == s->name && animator->clip == bones.clips[at(clip)].name;
    ImGui::BeginDisabled(animator == nullptr || used);
    if (ImGui::Button(used ? "Plays in the game" : "Play it in the game")) {
        const Snapshot before = capture({owner});
        animator->clip = bones.clips[at(clip)].name;
        world_.scene.pool<Animator>().touch(owner);
        record("Choose clip", before, {});
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip("%s", "The Animator of the object plays it by itself. For more than one clip, make an animation graph");

    // ---- What it is like
    const ShapeBones::Clip& c = bones.clips[at(clip)];
    static std::string name;
    static float length = 1;
    static bool typing = false, pulling = false;
    if (!typing) name = c.name;
    if (!pulling) length = c.length;
    ImGui::SetNextItemWidth(180);
    ImGui::InputText("##name", &name);
    typing = ImGui::IsItemActive();
    if (ImGui::IsItemDeactivatedAfterEdit() && !name.empty() && name != c.name) {
        const std::string wish = freeName(name);
        changeBones("Rename clip", [&](ShapeState& now) { return now.bones.clips[at(clip)].name = wish, true; });
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    ImGui::DragFloat("##length", &length, 0.01f, kFrame, 600, "%.2f s", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("%s", "How long it is. Ctrl while letting go: its keys are spread over the new length");
    pulling = ImGui::IsItemActive();
    if (ImGui::IsItemDeactivatedAfterEdit() && length != c.length) {
        const float to = length;
        const bool spread = ImGui::GetIO().KeyCtrl;
        changeBones("Length of clip", [&](ShapeState& now) {
            ShapeBones::Clip& x = now.bones.clips[at(clip)];
            for (ShapeBones::Track& t : x.tracks) {
                for (ShapeBones::Key& k : t.keys) k.time = spread ? k.time * to / x.length : k.time;
                std::erase_if(t.keys, [&](const ShapeBones::Key& k) { return k.time > to; });
            }
            std::erase_if(x.tracks, [](const ShapeBones::Track& t) { return t.keys.empty(); });
            x.length = to;
            return true;
        });
    }
    bool loop = bones.clips[at(clip)].loop, smooth = bones.clips[at(clip)].smooth;
    ImGui::SameLine();
    if (ImGui::Checkbox("Loop", &loop)) changeBones("Loop clip", [&](ShapeState& now) { return now.bones.clips[at(clip)].loop = loop, true; });
    ImGui::SetItemTooltip("%s", "The last key goes over into the first one");
    ImGui::SameLine();
    if (ImGui::Checkbox("Smooth", &smooth)) changeBones("Smooth clip", [&](ShapeState& now) { return now.bones.clips[at(clip)].smooth = smooth, true; });
    ImGui::SetItemTooltip("%s", "Curves through the keys, or straight from one to the next");

    // ---- Going through it
    std::set<int> times;  // In thousandths.
    for (const ShapeBones::Track& t : bones.clips[at(clip)].tracks) {
        for (const ShapeBones::Key& k : t.keys) times.insert(static_cast<int>(std::lround(k.time * 1000)));
    }
    const int now = static_cast<int>(std::lround(rig_.time * 1000));
    ImGui::SameLine(0, 24);
    if (ImGui::Button(ICON_FA_BACKWARD_STEP)) {
        const auto it = times.lower_bound(now);
        rig_.time = it != times.begin() ? static_cast<float>(*std::prev(it)) * 0.001f : 0;
        pose();
    }
    ImGui::SetItemTooltip("%s", "To the key before");
    ImGui::SameLine();
    if (ImGui::Button(rig_.playing ? ICON_FA_PAUSE : ICON_FA_PLAY)) {
        pose();
        rig_.playing = !rig_.playing;
        if (rig_.playing && rig_.time >= bones.clips[at(clip)].length) rig_.time = 0;
    }
    ImGui::SetItemTooltip("%s", rig_.playing ? "Stop here" : "Play it in the viewport");
    ImGui::SameLine();
    if (ImGui::Button(ICON_FA_FORWARD_STEP)) {
        if (const auto it = times.upper_bound(now); it != times.end()) rig_.time = static_cast<float>(*it) * 0.001f;
        pose();
    }
    ImGui::SetItemTooltip("%s", "To the next key");
    ImGui::SameLine();
    std::vector<int> all(bones.bones.size());
    for (std::size_t i = 0; i < all.size(); ++i) all[i] = static_cast<int>(i);
    if (ImGui::Button(ICON_FA_KEY " Key")) keyPose("Set key", all);
    ImGui::SetItemTooltip("%s", "Keeps the whole pose here");
    ImGui::SameLine();
    if (ImGui::Button("Remove key")) changeBones("Remove key", [&](ShapeState& state) { return state.bones.removeKeys(clip, static_cast<float>(now) * 0.001f, {}); });
    ImGui::SetItemTooltip("%s", "Of all bones, where the line stands. Delete in the viewport removes only that of the picked bone");

    // ---- The keys
    const ShapeBones::Clip& shown = bones.clips[at(clip)];
    std::vector<int> rows{-1};
    for (const int b : all) {
        if (shown.track(b) != nullptr || b == rig_.bone) rows.push_back(b);
    }
    if (ImGui::BeginChild("keys")) {
        const ImVec2 o = ImGui::GetCursorScreenPos();
        const float wide = std::max(ImGui::GetContentRegionAvail().x - kNames - 14, 60.0f), tall = kRow * static_cast<float>(rows.size() + 1);
        const auto xOf = [&](float time) { return o.x + kNames + time / shown.length * wide; };
        ImGui::InvisibleButton("area", ImVec2(kNames + wide + 12, tall));
        const ImGuiIO& io = ImGui::GetIO();
        const bool over = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
        const float mouse = std::clamp((io.MousePos.x - o.x - kNames) / wide * shown.length, 0.0f, shown.length);
        const float there2 = io.KeyCtrl ? mouse : std::min(std::round(mouse / kFrame) * kFrame, shown.length);
        const int row = static_cast<int>((io.MousePos.y - o.y) / kRow) - 1;
        ImDrawList* list = ImGui::GetWindowDrawList();
        // A line for each step that has room.
        float step = kFrame;
        for (const float wish : {kFrame, 0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 30.0f, 60.0f}) {
            step = wish;
            if (wish / shown.length * wide >= 44) break;
        }
        for (int i = 0; static_cast<float>(i) * step <= shown.length + 1e-4f; ++i) {
            const float x = xOf(static_cast<float>(i) * step);
            list->AddLine(ImVec2(x, o.y + kRow - 5), ImVec2(x, o.y + tall), IM_COL32(255, 255, 255, 22));
            char text[16];
            std::snprintf(text, sizeof text, "%.4g", static_cast<double>(static_cast<float>(i) * step));
            list->AddText(ImVec2(x + 3, o.y), IM_COL32(150, 152, 160, 255), text);
        }
        int hotBone = -2;
        float hotTime = 0;
        for (std::size_t r = 0; r < rows.size(); ++r) {
            const float y = o.y + kRow * static_cast<float>(r + 1);
            const int b = rows[r];
            if (b >= 0 && b == rig_.bone) list->AddRectFilled(ImVec2(o.x, y), ImVec2(o.x + kNames + wide + 12, y + kRow), IM_COL32(255, 138, 30, 36));
            else if (r % 2 == 0) list->AddRectFilled(ImVec2(o.x, y), ImVec2(o.x + kNames + wide + 12, y + kRow), IM_COL32(255, 255, 255, 7));
            list->PushClipRect(ImVec2(o.x, y), ImVec2(o.x + kNames - 6, y + kRow), true);
            list->AddText(ImVec2(o.x + 6, y + 2), b == rig_.bone ? IM_COL32(255, 190, 120, 255) : IM_COL32(200, 202, 210, 255), b < 0 ? "All bones" : bones.bones[at(b)].name.c_str());
            list->PopClipRect();
            const auto key = [&](float time) {
                const bool moving = held && rig_.keyFrom >= 0 && std::fabs(rig_.keyFrom - time) < 1e-3f && (rig_.keyBone < 0 || rig_.keyBone == b);
                const float x = xOf(moving ? rig_.keyTo : time), m = y + kRow * 0.5f, size = b < 0 ? 5.5f : 4.5f;
                const bool hot = over && !held && row == static_cast<int>(r) && std::fabs(io.MousePos.x - x) < 6;
                if (hot) hotBone = b, hotTime = time;
                const ImU32 color = moving || hot ? IM_COL32(255, 138, 30, 255) : (b < 0 ? IM_COL32(235, 236, 242, 255) : IM_COL32(170, 176, 192, 255));
                list->AddQuadFilled(ImVec2(x, m - size), ImVec2(x + size, m), ImVec2(x, m + size), ImVec2(x - size, m), color);
            };
            if (b < 0) {
                for (const int t : times) key(static_cast<float>(t) * 0.001f);
            } else if (const ShapeBones::Track* t = shown.track(b)) {
                for (const ShapeBones::Key& k : t->keys) key(k.time);
            }
        }
        const float line = xOf(rig_.time);
        list->AddLine(ImVec2(line, o.y), ImVec2(line, o.y + tall), IM_COL32(255, 138, 30, 255), 1.5f);
        list->AddTriangleFilled(ImVec2(line - 5, o.y), ImVec2(line + 5, o.y), ImVec2(line, o.y + 7), IM_COL32(255, 138, 30, 255));

        if (ImGui::IsItemActivated()) {
            rig_.keyFrom = -1;
            if (row >= 0 && row < static_cast<int>(rows.size()) && rows[at(row)] >= 0) rig_.bone = rows[at(row)];
            if (hotBone > -2) {
                rig_.keyFrom = rig_.keyTo = hotTime;
                rig_.keyBone = hotBone;
                rig_.time = hotTime;
                rig_.playing = false;
                pose();
            }
        }
        if (held && rig_.keyFrom >= 0) {
            if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3)) rig_.time = rig_.keyTo = there2;
        } else if (held && io.MouseClickedPos[0].x > o.x + kNames - 4) {
            rig_.time = there2;
            rig_.playing = false;
            pose();
        }
        if (ImGui::IsItemDeactivated() && rig_.keyFrom >= 0) {
            const float from = rig_.keyFrom, to = rig_.keyTo;
            const std::vector<int> only = rig_.keyBone < 0 ? std::vector<int>{} : std::vector<int>{rig_.keyBone};
            rig_.keyFrom = -1;
            if (std::fabs(from - to) > 1e-3f) changeBones("Move key", [&](ShapeState& state) { return state.bones.moveKeys(clip, from, to, only); });
        }
    }
    ImGui::EndChild();
    ImGui::End();
}

}  // namespace orange
