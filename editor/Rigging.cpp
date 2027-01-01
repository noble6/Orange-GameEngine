// Bones in the viewport: placing them, painting which skin they hold, and posing them for clips.
#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>

#include "editor/Editor.h"
#include "editor/Lens.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace orange {
namespace {

std::size_t at(int i) { return static_cast<std::size_t>(i); }
constexpr ImU32 kOrange = IM_COL32(255, 138, 30, 255);

Quat turnOf(const Mat4& m) {
    Vec3 p, s;
    Quat q;
    decomposeTransform(m, p, q, s);
    return normalized(q);
}

// Where a bone would be if it were not posed itself, with everything above it as it is now.
Mat4 unposed(const ShapeBones& b, int bone, const std::vector<Mat4>& now) {
    const int up = b.bones[at(bone)].parent;
    return up >= 0 ? now[at(up)] * (inverse(b.rest(up)) * b.rest(bone)) : b.rest(bone);
}

Vec3 endOf(const ShapeBones& b, int bone, const Mat4& m) { return transformPoint(m, {0, length(b.bones[at(bone)].to - b.bones[at(bone)].from), 0}); }

// From blue for nothing over green to red for all of it.
ImU32 warmth(float share) {
    const float h = (1 - std::clamp(share, 0.0f, 1.0f)) * 0.66f;
    float r = 0, g = 0, b = 0;
    ImGui::ColorConvertHSVtoRGB(h, 0.85f, 0.35f + 0.55f * std::clamp(share * 2, 0.0f, 1.0f), r, g, b);
    return ImColor(r, g, b, 0.93f);
}

bool wideButton(const char* text, bool active, float width, const char* tip) {
    if (active) ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(255, 138, 30, 110));
    const bool pressed = ImGui::Button(text, ImVec2(width, 0));
    if (active) ImGui::PopStyleColor();
    ImGui::SetItemTooltip("%s", tip);
    return pressed;
}

}  // namespace

// ---- Changes --------------------------------------------------------------------------------------------

void Editor::setRigTool(int tool) {
    Entity e = kNoEntity;
    const ShapeAsset* s = playing() ? nullptr : editedShape(&e);
    if (s == nullptr || (tool != 0 && s->bones.empty())) return;
    if (!modeling_) setModeling(true);
    settleModel();
    modelTool_ = tool;
    modelLine_.clear();
    rig_.hover = -1;
    if (tool == kPose && gizmo_ != 1) gizmo_ = 2;
    if (tool == kPlaceBones && gizmo_ == 0) gizmo_ = 1;
}

bool Editor::changeBones(const std::string& label, const std::function<bool(ShapeState&)>& change) {
    settleModel();
    updateEdit();
    ShapeAsset* s = playing() ? nullptr : editedShape();
    if (s == nullptr) return false;
    const auto before = std::make_shared<const ShapeState>(shapeState(*s));
    ShapeState now = *before;
    if (!change(now)) return false;
    if (now.bones.bones == before->bones.bones && now.mesh.weights == before->mesh.weights) {
        s->bones = now.bones;
        s->unsaved = true;
        world_.assets.clipsChanged(*s);
    } else {
        showShape(s->name, now, true);
    }
    pushShape(label, s->name, before);
    return true;
}

// Bones need somebody who plays them, so that is one step with adding them.
bool Editor::addBones(ShapeBones bones) {
    settleModel();
    updateEdit();
    Entity e = kNoEntity;
    ShapeAsset* s = playing() ? nullptr : editedShape(&e);
    if (s == nullptr || !s->bones.empty() || bones.empty()) return false;
    const auto was = std::make_shared<const ShapeState>(shapeState(*s));
    const Snapshot before = capture({e});
    ShapeState now = *was;
    now.bones = std::move(bones);
    now.bones.share(now.mesh);
    showShape(s->name, now, true);
    Animator* a = world_.scene.get<Animator>(e);
    if (a == nullptr) a = &world_.scene.add<Animator>(e);
    a->rig = s->name;
    world_.scene.pool<Animator>().touch(e);
    record("Add bones", before, {});
    undo_.back().shape = s->name;
    undo_.back().shapeBefore = was;
    undo_.back().shapeAfter = std::make_shared<const ShapeState>(std::move(now));
    rig_ = Rigging{};
    rig_.shape = s->name;
    rig_.bone = 0;
    setRigTool(kPlaceBones);
    return true;
}

void Editor::removeBones() {
    settleModel();
    updateEdit();
    Entity e = kNoEntity;
    ShapeAsset* s = playing() ? nullptr : editedShape(&e);
    if (s == nullptr || s->bones.empty()) return;
    const auto was = std::make_shared<const ShapeState>(shapeState(*s));
    const Snapshot before = capture({e});
    ShapeState now = *was;
    now.bones = {};
    now.mesh.weights.clear();
    showShape(s->name, now, true);
    if (const Animator* a = world_.scene.get<Animator>(e); a != nullptr && a->rig == s->name) world_.scene.remove<Animator>(e);
    record("Remove bones", before, {});
    undo_.back().shape = s->name;
    undo_.back().shapeBefore = was;
    undo_.back().shapeAfter = std::make_shared<const ShapeState>(std::move(now));
    rig_ = Rigging{};
    modelTool_ = 0;
}

