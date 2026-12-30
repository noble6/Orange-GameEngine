// The timeline of a Sequence component. While the preview is on, the scene shows the sequence at the playhead, and
// changing something that has a track sets a key there. The values from before are kept aside: snapshots for undo and
// saved scenes only ever see those.
#include <algorithm>
#include <cmath>

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include "editor/Editor.h"
#include "engine/anim/Sequence.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace orange {

namespace {

constexpr ImU32 kOrange = IM_COL32(255, 138, 30, 255);
constexpr float kRow = 25;
constexpr float kNames = 230;

const char* iconOf(SequenceTracks::Kind k) {
    switch (k) {
        case SequenceTracks::Camera: return ICON_FA_VIDEO;
        case SequenceTracks::Event: return ICON_FA_CODE;
        case SequenceTracks::Sound: return ICON_FA_VOLUME_HIGH;
        case SequenceTracks::Text: return ICON_FA_COMMENT;
        case SequenceTracks::Clip: return ICON_FA_PERSON_WALKING;
        default: return ICON_FA_DIAMOND;
    }
}

SequenceTracks::Kind kindOf(const Json& track) {
    const std::string k = track.value("kind", std::string("value"));
    if (k == "camera") return SequenceTracks::Camera;
    if (k == "event") return SequenceTracks::Event;
    if (k == "sound") return SequenceTracks::Sound;
    if (k == "text") return SequenceTracks::Text;
    if (k == "clip") return SequenceTracks::Clip;
    return SequenceTracks::Value;
}

std::string titleOf(const Json& track) {
    switch (kindOf(track)) {
        case SequenceTracks::Camera: return "Camera shots";
        case SequenceTracks::Event: return "Script calls";
        case SequenceTracks::Sound: return "Sounds";
        case SequenceTracks::Text: return "Subtitles";
        case SequenceTracks::Clip: return track.value("name", std::string("?")) + "  clips";
        default: break;
    }
    const std::string component = track.value("component", std::string());
    return track.value("name", std::string("?")) + "  " + (component == "Transform" || component == "Entity" ? "" : component + ".") + track.value("field", std::string());
}

bool sameTime(float a, float b) { return std::fabs(a - b) < 0.004f; }

// Reads tell numbers with and without a fraction apart, values in the scene are always written the same way.
bool sameValue(const Json& a, const Json& b) {
    if (a.is_number() && b.is_number()) return a.get<float>() == b.get<float>();
    if (a.is_array() && b.is_array() && a.size() == b.size()) {
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (!sameValue(a[i], b[i])) return false;
        }
        return true;
    }
    return a == b;
}

}  // namespace

Entity Editor::sequenceEntity() {
    if (sequence_ == 0) return kNoEntity;
    const Entity e = world_.scene.findUuid(sequence_);
    return e != kNoEntity && world_.scene.get<Sequence>(e) != nullptr ? e : kNoEntity;
}

void Editor::poseOn() {
    const Entity owner = sequenceEntity();
    if (!sequencePreview_ || owner == kNoEntity || playing()) return;
    Scene& s = world_.scene;
    posedTime_ = sequenceTime_;
    posedTracks_ = s.get<Sequence>(owner)->tracks;
    const auto pose = [&](Entity e, const std::string& component, const std::string& field, const Json& value, int track) {
        Posed p{s.info(e).uuid, component, field, Json(), Json(), track};
        if (!readField(s, e, component, field, p.original)) return;
        // Two tracks for one value: the first one knows how it was.
        for (const Posed& o : posed_) {
            if (o.uuid == p.uuid && o.component == component && o.field == field) p.original = o.original;
        }
        writeField(s, e, component, field, value);
        readField(s, e, component, field, p.applied);
        posed_.push_back(std::move(p));
    };
    const SequenceTracks tracks = SequenceTracks::read(s, owner);
    for (const SequenceTracks::Track& t : tracks.tracks) {
        if (t.kind == SequenceTracks::Value && s.valid(t.target)) {
            pose(t.target, t.component, t.field, sampleJson(t, sequenceTime_), static_cast<int>(t.source));
        } else if (t.kind == SequenceTracks::Camera) {
            if (sequenceThrough_) world_.sequences.shot = sampleShot(t, sequenceTime_);
        } else if (t.kind == SequenceTracks::Clip && s.valid(t.target)) {
            Animator* a = s.get<Animator>(t.target);
            const SequenceTracks::Key* now = nullptr;
            for (const SequenceTracks::Key& k : t.keys) {
                if (k.time <= sequenceTime_ + 1e-4f) now = &k;
            }
            if (a == nullptr || now == nullptr || !now->raw.is_string()) continue;
            pose(t.target, "Animator", "graph", "", -1);
            pose(t.target, "Animator", "fade", 0.0f, -1);
            pose(t.target, "Animator", "playing", false, -1);
            pose(t.target, "Animator", "clip", now->raw, -1);
            a->time = (sequenceTime_ - now->time) * a->speed;
            if (const Rig* rig = world_.assets.rig(a->rig); rig != nullptr) {
                const int clip = rig->findClip(now->raw.get<std::string>());
                const float length = clip >= 0 ? rig->clips[static_cast<std::size_t>(clip)].duration : 0;
                if (length > 0) a->time = a->loop ? std::fmod(a->time, length) : std::min(a->time, length);
            }
        }
    }
}