// What is shown of these bones becomes a key where the clip stands.
void Editor::keyPose(const std::string& label, const std::vector<int>& bones) {
    if (rig_.clip < 0 || bones.empty()) return;
    const ShapeBones::Pose pose = rig_.pose;
    const int clip = rig_.clip;
    const float time = rig_.time;
    changeBones(label, [&](ShapeState& now) {
        if (clip >= static_cast<int>(now.bones.clips.size())) return false;
        for (const int b : bones) now.bones.setKey(clip, b, time, b < static_cast<int>(pose.size()) ? pose[at(b)] : BonePose{});
        return true;
    });
}

void Editor::holdPose() {
    auto& held = world_.animation.held;
    held.clear();
    Entity e = kNoEntity;
    const ShapeAsset* s = modelActive() ? editedShape(&e) : nullptr;
    if (s == nullptr || s->bones.empty()) return;
    const ShapeBones& b = s->bones;
    const int count = static_cast<int>(b.bones.size());
    if (rig_.shape != s->name) {
        const ShapeBones::Pose copied = std::move(rig_.copied);
        rig_ = Rigging{};
        rig_.shape = s->name;
        rig_.copied = copied;
    }
    // Undo can have taken away what was selected.
    if (rig_.bone >= count) rig_.bone = count - 1;
    if (rig_.clip >= static_cast<int>(b.clips.size())) rig_.clip = static_cast<int>(b.clips.size()) - 1;
    if (rig_.clip >= 0) rig_.time = std::clamp(rig_.time, 0.0f, b.clips[at(rig_.clip)].length);
    if (rig_.pose.size() != b.bones.size()) rig_.pose.assign(b.bones.size(), {});
    if (rig_.clip >= 0 && !rig_.dragging) b.sample(rig_.clip, rig_.time, rig_.pose);
    const Entity owner = AnimationSystem::animatorOf(world_.scene, e);
    const Rig* rig = owner != kNoEntity && world_.scene.get<Animator>(owner)->rig == s->name ? world_.assets.rig(s->name) : nullptr;
    if (rig == nullptr || rig->nodes.size() != b.bones.size()) return;
    std::vector<BonePose>& out = held[owner];
    for (std::size_t i = 0; i < rig->nodes.size(); ++i) {
        const BonePose& rest = rig->nodes[i].rest;
        const BonePose p = modelTool_ == kPose ? rig_.pose[i] : BonePose{};
        out.push_back({rest.position + rotate(rest.rotation, p.position), normalized(rest.rotation * p.rotation), p.scale});
    }
}

// ---- The mouse ------------------------------------------------------------------------------------------

void Editor::dragBone(const Mat4& by) {
    ShapeAsset* s = editedShape();
    if (s == nullptr || rig_.base == nullptr || rig_.bone < 0) return;
    const int b = rig_.bone;
    if (modelTool_ == kPlaceBones) {
        ShapeBones now = rig_.base->bones;
        if (b >= static_cast<int>(now.bones.size())) return;
        const ShapeBones::Bone was = now.bones[at(b)];
        const int other = rig_.both ? now.mirrorOf(b) : -1;
        const auto flip = [](const Vec3& p) { return Vec3{-p.x, p.y, p.z}; };
        for (const bool end : {false, true}) {
            if (rig_.end != 0 && (rig_.end == 2) != end) continue;
            const Vec3 to = transformPoint(by, end ? was.to : was.from);
            now.moveEnd(b, end, to);
            if (other >= 0 && other != b) now.moveEnd(other, end, flip(to));
        }
        s->bones = std::move(now);  // The skin follows when it is let go.
        return;
    }
    // A pose.
    const ShapeBones& bones = s->bones;
    ShapeBones::Pose pose = rig_.basePose;
    std::vector<Mat4> nodes;
    bones.place(pose, nodes);
    const Mat4 target = by * nodes[at(b)];
    if (gizmo_ == 2 && rig_.gizmo) {
        pose[at(b)].rotation = normalized(conjugate(turnOf(unposed(bones, b, nodes))) * turnOf(target));
    } else if (gizmo_ == 3 && rig_.gizmo) {
        Vec3 p, k, had;
        Quat q;
        decomposeTransform(target, p, q, k);
        decomposeTransform(nodes[at(b)], p, q, had);
        const auto ratio = [](float x, float y) { return std::clamp(std::fabs(x) / std::max(std::fabs(y), 1e-6f), 0.01f, 100.0f); };
        BonePose& mine = pose[at(b)];
        mine.scale = {mine.scale.x * ratio(k.x, had.x), mine.scale.y * ratio(k.y, had.y), mine.scale.z * ratio(k.z, had.z)};
    } else {
        bones.reach(pose, b, translationOf(target), rig_.chain);
    }
    rig_.pose = std::move(pose);
}

void Editor::endRigDrag() {
    if (rig_.stroke) {
        rig_.stroke = false;
        ShapeAsset* s = editedShape();
        if (s != nullptr && rig_.base != nullptr && !(s->mesh.weights == rig_.base->mesh.weights)) {
            s->unsaved = true;
            world_.assets.shapeChanged(*s);
            pushShape("Paint skin", s->name, std::exchange(rig_.base, nullptr));
        }
        rig_.base = nullptr;
        return;
    }
    if (!std::exchange(rig_.dragging, false)) return;
    const auto from = std::exchange(rig_.before, nullptr);
    const auto last = std::exchange(rig_.base, nullptr);
    const auto base = from != nullptr ? from : last;
    ShapeAsset* s = world_.assets.shape(rig_.shape);
    rig_.gizmo = false;
    if (s == nullptr || base == nullptr || !rig_.moved) return;
    if (modelTool_ == kPlaceBones) {
        s->unsaved = true;
        world_.assets.shapeChanged(*s);
        pushShape("Move bone", s->name, base);
        return;
    }
    if (rig_.clip < 0) return;  // Only tried out.
    std::vector<int> changed;
    for (std::size_t i = 0; i < rig_.pose.size() && i < rig_.basePose.size(); ++i) {
        if (std::memcmp(&rig_.pose[i], &rig_.basePose[i], sizeof(BonePose)) != 0) changed.push_back(static_cast<int>(i));
    }
    keyPose("Pose", changed);
}

bool Editor::rigView(const ImVec2& origin, const ImVec2& size, bool hovered) {
    Entity e = kNoEntity;
    ShapeAsset* s = editedShape(&e);
    if (s == nullptr || s->bones.empty()) {
        modelTool_ = 0;
        return false;
    }
    if (rig_.shape != s->name) holdPose();
    modelCache();
    const ImGuiIO& io = ImGui::GetIO();
    const Mat4 w = world_.scene.transform(e).world;
    if (modelTool_ == kPaintSkin) {
        paintSkin(*s, origin, size, w, hovered);
        return rig_.stroke || (rig_.face >= 0 && !io.KeyAlt);
    }
    std::vector<Mat4> nodes;
    s->bones.place(modelTool_ == kPose ? rig_.pose : ShapeBones::Pose{}, nodes);
    rigGizmo(*s, w, nodes, origin, size);
    if (flying_) return false;
    const Lens lens(editorView(), origin, size, w);

    // What the mouse is on: the end of a bone, or else the bone.
    const bool free = hovered && !io.KeyAlt && !rig_.dragging && !(gizmo_ != 0 && rig_.bone >= 0 && (ImGuizmo::IsOver() || ImGuizmo::IsUsing())) && !ImGuizmo::IsViewManipulateHovered() && !ImGuizmo::IsUsingViewManipulate();
    if (!rig_.dragging) rig_.hover = -1, rig_.hoverEnd = 0;
    if (free) {
        float best = 9;
        for (int i = 0; i < static_cast<int>(nodes.size()); ++i) {
            const Vec3 a = translationOf(nodes[at(i)]), b = endOf(s->bones, i, nodes[at(i)]);
            ImVec2 p;
            if (modelTool_ == kPlaceBones) {
                for (const int end : {1, 2}) {
                    if (!lens.at(end == 1 ? a : b, p)) continue;
                    // A start that hangs on the end of another one is that end.
                    const float d = std::hypot(p.x - io.MousePos.x, p.y - io.MousePos.y) + (end == 1 && s->bones.bones[at(i)].parent >= 0 ? 0.5f : 0);
                    if (d >= best) continue;
                    best = d;
                    rig_.hover = i;
                    rig_.hoverEnd = end;
                }
            }
        }
        best = 9;
        for (int i = 0; i < static_cast<int>(nodes.size()) && rig_.hoverEnd == 0; ++i) {
            ImVec2 p, q;
            float t = 0;
            if (!lens.line(translationOf(nodes[at(i)]), endOf(s->bones, i, nodes[at(i)]), p, q)) continue;
            if (const float d = toSegment(io.MousePos, p, q, t); d < best) best = d, rig_.hover = i;
        }
    }
    if (free && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        rig_.bone = rig_.hover;
        rig_.end = rig_.hoverEnd;
        if (rig_.bone >= 0) {
            updateEdit();
            rig_.dragging = true;
            rig_.moved = rig_.gizmo = false;
            rig_.from = io.MousePos;
            rig_.base = std::make_shared<const ShapeState>(shapeState(*s));
            rig_.basePose = rig_.pose;
            rig_.held = rig_.end == 2 ? endOf(s->bones, rig_.bone, nodes[at(rig_.bone)]) : translationOf(nodes[at(rig_.bone)]);
            if (modelTool_ == kPose) rig_.playing = false;
        }
        return true;
    }
    if (rig_.dragging && !rig_.gizmo) {
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            endRigDrag();
        } else if (rig_.moved || std::hypot(io.MousePos.x - rig_.from.x, io.MousePos.y - rig_.from.y) > 4) {
            if (!rig_.moved && modelTool_ == kPlaceBones && io.KeyShift && rig_.end == 2) {
                // Something new grows out of its end, and on the other side as well.
                ShapeState grown = *rig_.base;
                const auto grow = [&](int from) {
                    const ShapeBones::Bone& b = grown.bones.bones[at(from)];
                    return grown.bones.add(b.name, from, b.to, b.to + normalizedOrZero(b.to - b.from) * std::max(length(b.to - b.from) * 0.01f, 1e-4f));
                };
                const int other = rig_.both ? grown.bones.mirrorOf(rig_.bone) : -1;
                const int made = grow(rig_.bone);
                if (made >= 0) {
                    if (other >= 0 && other != rig_.bone) {
                        if (const int twin = grow(other); twin >= 0) {
                            grown.bones.bones[at(twin)].name.clear();  // Or its own name would not be free.
                            grown.bones.bones[at(twin)].name = grown.bones.freeName(ShapeBones::otherSide(grown.bones.bones[at(made)].name));
                        }
                    }
                    rig_.bone = made;
                    // The base has it already. What is undone is the whole step, so that one is kept apart.
                    rig_.before = rig_.base;
                    rig_.base = std::make_shared<const ShapeState>(std::move(grown));
                }
            }
            rig_.moved = true;
            // In the plane of the picture, at the depth of what was taken.
            const CameraView view = editorView();
            const Vec3 middle = transformPoint(w, rig_.held);
            const float unit = std::max(dot(middle - view.position, rotate(view.rotation, {0, 0, -1})), 0.05f) / lens.scale;
            Vec3 by = rotate(view.rotation, Vec3{(io.MousePos.x - rig_.from.x) * unit, (rig_.from.y - io.MousePos.y) * unit, 0});
            Vec3 to = middle + by;
            if (snap_ != io.KeyCtrl && modelTool_ == kPlaceBones) to = {std::round(to.x / snapMove_) * snapMove_, std::round(to.y / snapMove_) * snapMove_, std::round(to.z / snapMove_) * snapMove_};
            dragBone(composeTransform(transformPoint(inverse(w), to) - rig_.held, {}, {1, 1, 1}));
        }
        return true;
    }
    return rig_.dragging;
}