void Editor::poseOff() {
    for (std::size_t i = posed_.size(); i-- > 0;) {
        const Posed& p = posed_[i];
        writeField(world_.scene, world_.scene.findUuid(p.uuid), p.component, p.field, p.original);
    }
    posed_.clear();
    if (!playing()) world_.sequences.shot = Shot{};
}

// An entity as it is without the preview.
Json Editor::savedEntity(Entity e) {
    Json j = world_.scene.saveEntity(e);
    const std::uint64_t uuid = world_.scene.info(e).uuid;
    for (std::size_t i = posed_.size(); i-- > 0;) {
        const Posed& p = posed_[i];
        if (p.uuid != uuid) continue;
        if (p.component == "Entity") {
            if (p.original == Json(true)) j.erase("active");
            else j["active"] = false;
        } else if (j["components"].contains(p.component)) {
            j["components"][p.component][p.field] = p.original;
        }
    }
    return j;
}

void Editor::setKey(Json& track, float time, const Json& value) {
    for (Json& k : track["keys"]) {
        if (sameTime(k.value("t", 0.0f), time)) {
            k["v"] = value;
            return;
        }
    }
    track["keys"].push_back({{"t", time}, {"v", value}});
}

// Whatever was changed by hand since the pose was set becomes a key.
void Editor::absorbPose() {
    const Entity owner = sequenceEntity();
    if (posed_.empty() || owner == kNoEntity) return;
    Sequence& q = *world_.scene.get<Sequence>(owner);
    for (Posed& p : posed_) {
        Json now;
        const Entity e = world_.scene.findUuid(p.uuid);
        if (p.track < 0 || static_cast<std::size_t>(p.track) >= q.tracks.size() || e == kNoEntity || !readField(world_.scene, e, p.component, p.field, now) || now == p.applied) continue;
        setKey(q.tracks[static_cast<std::size_t>(p.track)], posedTime_, now);
        p.applied = now;
        beginEdit("Set key");
        posedTracks_ = q.tracks;
    }
}

void Editor::updatePose() {
    const Entity owner = sequenceEntity();
    if (!sequencePreview_ || owner == kNoEntity || playing()) {
        if (!posed_.empty()) poseOff();
        return;
    }
    if (!posed_.empty() && posedTime_ == sequenceTime_ && posedTracks_ == world_.scene.get<Sequence>(owner)->tracks) return;
    poseOff();
    poseOn();
}

// Adds a key at the playhead, and the track if there is none.
void Editor::addKey(const Json& track, const Json& value) {
    const Entity owner = sequenceEntity();
    if (owner == kNoEntity) return;
    const float time = std::round(sequenceTime_ * 100) / 100;
    updateEdit();
    const Snapshot before = capture({owner});
    Json& tracks = world_.scene.get<Sequence>(owner)->tracks;
    std::size_t at = 0;
    for (; at < tracks.size(); ++at) {
        const Json& t = tracks[at];
        if (kindOf(t) != kindOf(track)) continue;
        if (t.value("id", "") == track.value("id", "") && t.value("component", "") == track.value("component", "") && t.value("field", "") == track.value("field", "")) break;
    }
    if (at == tracks.size()) {
        tracks.push_back(track);
        tracks.back()["keys"] = Json::array();
    }
    if (kindOf(track) == SequenceTracks::Camera) {
        Json key = value.is_object() ? value : Json::object();
        key["t"] = time;
        std::erase_if(tracks[at]["keys"].get_ref<Json::array_t&>(), [&](const Json& k) { return sameTime(k.value("t", 0.0f), time); });
        tracks[at]["keys"].push_back(key);
    } else {
        setKey(tracks[at], time, value);
    }
    sequenceTrack_ = static_cast<int>(at);
    sequenceKey_ = -1;
    for (std::size_t k = 0; k < tracks[at]["keys"].size(); ++k) {
        if (sameTime(tracks[at]["keys"][k].value("t", 0.0f), time)) sequenceKey_ = static_cast<int>(k);
    }
    record("Add key", before, {});
}