void Editor::rigGizmo(const ShapeAsset& s, const Mat4& world, const std::vector<Mat4>& nodes, const ImVec2& origin, const ImVec2& size) {
    if (gizmo_ == 0 || rig_.bone < 0 || rig_.bone >= static_cast<int>(nodes.size()) || (rig_.dragging && !rig_.gizmo) || flying_) return;
    if (modelTool_ == kPlaceBones && rig_.end != 0 && gizmo_ != 1) return;  // The end of a bone is only a place.
    const Mat4& node = nodes[at(rig_.bone)];
    if (!rig_.dragging) {
        const Vec3 p = rig_.end == 2 && modelTool_ == kPlaceBones ? endOf(s.bones, rig_.bone, node) : translationOf(node);
        dragStart_ = dragNow_ = composeTransform(transformPoint(world, p), localSpace_ || gizmo_ == 3 ? turnOf(world * node) : Quat{}, {1, 1, 1});
    }
    ImGuizmo::SetOrthographic(false);
    ImGuizmo::SetDrawlist();
    ImGuizmo::SetRect(origin.x, origin.y, size.x, size.y);
    const Mat4 view = SceneRenderer::viewMatrix(editorView());
    const Mat4 projection = gizmoProjection(60, size.x / size.y);
    const ImGuizmo::OPERATION op = gizmo_ == 1 ? ImGuizmo::TRANSLATE : (gizmo_ == 2 ? ImGuizmo::ROTATE : ImGuizmo::SCALE);
    const float step = gizmo_ == 1 ? snapMove_ : (gizmo_ == 2 ? snapAngle_ : snapScale_);
    const float steps[3] = {step, step, step};
    const bool changed = ImGuizmo::Manipulate(&view.m[0][0], &projection.m[0][0], op, localSpace_ || gizmo_ == 3 ? ImGuizmo::LOCAL : ImGuizmo::WORLD, &dragNow_.m[0][0], nullptr, snap_ != ImGui::GetIO().KeyCtrl ? steps : nullptr);
    const bool used = ImGuizmo::IsUsing();
    if (used && !rig_.dragging) {
        updateEdit();
        rig_.dragging = rig_.gizmo = true;
        rig_.moved = rig_.playing = false;
        rig_.base = std::make_shared<const ShapeState>(shapeState(s));
        rig_.basePose = rig_.pose;
    }
    if (rig_.gizmo && changed) {
        rig_.moved = true;
        dragBone(inverse(world) * (dragNow_ * inverse(dragStart_)) * world);
    }
    if (rig_.gizmo && !used) endRigDrag();
}

void Editor::paintSkin(ShapeAsset& s, const ImVec2& origin, const ImVec2& size, const Mat4& world, bool hovered) {
    const ImGuiIO& io = ImGui::GetIO();
    const std::size_t n = s.mesh.points.size();
    if (rig_.version != modelParts_.version || rig_.beside.size() != n) {
        rig_.version = modelParts_.version;
        rig_.beside.assign(n, {});
        rig_.normals.assign(n, {});
        for (const auto& [x, faces] : modelParts_.edges) {
            rig_.beside[at(x.first)].push_back(x.second);
            rig_.beside[at(x.second)].push_back(x.first);
        }
        for (std::size_t f = 0; f < s.mesh.faces.size(); ++f) {
            for (const int p : s.mesh.faces[f].points) rig_.normals[at(p)] += modelParts_.normals[f];
        }
        for (Vec3& v : rig_.normals) v = normalizedOrZero(v);
    }
    if (s.mesh.weights.size() != n) s.mesh.weights.assign(n, {});
    const Mat4 inv = inverse(world);
    const CameraView view = editorView();
    const float x = (io.MousePos.x - origin.x) / size.x * 2 - 1, y = 1 - (io.MousePos.y - origin.y) / size.y * 2, t = std::tan(radians(view.fov) * 0.5f);
    const Vec3 eye = transformPoint(inv, view.position), way = transformDirection(inv, rotate(view.rotation, Vec3{x * t * size.x / size.y, y * t, -1}));
    rig_.face = -1;
    if ((hovered || rig_.stroke) && !flying_) {
        float distance = FLT_MAX;
        rig_.face = rayFace(s.mesh, modelParts_.triangles, eye, way, distance);
        if (rig_.face >= 0) {
            rig_.at = eye + way * distance;
            rig_.normal = modelParts_.normals[at(rig_.face)];
        }
    }
    if (hovered && rig_.face >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (io.KeyAlt) {
            // The bone that holds most here.
            int nearest = s.mesh.faces[at(rig_.face)].points[0];
            for (const int p : s.mesh.faces[at(rig_.face)].points) {
                if (lengthSquared(s.mesh.points[at(p)] - rig_.at) < lengthSquared(s.mesh.points[at(nearest)] - rig_.at)) nearest = p;
            }
            const PolyWeights& pw = s.mesh.weights[at(nearest)];
            rig_.bone = pw.bone[at(static_cast<int>(std::max_element(pw.share.begin(), pw.share.end()) - pw.share.begin()))];
        } else if (rig_.bone >= 0) {
            updateEdit();
            rig_.base = std::make_shared<const ShapeState>(shapeState(s));
            rig_.stroke = true;
        }
    }
    if (rig_.stroke && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        endRigDrag();
        return;
    }
    if (!io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket)) rig_.radius = std::max(rig_.radius / 1.15f, 0.002f);
        if (ImGui::IsKeyPressed(ImGuiKey_RightBracket)) rig_.radius = std::min(rig_.radius * 1.15f, 100.0f);
    }
    if (!rig_.stroke || rig_.face < 0) return;
    const float radius = rig_.radius / std::max(worldScale(world), 1e-6f);
    const int brush = io.KeyCtrl ? 2 : (io.KeyShift ? 1 - std::min(rig_.brush, 1) : rig_.brush);
    const float much = std::clamp(rig_.strength * std::min(io.DeltaTime, 0.05f) * 12, 0.0f, 1.0f);
    const int other = s.bones.mirrorOf(rig_.bone);
    std::vector<std::pair<int, float>> even;
    for (const bool twin : {false, true}) {
        if (twin && (!rig_.both || other < 0)) break;
        const Vec3 c = twin ? Vec3{-rig_.at.x, rig_.at.y, rig_.at.z} : rig_.at, up = twin ? Vec3{-rig_.normal.x, rig_.normal.y, rig_.normal.z} : rig_.normal;
        for (std::size_t i = 0; i < n; ++i) {
            const float d = length(s.mesh.points[i] - c) / radius;
            if (d >= 1 || dot(rig_.normals[i], up) < -0.2f) continue;  // Not through to the other side of an arm.
            const float share = much * (1 - d * d) * (1 - d * d);
            if (brush == 2) even.emplace_back(static_cast<int>(i), share);
            else ShapeBones::paint(s.mesh, static_cast<int>(i), twin ? other : rig_.bone, brush == 0 ? 1.0f : 0.0f, share);
        }
    }
    if (!even.empty()) ShapeBones::soften(s.mesh, rig_.beside, even);
}