// Keys for everything of an object that already has a track.
void Editor::keySelection() {
    const Entity owner = sequenceEntity();
    if (owner == kNoEntity) return;
    const Json tracks = world_.scene.get<Sequence>(owner)->tracks;
    for (const Json& t : tracks) {
        if (kindOf(t) != SequenceTracks::Value) continue;
        const Entity e = sequenceTarget(world_.scene, owner, t);
        Json value;
        if (selected(e) && readField(world_.scene, e, t.value("component", ""), t.value("field", ""), value)) {
            Json head = t;
            head.erase("keys");
            addKey(head, value);
        }
    }
}

void Editor::trackMenu(Entity owner) {
    Scene& s = world_.scene;
    const auto reference = [&](Entity e) { return Json{{"id", uuidToString(s.info(e).uuid)}, {"name", s.info(e).name}}; };
    const Entity e = primary();
    if (ImGui::MenuItem(ICON_FA_VIDEO "  Camera shot")) {
        // The selected camera, or the first one there is.
        Entity shown = s.valid(e) && s.get<Camera>(e) != nullptr ? e : kNoEntity;
        if (shown == kNoEntity && s.pool<Camera>().size() > 0) shown = s.pool<Camera>().entities()[0];
        addKey({{"kind", "camera"}}, shown != kNoEntity ? reference(shown) : Json::object());
    }
    if (ImGui::MenuItem(ICON_FA_COMMENT "  Subtitle")) addKey({{"kind", "text"}}, "Text");
    if (ImGui::MenuItem(ICON_FA_VOLUME_HIGH "  Sound")) addKey({{"kind", "sound"}}, "");
    if (ImGui::MenuItem(ICON_FA_CODE "  Script call")) addKey({{"kind", "event"}}, "event");
    ImGui::Separator();
    if (!s.valid(e) || e == owner) {
        ImGui::TextDisabled("Select an object to animate it");
        return;
    }
    ImGui::TextDisabled("%s", s.info(e).name.c_str());
    const auto value = [&](const std::string& component, const std::string& field) {
        Json now;
        if (!readField(s, e, component, field, now)) return;
        Json track = reference(e);
        track["component"] = component;
        track["field"] = field;
        addKey(track, now);
    };
    if (ImGui::MenuItem("Position")) value("Transform", "position");
    if (ImGui::MenuItem("Rotation")) value("Transform", "rotation");
    if (ImGui::MenuItem("Scale")) value("Transform", "scale");
    if (ImGui::MenuItem("Active")) value("Entity", "active");
    if (const Animator* a = s.get<Animator>(e); a != nullptr && ImGui::MenuItem("Clip")) {
        const Rig* rig = world_.assets.rig(a->rig);
        Json track = reference(e);
        track["kind"] = "clip";
        addKey(track, !a->clip.empty() ? a->clip : (rig != nullptr && !rig->clips.empty() ? rig->clips[0].name : std::string()));
    }
    const Json all = s.saveEntity(e)["components"];
    for (const auto& [component, fields] : all.items()) {
        if (component == "Transform" || component == "Script" || component == "Sequence" || !fields.is_object()) continue;
        if (!ImGui::BeginMenu(component.c_str())) continue;
        for (const auto& [field, now] : fields.items()) {
            if (ImGui::MenuItem(field.c_str())) value(component, field);
        }
        ImGui::EndMenu();
    }
}