// ---- What is seen of it ---------------------------------------------------------------------------------

void Editor::rigOverlay(const ImVec2& origin, const ImVec2& size) {
    Entity e = kNoEntity;
    const ShapeAsset* s = editedShape(&e);
    if (s == nullptr || s->bones.empty()) return;
    ImDrawList* list = ImGui::GetWindowDrawList();
    const Mat4& w = world_.scene.transform(e).world;
    const CameraView view = editorView();
    const Lens lens(view, origin, size, w);
    const Vec3 eye = transformPoint(inverse(w), view.position);
    if (modelTool_ == kPaintSkin && s->mesh.weights.size() == s->mesh.points.size() && modelParts_.triangles.size() == s->mesh.faces.size()) {
        // From the back to the front.
        std::vector<std::pair<float, std::size_t>> order;
        for (std::size_t f = 0; f < s->mesh.faces.size(); ++f) {
            const Vec3& p = s->mesh.points[at(s->mesh.faces[f].points[0])];
            if (dot(modelParts_.normals[f], eye - p) > 0) order.emplace_back(-lengthSquared(s->mesh.center(static_cast<int>(f)) - eye), f);
        }
        std::sort(order.begin(), order.end());
        const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
        for (const auto& [far, f] : order) {
            const std::vector<int>& p = s->mesh.faces[f].points;
            const std::vector<int>& t = modelParts_.triangles[f];
            for (std::size_t i = 0; i + 2 < t.size(); i += 3) {
                ImVec2 c[3];
                bool good = true;
                for (std::size_t k = 0; k < 3; ++k) good = good && lens.at(s->mesh.points[at(p[at(t[i + k])])], c[k]);
                if (!good) continue;
                list->PrimReserve(3, 3);
                const unsigned first = list->_VtxCurrentIdx;
                for (unsigned k = 0; k < 3; ++k) list->PrimWriteIdx(static_cast<ImDrawIdx>(first + k));
                for (std::size_t k = 0; k < 3; ++k) list->PrimWriteVtx(c[k], white, warmth(s->mesh.weights[at(p[at(t[i + k])])].of(rig_.bone)));
            }
        }
    }
    std::vector<Mat4> nodes;
    s->bones.place(modelTool_ == kPose ? rig_.pose : ShapeBones::Pose{}, nodes);
    for (int i = 0; i < static_cast<int>(nodes.size()); ++i) {
        const Mat4& m = nodes[at(i)];
        const Vec3 a = translationOf(m), b = endOf(s->bones, i, m);
        const bool mine = i == rig_.bone, hot = i == rig_.hover;
        const ImU32 color = mine ? kOrange : (hot ? IM_COL32(255, 200, 140, 255) : IM_COL32(225, 228, 238, 235));
        const int parent = s->bones.bones[at(i)].parent;
        ImVec2 p, q;
        if (parent >= 0) {
            // What it hangs on, if that is somewhere else.
            const Vec3 up = endOf(s->bones, parent, nodes[at(parent)]);
            if (lengthSquared(up - a) > 1e-8f && lens.line(up, a, p, q)) list->AddLine(p, q, IM_COL32(200, 205, 220, 80), 1);
        }
        // Thick near its start, so that one sees where it goes.
        const float wide = length(b - a) * 0.09f;
        const Vec3 neck = a + (b - a) * 0.15f, x = normalizedOrZero(transformDirection(m, {1, 0, 0})) * wide, z = normalizedOrZero(transformDirection(m, {0, 0, 1})) * wide;
        const Vec3 ring[4] = {neck + x, neck + z, neck - x, neck - z};
        for (int k = 0; k < 4; ++k) {
            ImVec2 c[4];
            if (lens.at(a, c[0]) && lens.at(ring[k], c[1]) && lens.at(b, c[2]) && lens.at(ring[(k + 1) % 4], c[3]) && modelTool_ != kPaintSkin) list->AddConvexPolyFilled(c, 4, mine ? IM_COL32(255, 138, 30, 60) : IM_COL32(150, 156, 175, 50));
            for (const auto& [from, to] : {std::pair{a, ring[k]}, std::pair{ring[k], b}, std::pair{ring[k], ring[(k + 1) % 4]}}) {
                if (lens.line(from, to, p, q)) list->AddLine(p, q, IM_COL32(15, 16, 20, 130), 3);
                if (lens.line(from, to, p, q)) list->AddLine(p, q, color, mine ? 2.0f : 1.2f);
            }
        }
        for (const int end : {1, 2}) {
            if (!lens.at(end == 1 ? a : b, p)) continue;
            const bool picked = modelTool_ == kPlaceBones && ((mine && rig_.end == end) || (hot && rig_.hoverEnd == end));
            list->AddCircleFilled(p, picked ? 6.0f : 3.5f, IM_COL32(15, 16, 20, 200));
            list->AddCircleFilled(p, picked ? 5.0f : 2.5f, picked ? kOrange : color);
        }
        if ((hot || (mine && rig_.hover < 0)) && lens.at((a + b) * 0.5f, p)) {
            const char* name = s->bones.bones[at(i)].name.c_str();
            const ImVec2 ts = ImGui::CalcTextSize(name);
            list->AddRectFilled(ImVec2(p.x + 10, p.y - ts.y * 0.5f - 3), ImVec2(p.x + 22 + ts.x, p.y + ts.y * 0.5f + 3), IM_COL32(16, 17, 20, 205), 4);
            list->AddText(ImVec2(p.x + 16, p.y - ts.y * 0.5f), IM_COL32(235, 236, 240, 255), name);
        }
    }
    if (modelTool_ == kPaintSkin && rig_.face >= 0) {
        const float radius = rig_.radius / std::max(worldScale(w), 1e-6f);
        const Vec3 up = std::fabs(rig_.normal.y) > 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0}, x = normalizedOrZero(cross(up, rig_.normal)), y = cross(rig_.normal, x);
        ImVec2 last, now;
        bool had = false;
        for (int i = 0; i <= 48; ++i) {
            const float a = static_cast<float>(i) / 48 * 6.2831853f;
            const bool good = lens.at(rig_.at + (x * std::cos(a) + y * std::sin(a)) * radius, now);
            if (had && good) list->AddLine(last, now, IM_COL32(255, 255, 255, 230), 2);
            last = now;
            had = good;
        }
    }
    const char* text = modelTool_ == kPlaceBones ? "Drag ends and bones. Shift and drag an end: a new bone grows out of it   Esc: stop"
                       : (modelTool_ == kPaintSkin ? (rig_.bone < 0 ? "Alt and click: take the bone that holds this place" : "Shift: the other way   Ctrl: even out   Alt and click: take a bone   [ ]: size")
                                                   : (rig_.clip < 0 ? "Drag a bone, or turn it with E. Without a clip this is only tried out" : "Drag a bone, or turn it with E. Each change becomes a key"));
    const ImVec2 ts = ImGui::CalcTextSize(text);
    const ImVec2 p(origin.x + (size.x - ts.x) * 0.5f, origin.y + 14);
    list->AddRectFilled(ImVec2(p.x - 10, p.y - 5), ImVec2(p.x + ts.x + 10, p.y + ts.y + 5), IM_COL32(16, 17, 20, 205), 6);
    list->AddText(p, IM_COL32(230, 230, 235, 255), text);
}

// ---- Keys and the panel ---------------------------------------------------------------------------------

bool Editor::rigShortcut(const std::string& action) {
    if (action == "Delete") {
        const int b = rig_.bone;
        if (b < 0) return true;
        if (modelTool_ == kPlaceBones) {
            if (editedShape()->bones.bones.size() == 1) {
                removeBones();
                return true;
            }
            const int parent = editedShape()->bones.bones[at(b)].parent;
            changeBones("Remove bone", [&](ShapeState& now) { return now.bones.remove(b, now.mesh); });
            rig_.bone = parent;
            rig_.end = 0;
        } else if (modelTool_ == kPose) {
            if (rig_.clip >= 0) changeBones("Remove key", [&](ShapeState& now) { return now.bones.removeKeys(rig_.clip, rig_.time, {b}); });
            else rig_.pose[at(b)] = {};
        }
        return true;
    }
    return action == "Duplicate" || action == "Select all";  // Nothing to do here, and not for the object either.
}

void Editor::rigActions() {
    const auto add = [this](const char* name, const char* icon, std::function<void()> run, std::function<bool()> enabled, bool line = false) { actions_.push_back(Action{"Model", name, icon, 0, std::move(run), std::move(enabled), {}, line, false}); };
    const auto none = [this] {
        const ShapeAsset* s = playing() ? nullptr : editedShape();
        return s != nullptr && s->bones.empty();
    };
    const auto some = [this] {
        const ShapeAsset* s = playing() ? nullptr : editedShape();
        return s != nullptr && !s->bones.empty();
    };
    const auto box = [this](Vec3& lo, Vec3& hi) {
        lo = {FLT_MAX, FLT_MAX, FLT_MAX};
        hi = -lo;
        for (const Vec3& p : editedShape()->mesh.points) {
            lo = minVec(lo, p);
            hi = maxVec(hi, p);
        }
    };
    add("Add a bone", ICON_FA_BONE, [this, box] {
        Vec3 lo, hi;
        box(lo, hi);
        ShapeBones b;
        b.add("Root", -1, {(lo.x + hi.x) * 0.5f, lo.y, (lo.z + hi.z) * 0.5f}, {(lo.x + hi.x) * 0.5f, std::max(hi.y, lo.y + 0.01f), (lo.z + hi.z) * 0.5f});
        addBones(std::move(b));
    }, none, true);
    add("Add a skeleton", ICON_FA_PERSON, [this, box] {
        Vec3 lo, hi;
        box(lo, hi);
        addBones(ShapeBones::human(lo, hi));
    }, none);
    add("Place bones", "", [this] { setRigTool(modelTool_ == kPlaceBones ? 0 : kPlaceBones); }, some);
    add("Paint skin", "", [this] { setRigTool(modelTool_ == kPaintSkin ? 0 : kPaintSkin); }, some);
    add("Pose", "", [this] { setRigTool(modelTool_ == kPose ? 0 : kPose); }, some);
    add("Share out the skin", "", [this] {
        changeBones("Share out the skin", [](ShapeState& now) { return now.bones.share(now.mesh); });
    }, some);
    add("Mirror bones", "", [this] {
        changeBones("Mirror bones", [](ShapeState& now) { return now.bones.mirror(0) > 0; });
    }, some);
    add("Remove all bones", "", [this] { removeBones(); }, some);
}