// Widgets for one key. True when it changed.
bool Editor::keyFields(Entity owner, Json& track, Json& key) {
    Scene& s = world_.scene;
    const SequenceTracks::Kind kind = kindOf(track);
    bool changed = false;
    const auto width = [](float w) {
        ImGui::SameLine(0, 10);
        ImGui::SetNextItemWidth(w);
    };
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Key");
    width(76);
    float time = key.value("t", 0.0f);
    if (ImGui::DragFloat("##t", &time, 0.01f, 0, 3600, "%.2f s", ImGuiSliderFlags_AlwaysClamp)) {
        key["t"] = time;
        changed = true;
    }
    Json value = key.contains("v") ? key["v"] : Json();
    const auto text = [&](const char* id, float w) {
        std::string t = value.is_string() ? value.get<std::string>() : std::string();
        width(w);
        if (ImGui::InputText(id, &t)) {
            key["v"] = t;
            changed = true;
        }
    };
    const auto extra = [&](const char* name, const char* format, float fallback, float speed, const char* tip) {
        float v = key.value(name, fallback);
        width(80);
        if (ImGui::DragFloat(name, &v, speed, 0, 1000, format, ImGuiSliderFlags_AlwaysClamp)) {
            key[name] = v;
            changed = true;
        }
        ImGui::SetItemTooltip("%s", tip);
    };
    if (kind == SequenceTracks::Camera) {
        const Entity now = sequenceTarget(s, owner, key);
        width(170);
        if (ImGui::BeginCombo("##camera", s.valid(now) ? s.info(now).name.c_str() : "Camera of the game")) {
            if (ImGui::Selectable("Camera of the game", !s.valid(now))) {
                key.erase("id");
                key.erase("name");
                changed = true;
            }
            for (const Entity c : s.pool<Camera>().entities()) {
                ImGui::PushID(static_cast<int>(c));
                if (ImGui::Selectable(s.info(c).name.c_str(), c == now)) {
                    key["id"] = uuidToString(s.info(c).uuid);
                    key["name"] = s.info(c).name;
                    changed = true;
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        extra("blend", "%.2f s", 0, 0.01f, "Seconds to move over from the shot before. 0 cuts");
    } else if (kind == SequenceTracks::Text) {
        text("##text", std::max(ImGui::GetContentRegionAvail().x - 330, 120.0f));
        extra("length", "%.2f s", 3, 0.02f, "Seconds it stays on screen");
    } else if (kind == SequenceTracks::Event) {
        text("##event", 200);
        ImGui::SetItemTooltip("Given to on_sequence(name) of the script on %s", s.info(owner).name.c_str());
    } else if (kind == SequenceTracks::Sound) {
        std::string file = value.is_string() ? value.get<std::string>() : std::string();
        width(220);
        if (assetPicker("##sound", file, FieldKind::Sound)) {
            key["v"] = file;
            changed = true;
        }
        extra("volume", "%.2f", 1, 0.01f, "Volume");
    } else if (kind == SequenceTracks::Clip) {
        const Entity e = sequenceTarget(s, owner, track);
        const Animator* a = s.valid(e) ? s.get<Animator>(e) : nullptr;
        const Rig* rig = a != nullptr ? world_.assets.rig(a->rig) : nullptr;
        width(200);
        if (ImGui::BeginCombo("##clip", value.is_string() ? value.get_ref<const std::string&>().c_str() : "")) {
            for (std::size_t i = 0; rig != nullptr && i < rig->clips.size(); ++i) {
                if (ImGui::Selectable(rig->clips[i].name.c_str())) {
                    key["v"] = rig->clips[i].name;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
    } else {
        const std::string component = track.value("component", std::string());
        const std::string field = track.value("field", std::string());
        const SequenceTracks::Shape shape = shapeOf(component, field, value);
        if (value.is_boolean()) {
            bool on = value.get<bool>();
            width(80);
            if (ImGui::Checkbox("##on", &on)) {
                key["v"] = on;
                changed = true;
            }
        } else if (shape == SequenceTracks::Turn) {
            Vec3 euler = toEuler(Quat{value[0], value[1], value[2], value[3]});
            width(230);
            if (ImGui::DragFloat3("##turn", &euler.x, 0.5f, 0, 0, "%.1f")) {
                const Quat q = fromEuler(euler);
                key["v"] = {q.x, q.y, q.z, q.w};
                changed = true;
            }
        } else if (shape == SequenceTracks::Vector) {
            Vec4 v;
            for (std::size_t i = 0; i < value.size(); ++i) (&v.x)[i] = value[i].get<float>();
            width(230);
            if (ImGui::DragScalarN("##vector", ImGuiDataType_Float, &v.x, static_cast<int>(value.size()), 0.02f, nullptr, nullptr, "%.2f")) {
                for (std::size_t i = 0; i < value.size(); ++i) key["v"][i] = (&v.x)[i];
                changed = true;
            }
        } else if (value.is_number()) {
            float v = value.get<float>();
            width(120);
            if (ImGui::DragFloat("##number", &v, 0.02f)) {
                key["v"] = v;
                changed = true;
            }
        } else {
            text("##value", 220);
        }
        if (shape != SequenceTracks::Step) {
            static constexpr const char* kEase[] = {"smooth", "linear", "hold"};
            const std::string ease = key.value("ease", std::string("smooth"));
            width(90);
            if (ImGui::BeginCombo("##ease", ease.c_str())) {
                for (const char* n : kEase) {
                    if (ImGui::Selectable(n, ease == n)) {
                        key["ease"] = n;
                        changed = true;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("The way to the next key");
        }
    }
    return changed;
}

void Editor::drawSequencer(float dt) {
    Scene& s = world_.scene;
    if (const Entity e = primary(); s.valid(e) && s.get<Sequence>(e) != nullptr && s.info(e).uuid != sequence_ && !sequencePreview_) {
        sequence_ = s.info(e).uuid;
        sequenceTrack_ = sequenceKey_ = -1;
    }
    if (!beginPanel("Sequencer")) {
        if (!panels_["Sequencer"]) sequencePreview_ = sequencePlaying_ = false;
        return;
    }
    Entity owner = sequenceEntity();
    if (owner == kNoEntity && s.pool<Sequence>().size() > 0) {
        owner = s.pool<Sequence>().entities()[0];
        sequence_ = s.info(owner).uuid;
    }
    if (owner == kNoEntity) {
        sequencePreview_ = sequencePlaying_ = false;
        ImGui::TextWrapped("A sequence moves things over time: cutscenes, doors, elevators, light shows.");
        ImGui::BeginDisabled(playing());
        if (ImGui::Button(ICON_FA_PLUS "  New sequence")) deferred_.push_back([this] { runAction("Sequence"); });
        ImGui::EndDisabled();
        ImGui::End();
        return;
    }
    Sequence& q = *s.get<Sequence>(owner);
    const bool live = playing();
    if (live) sequencePreview_ = sequencePlaying_ = false;
    if (sequencePlaying_) {
        sequenceTime_ += dt * std::max(q.speed, 0.0f);
        if (sequenceTime_ >= q.length) {
            sequenceTime_ = q.loop ? std::fmod(sequenceTime_, std::max(q.length, 0.01f)) : q.length;
            sequencePlaying_ = q.loop;
        }
    }
    const float shownTime = live ? q.time : sequenceTime_;

    // Toolbar.
    ImGui::BeginDisabled(live);
    ImGui::SetNextItemWidth(150);
    if (ImGui::BeginCombo("##which", s.info(owner).name.c_str())) {
        for (const Entity e : s.pool<Sequence>().entities()) {
            ImGui::PushID(static_cast<int>(e));
            if (ImGui::Selectable(s.info(e).name.c_str(), e == owner)) {
                sequencePreview_ = sequencePlaying_ = false;
                sequence_ = s.info(e).uuid;
                sequenceTrack_ = sequenceKey_ = -1;
            }
            ImGui::PopID();
        }
        ImGui::Separator();
        if (ImGui::Selectable("New sequence")) deferred_.push_back([this] { runAction("Sequence"); });
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_FA_BACKWARD_STEP)) sequenceTime_ = 0;
    ImGui::SetItemTooltip("To the start");
    ImGui::SameLine();
    if (ImGui::Button(sequencePlaying_ ? ICON_FA_PAUSE "##run" : ICON_FA_PLAY "##run")) {
        sequencePlaying_ = !sequencePlaying_;
        if (sequencePlaying_) {
            sequencePreview_ = true;
            if (sequenceTime_ >= q.length) sequenceTime_ = 0;
        }
    }
    ImGui::SetItemTooltip("Play in the viewport, without starting the game");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(74);
    if (ImGui::DragFloat("##time", &sequenceTime_, 0.01f, 0, q.length, "%.2f s", ImGuiSliderFlags_AlwaysClamp)) sequencePreview_ = true;
    ImGui::SameLine(0, 4);
    ImGui::TextUnformatted("of");
    ImGui::SameLine(0, 4);
    ImGui::SetNextItemWidth(74);
    if (ImGui::DragFloat("##length", &q.length, 0.02f, 0.05f, 3600, "%.2f s", ImGuiSliderFlags_AlwaysClamp)) beginEdit("Sequence length");
    ImGui::SameLine();
    if (ImGui::Checkbox("Loop", &q.loop)) beginEdit("Loop sequence");
    ImGui::SameLine();
    if (ImGui::Checkbox("Play on start", &q.playOnStart)) beginEdit("Play on start");
    ImGui::SameLine(0, 16);
    if (ImGui::Checkbox("Preview", &sequencePreview_) && !sequencePreview_) sequencePlaying_ = false;
    ImGui::SetItemTooltip("Shows the scene at the playhead. Changing something that has a track then sets a key");
    ImGui::SameLine();
    if (ImGui::Checkbox("Shots", &sequenceThrough_)) posedTime_ = -1;
    ImGui::SetItemTooltip("Look through the cameras of the sequence");
    ImGui::SameLine(0, 16);
    if (ImGui::Button(ICON_FA_PLUS "  Track")) ImGui::OpenPopup("track");
    if (ImGui::BeginPopup("track")) {
        // Pages of the menu read the scene, changes come after.
        trackMenu(owner);
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button(ICON_FA_KEY "  Key")) deferred_.push_back([this] { keySelection(); });
    ImGui::SetItemTooltip("Set keys for all tracks of the selected object");
    ImGui::EndDisabled();

    // Timeline.
    const float footer = ImGui::GetFrameHeightWithSpacing() + 4;
    int removeTrack = -1;
    if (ImGui::BeginChild("timeline", ImVec2(0, -footer), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollWithMouse)) {
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const float wide = std::max(ImGui::GetContentRegionAvail().x - kNames - 14, 60.0f);
        const float fit = wide / std::max(q.length, 0.05f);
        const ImGuiIO& io = ImGui::GetIO();
        if (ImGui::IsWindowHovered() && io.MouseWheel != 0) {
            if (io.KeyCtrl) {
                const float under = (io.MousePos.x - origin.x - kNames) / (fit * sequenceZoom_) + sequenceScroll_;
                sequenceZoom_ = std::clamp(sequenceZoom_ * std::pow(1.2f, io.MouseWheel), 1.0f, 200.0f);
                sequenceScroll_ = under - (io.MousePos.x - origin.x - kNames) / (fit * sequenceZoom_);
            } else if (sequenceZoom_ > 1 && io.KeyShift) {
                sequenceScroll_ -= io.MouseWheel * wide * 0.15f / (fit * sequenceZoom_);
            } else {
                ImGui::SetScrollY(ImGui::GetScrollY() - io.MouseWheel * kRow * 2);
            }
        }
        const float scale = fit * sequenceZoom_;
        sequenceScroll_ = std::clamp(sequenceScroll_, 0.0f, std::max(q.length - wide / scale, 0.0f));
        const float left = origin.x + kNames;
        const auto xOf = [&](float t) { return left + (t - sequenceScroll_) * scale; };
        const auto timeAt = [&](float x) {
            const float t = std::clamp((x - left) / scale + sequenceScroll_, 0.0f, q.length);
            return io.KeyCtrl ? t : std::round(t * 20) / 20;
        };

        // Ruler.
        ImGui::SetCursorScreenPos(ImVec2(left, origin.y));
        ImGui::InvisibleButton("ruler", ImVec2(wide, 22));
        if (ImGui::IsItemActive() && !live) {
            sequenceTime_ = timeAt(io.MousePos.x);
            sequencePreview_ = true;
            sequencePlaying_ = false;
        }
        float step = 0.05f;
        for (const float candidate : {0.05f, 0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 5.0f, 10.0f, 30.0f, 60.0f, 300.0f}) {
            step = candidate;
            if (candidate * scale > 56) break;
        }
        const float bottom = origin.y + 22 + kRow * static_cast<float>(std::max<std::size_t>(q.tracks.size(), 1));
        draw->PushClipRect(ImVec2(left - 1, ImGui::GetWindowPos().y), ImVec2(left + wide + 8, ImGui::GetWindowPos().y + ImGui::GetWindowHeight()), true);
        for (int i = static_cast<int>(sequenceScroll_ / step); static_cast<float>(i) * step <= q.length + 1e-3f; ++i) {
            const float x = xOf(static_cast<float>(i) * step);
            if (x > left + wide + 8) break;
            char label[24];
            std::snprintf(label, sizeof label, step < 0.1f ? "%.2f" : (step < 1 ? "%.1f" : "%.0f"), static_cast<double>(static_cast<float>(i) * step));
            draw->AddLine(ImVec2(x, origin.y + 14), ImVec2(x, bottom), IM_COL32(255, 255, 255, 18));
            draw->AddText(ImVec2(x + 3, origin.y), IM_COL32(170, 172, 178, 255), label);
        }
        draw->PopClipRect();

        // Tracks.
        for (std::size_t n = 0; n < q.tracks.size(); ++n) {
            Json& track = q.tracks[n];
            if (!track.is_object() || !track.contains("keys") || !track["keys"].is_array()) continue;
            ImGui::PushID(static_cast<int>(n));
            const float y = origin.y + 22 + kRow * static_cast<float>(n);
            const SequenceTracks::Kind kind = kindOf(track);
            const bool chosen = sequenceTrack_ == static_cast<int>(n);
            const Entity target = kind == SequenceTracks::Value || kind == SequenceTracks::Clip ? sequenceTarget(s, owner, track) : owner;
            const bool lost = target == kNoEntity;
            if (chosen) draw->AddRectFilled(ImVec2(origin.x, y), ImVec2(left + wide + 8, y + kRow), IM_COL32(255, 138, 30, 28), 4);
            draw->AddLine(ImVec2(origin.x, y + kRow), ImVec2(left + wide + 8, y + kRow), IM_COL32(255, 255, 255, 12));
            ImGui::SetCursorScreenPos(ImVec2(origin.x, y));
            ImGui::SetNextItemAllowOverlap();
            if (ImGui::InvisibleButton("name", ImVec2(kNames - 26, kRow))) {
                sequenceTrack_ = static_cast<int>(n);
                sequenceKey_ = -1;
                if (s.valid(target) && target != owner) deferred_.push_back([this, target] { select(target); });
            }
            const bool over = ImGui::IsItemHovered();
            draw->PushClipRect(ImVec2(origin.x, y), ImVec2(left - 28, y + kRow), true);
            draw->AddText(ImVec2(origin.x + 6, y + 4), lost ? IM_COL32(255, 115, 96, 255) : IM_COL32(150, 152, 158, 255), iconOf(kind));
            draw->AddText(ImVec2(origin.x + 28, y + 4), lost ? IM_COL32(255, 115, 96, 255) : ImGui::GetColorU32(ImGuiCol_Text), titleOf(track).c_str());
            draw->PopClipRect();
            if (over && lost) ImGui::SetTooltip("There is no object with this name");
            ImGui::SetCursorScreenPos(ImVec2(left - 26, y + 2));
            ImGui::PushStyleColor(ImGuiCol_Button, 0);
            ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(150, 152, 158, chosen || over ? 255 : 90));
            ImGui::BeginDisabled(live);
            if (ImGui::SmallButton(ICON_FA_TRASH)) removeTrack = static_cast<int>(n);
            ImGui::EndDisabled();
            ImGui::PopStyleColor(2);
            ImGui::SetItemTooltip("Remove the track");

            // Keys. Drawn over the row, which adds one on a double click.
            Json& keys = track["keys"];
            draw->PushClipRect(ImVec2(left - 6, y), ImVec2(left + wide + 8, y + kRow), true);
            bool taken = false;
            for (std::size_t k = 0; k < keys.size(); ++k) {
                const float t = keys[k].value("t", 0.0f);
                const float x = xOf(t);
                if (x < left - 6 || x > left + wide + 8) continue;
                const float my = y + kRow * 0.5f;
                const bool active = chosen && sequenceKey_ == static_cast<int>(k);
                std::string caption;
                if (kind == SequenceTracks::Camera) caption = keys[k].value("name", std::string("Game"));
                else if (kind != SequenceTracks::Value && keys[k].contains("v") && keys[k]["v"].is_string()) caption = keys[k]["v"].get<std::string>();
                const float length = kind == SequenceTracks::Text ? keys[k].value("length", 3.0f) : (kind == SequenceTracks::Camera ? keys[k].value("blend", 0.0f) : 0.0f);
                if (length > 0) draw->AddRectFilled(ImVec2(x, y + 5), ImVec2(xOf(t + length), y + kRow - 5), IM_COL32(255, 138, 30, kind == SequenceTracks::Text ? 60 : 36), 3);
                if (!caption.empty()) draw->AddText(ImVec2(x + 9, y + 4), IM_COL32(205, 206, 210, 255), caption.c_str());
                draw->AddQuadFilled(ImVec2(x, my - 6), ImVec2(x + 6, my), ImVec2(x, my + 6), ImVec2(x - 6, my), active ? IM_COL32(255, 255, 255, 255) : kOrange);
                ImGui::PushID(static_cast<int>(k));
                ImGui::SetCursorScreenPos(ImVec2(x - 7, y));
                ImGui::InvisibleButton("key", ImVec2(14, kRow));
                taken = taken || ImGui::IsItemHovered() || ImGui::IsItemActive();
                if (ImGui::IsItemActivated()) {
                    sequenceTrack_ = static_cast<int>(n);
                    sequenceKey_ = static_cast<int>(k);
                }
                if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3) && !live) {
                    const float to = timeAt(io.MousePos.x);
                    if (to != t) {
                        keys[k]["t"] = to;
                        beginEdit("Move key");
                    }
                }
                ImGui::PopID();
            }
            draw->PopClipRect();
            if (!live && !taken && ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(ImVec2(left, y), ImVec2(left + wide, y + kRow)) && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
                // What the track shows at that time already, so a new key changes nothing by itself.
                const float t = timeAt(io.MousePos.x);
                Json value;
                const SequenceTracks tracks = SequenceTracks::read(s, owner);
                for (const SequenceTracks::Track& r : tracks.tracks) {
                    if (r.source != n) continue;
                    if (kind == SequenceTracks::Value) value = sampleJson(r, t);
                    else value = r.keys.back().raw;
                }
                Json head = track;
                head.erase("keys");
                if (kind == SequenceTracks::Camera && !keys.empty()) {
                    value = keys.back();
                    value.erase("blend");
                }
                deferred_.push_back([this, head, value, t] {
                    sequenceTime_ = t;
                    addKey(head, value);
                });
            }
            ImGui::PopID();
        }
        const float x = xOf(shownTime);
        if (x >= left - 1 && x <= left + wide + 8) {
            draw->AddLine(ImVec2(x, origin.y + 4), ImVec2(x, bottom), IM_COL32(255, 255, 255, 220), 1.5f);
            draw->AddTriangleFilled(ImVec2(x - 6, origin.y + 2), ImVec2(x + 6, origin.y + 2), ImVec2(x, origin.y + 12), IM_COL32(255, 255, 255, 230));
        }
        if (q.tracks.empty()) draw->AddText(ImVec2(origin.x + 6, origin.y + 26), IM_COL32(150, 152, 158, 255), "Select an object and add a track for it");
        ImGui::SetCursorScreenPos(ImVec2(origin.x, bottom + 4));
        ImGui::Dummy(ImVec2(1, 1));
    }
    ImGui::EndChild();

    // The chosen key.
    if (sequenceTrack_ >= 0 && static_cast<std::size_t>(sequenceTrack_) < q.tracks.size()) {
        Json& track = q.tracks[static_cast<std::size_t>(sequenceTrack_)];
        const bool valid = track.contains("keys") && sequenceKey_ >= 0 && static_cast<std::size_t>(sequenceKey_) < track["keys"].size();
        if (valid) {
            ImGui::BeginDisabled(live);
            if (keyFields(owner, track, track["keys"][static_cast<std::size_t>(sequenceKey_)])) beginEdit("Edit key");
            ImGui::SameLine(0, 10);
            const bool pressed = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Delete, false);
            if ((ImGui::Button(ICON_FA_TRASH "##key") || pressed) && !live) {
                deferred_.push_back([this, owner, n = static_cast<std::size_t>(sequenceTrack_), k = static_cast<std::size_t>(sequenceKey_)] {
                    Sequence* now = world_.scene.valid(owner) ? world_.scene.get<Sequence>(owner) : nullptr;
                    if (now == nullptr || n >= now->tracks.size() || k >= now->tracks[n]["keys"].size()) return;
                    const Snapshot before = capture({owner});
                    now->tracks[n]["keys"].erase(k);
                    if (now->tracks[n]["keys"].empty()) now->tracks.erase(n);
                    sequenceKey_ = -1;
                    record("Delete key", before, {});
                });
            }
            ImGui::SetItemTooltip("Delete the key");
            ImGui::EndDisabled();
        } else {
            ImGui::TextDisabled("Double click in a row to add a key. Drag keys to move them, hold Ctrl for fine steps, Ctrl and wheel to zoom.");
        }
    }
    if (removeTrack >= 0) {
        deferred_.push_back([this, owner, n = static_cast<std::size_t>(removeTrack)] {
            Sequence* now = world_.scene.valid(owner) ? world_.scene.get<Sequence>(owner) : nullptr;
            if (now == nullptr || n >= now->tracks.size()) return;
            const Snapshot before = capture({owner});
            now->tracks.erase(n);
            sequenceTrack_ = sequenceKey_ = -1;
            record("Remove track", before, {});
        });
    }
    ImGui::End();
}

}  // namespace orange