void Editor::drawRigPanel(ShapeAsset& s) {
    if (!ImGui::CollapsingHeader(ICON_FA_BONE "  Bones", s.bones.empty() ? 0 : ImGuiTreeNodeFlags_DefaultOpen)) return;
    const float width = ImGui::GetContentRegionAvail().x, gap = ImGui::GetStyle().ItemSpacing.x;
    if (s.bones.empty()) {
        if (ImGui::Button(ICON_FA_PERSON " A skeleton", ImVec2((width - gap) * 0.5f, 0))) runAction("Add a skeleton");
        ImGui::SetItemTooltip("%s", "The bones of somebody who stands upright and looks along -Z, as large as the shape. Move them where they belong afterwards");
        ImGui::SameLine();
        if (ImGui::Button(ICON_FA_BONE " One bone", ImVec2((width - gap) * 0.5f, 0))) runAction("Add a bone");
        ImGui::SetItemTooltip("%s", "More grow out of its end");
        return;
    }
    const float third = (width - gap * 2) / 3;
    if (wideButton("Place", modeling_ && modelTool_ == kPlaceBones, third, "Where the bones are while nothing moves")) runAction("Place bones");
    ImGui::SameLine();
    if (wideButton("Skin", modeling_ && modelTool_ == kPaintSkin, third, "Paint which bone holds which part")) runAction("Paint skin");
    ImGui::SameLine();
    if (wideButton("Pose", modeling_ && modelTool_ == kPose, third, "Move the bones, and keep that as keys of a clip")) runAction("Pose");
    if (rig_.shape != s.name) return;  // From the next frame on.

    // All bones, each below the one it hangs on.
    if (ImGui::BeginChild("bones", ImVec2(0, 150), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY)) {
        for (int i = 0; i < static_cast<int>(s.bones.bones.size()); ++i) {
            int deep = 0;
            for (int p = s.bones.bones[at(i)].parent; p >= 0; p = s.bones.bones[at(p)].parent) ++deep;
            ImGui::PushID(i);
            const float in = static_cast<float>(deep) * 12;
            if (in > 0) ImGui::Indent(in);
            if (ImGui::Selectable(s.bones.bones[at(i)].name.c_str(), rig_.bone == i)) {
                endRigDrag();
                rig_.bone = i;
                rig_.end = 0;
            }
            if (in > 0) ImGui::Unindent(in);
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    const auto label = [](const char* name) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(name);
        ImGui::SameLine(96);
        ImGui::SetNextItemWidth(-1);
    };
    const int b = std::min(rig_.bone, static_cast<int>(s.bones.bones.size()) - 1);
    if (modelTool_ == kPaintSkin && modeling_) {
        static const char* const names[] = {"More", "Less", "Even out"};
        static const char* const tips[] = {"This bone holds more. Shift: less", "The others hold more", "Like the points around it. Ctrl does this with every brush"};
        for (int k = 0; k < 3; ++k) {
            if (wideButton(names[k], rig_.brush == k, third, tips[k])) rig_.brush = k;
            if (k < 2) ImGui::SameLine();
        }
        label("Size");
        ImGui::SliderFloat("##size", &rig_.radius, 0.002f, 5, "%.3f m", ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp);
        label("Strength");
        ImGui::SliderFloat("##strength", &rig_.strength, 0.02f, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::Checkbox("Both sides alike", &rig_.both);
        ImGui::SetItemTooltip("%s", "The bone with the name of the other side gets the same on the other side of X = 0");
        if (ImGui::Button("-X to +X")) changeBones("Mirror skin", [](ShapeState& now) { return now.bones.mirrorSkin(now.mesh, 0, true), true; });
        ImGui::SetItemTooltip("%s", "The skin of one side for the other one as well");
        ImGui::SameLine();
        if (ImGui::Button("+X to -X")) changeBones("Mirror skin", [](ShapeState& now) { return now.bones.mirrorSkin(now.mesh, 0, false), true; });
        ImGui::SetItemTooltip("%s", "The skin of one side for the other one as well");
        ImGui::SameLine();
        if (ImGui::Button("Share out again")) runAction("Share out the skin");
        ImGui::SetItemTooltip("%s", "Finds out by itself which bone holds what. What was painted is lost");
        return;
    }
    if (modelTool_ == kPose && modeling_) {
        label("Follow");
        ImGui::SliderInt("##chain", &rig_.chain, 0, 6, rig_.chain == 0 ? "only itself" : "%d above it", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("%s", "How many bones above bend when one is dragged. 2 for hands and feet");
        std::vector<int> all(s.bones.bones.size());
        for (std::size_t i = 0; i < all.size(); ++i) all[i] = static_cast<int>(i);
        if (ImGui::Button("Copy")) rig_.copied = rig_.pose;
        ImGui::SetItemTooltip("%s", "The whole pose");
        ImGui::SameLine();
        ImGui::BeginDisabled(rig_.copied.size() != s.bones.bones.size());
        if (ImGui::Button("Paste")) {
            rig_.pose = rig_.copied;
            keyPose("Paste pose", all);
        }
        ImGui::SameLine();
        if (ImGui::Button("Paste mirrored")) {
            rig_.pose = s.bones.mirrored(rig_.copied);
            keyPose("Paste pose", all);
        }
        ImGui::SetItemTooltip("%s", "Left and right the other way around, for the second half of a step");
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("At rest")) {
            rig_.pose.assign(s.bones.bones.size(), {});
            keyPose("Pose at rest", all);
        }
        ImGui::SetItemTooltip("%s", "Every bone where it was placed");
        if (ImGui::Button(ICON_FA_FILM "  Clips...", ImVec2(-1, 0))) showPanel("Clips");
        return;
    }
    if (b >= 0) {
        const ShapeBones::Bone bone = s.bones.bones[at(b)];
        label("Name");
        static std::string name;
        static int of = -1;
        if (of != b || !ImGui::IsAnyItemActive()) name = bone.name;
        of = b;
        ImGui::InputText("##name", &name);
        if (ImGui::IsItemDeactivatedAfterEdit() && !name.empty() && name != bone.name) {
            const std::string wish = name;
            changeBones("Rename bone", [&](ShapeState& now) {
                now.bones.bones[at(b)].name.clear();
                now.bones.bones[at(b)].name = now.bones.freeName(wish);
                return true;
            });
        }
        label("Hangs on");
        if (ImGui::BeginCombo("##parent", bone.parent >= 0 ? s.bones.bones[at(bone.parent)].name.c_str() : "nothing")) {
            int to = -2;
            if (ImGui::Selectable("nothing", bone.parent < 0)) to = -1;
            for (int i = 0; i < static_cast<int>(s.bones.bones.size()); ++i) {
                if (!s.bones.below(i, b) && ImGui::Selectable(s.bones.bones[at(i)].name.c_str(), i == bone.parent)) to = i;
            }
            ImGui::EndCombo();
            if (to >= -1 && changeBones("Hang bone", [&](ShapeState& now) { return now.bones.setParent(b, to, now.mesh); })) rig_.bone = s.bones.find(bone.name);
        }
        static float roll = 0;
        static bool rolling = false;
        if (!rolling) roll = bone.roll;
        label("Roll");
        ImGui::DragFloat("##roll", &roll, 0.5f, -180, 180, "%.1f deg", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("%s", "Around itself. Turns the axes that it is posed along");
        rolling = ImGui::IsItemActive();
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            const float to = roll;
            changeBones("Roll bone", [&](ShapeState& now) {
                now.bones.bones[at(b)].roll = to;
                if (const int other = rig_.both ? now.bones.mirrorOf(b) : -1; other >= 0 && other != b) now.bones.bones[at(other)].roll = -to;
                return true;
            });
        }
        bool holds = bone.holds;
        if (ImGui::Checkbox("Holds skin", &holds)) changeBones("Bone holds skin", [&](ShapeState& now) { return now.bones.bones[at(b)].holds = holds, true; });
        ImGui::SetItemTooltip("%s", "Off for bones that only carry others. Counts when the skin is shared out");
        ImGui::SameLine();
    }
    ImGui::Checkbox("Both sides alike", &rig_.both);
    ImGui::SetItemTooltip("%s", "Bones with the name of the other side, such as LeftHand and RightHand, move with it on the other side of X = 0");
    if (b >= 0) {
        if (ImGui::Button("Split")) changeBones("Split bone", [&](ShapeState& now) { return now.bones.split(b, 2, now.mesh); });
        ImGui::SetItemTooltip("%s", "Two bones in a row, where there was one");
        ImGui::SameLine();
        if (ImGui::Button("Remove")) {
            modelTool_ = kPlaceBones;
            modeling_ = true;
            rigShortcut("Delete");
        }
        ImGui::SetItemTooltip("%s", "Delete. What it held goes to the one it hangs on");
        ImGui::SameLine();
    }
    if (ImGui::Button("Mirror")) runAction("Mirror bones");
    ImGui::SetItemTooltip("%s", "Makes the bones of the other side, or puts them where they belong");
    ImGui::SameLine();
    if (ImGui::Button("Remove all")) {
        runAction("Remove all bones");
        return;
    }
    if (ImGui::Button("Share out the skin", ImVec2(-1, 0))) runAction("Share out the skin");
    ImGui::SetItemTooltip("%s", "Finds out which bone holds what. Do this after the bones are where they belong");
}

}  // namespace orange
