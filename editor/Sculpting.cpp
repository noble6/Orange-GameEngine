// Sculpting a shape with a brush in the viewport.
#include <algorithm>
#include <cfloat>
#include <cmath>

#include <imgui.h>

#include "editor/Editor.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace orange {
namespace {

float scaleOf(const Mat4& m) { return std::max((length(transformDirection(m, {1, 0, 0})) + length(transformDirection(m, {0, 1, 0})) + length(transformDirection(m, {0, 0, 1}))) / 3, 1e-6f); }

}  // namespace

// The sculptor knows this shape as it is now.
bool Editor::sculptReady(ShapeAsset& s) {
    if (sculptShape_ == s.name && sculptRevision_ == s.revision && !sculptor_.empty()) return true;
    if (s.mesh.faces.empty()) return false;
    sculptor_.reset(s.mesh);
    world_.assets.showSculpture(s, sculptor_);
    sculptShape_ = s.name;
    sculptRevision_ = s.revision;
    sculptStroke_ = false;
    coarse_.clear();
    return true;
}

void Editor::leaveSculpture() {
    endSculptStroke();
    const std::string name = std::exchange(sculptShape_, {});
    sculptor_ = Sculptor{};
    sculptFace_ = -1;
    if (ShapeAsset* s = world_.assets.shape(name); s != nullptr && s->revision == sculptRevision_) world_.assets.shapeChanged(*s);
}

void Editor::endSculptStroke() {
    if (!std::exchange(sculptStroke_, false)) return;
    ShapeAsset* s = world_.assets.shape(sculptShape_);
    if (s == nullptr) return;
    if (!sculptFaces_.empty()) {
        PolySelection which;
        which.faces.assign(sculptFaces_.begin(), sculptFaces_.end());
        sculptFaces_.clear();
        const auto before = std::make_shared<const ShapeState>(shapeState(*s));
        picked_.clear();
        if (!s->mesh.subdivide(which, 1)) return;
        if (s->bones.empty()) s->mesh.weights.clear();
        else s->bones.carry(before->mesh, s->mesh);
        s->unsaved = true;
        ++s->revision;
        sculptReady(*s);
        pushShape("Finer", s->name, before);
        return;
    }
    Change c;
    c.label = "Sculpt";
    c.shape = s->name;
    c.sculptedFrom = sculptor_.moved(s->mesh);
    if (c.sculptedFrom.empty()) return;
    for (const auto& [p, was] : c.sculptedFrom) c.sculptedTo.emplace_back(p, s->mesh.points[static_cast<std::size_t>(p)]);
    s->unsaved = true;
    dirtyShapes_.insert(s->name);
    push(std::move(c));
}

void Editor::movePoints(const std::string& name, const std::vector<std::pair<int, Vec3>>& to) {
    ShapeAsset* s = world_.assets.shape(name);
    if (s == nullptr) return;
    for (const auto& [p, at] : to) {
        if (static_cast<std::size_t>(p) < s->mesh.points.size()) s->mesh.points[static_cast<std::size_t>(p)] = at;
    }
    s->unsaved = true;
    dirtyShapes_.insert(name);
    if (sculptShape_ == name && sculptRevision_ == s->revision) {
        sculptor_.touch(to);
        world_.assets.sculpted(*s, sculptor_);
    } else {
        world_.assets.shapeChanged(*s);
    }
}

bool Editor::sculptView(const ImVec2& origin, const ImVec2& size, bool hovered) {
    Entity e = kNoEntity;
    ShapeAsset* s = editedShape(&e);
    const ImGuiIO& io = ImGui::GetIO();
    if (s == nullptr || !sculptReady(*s)) return false;
    const Mat4 w = world_.scene.transform(e).world;
    const Mat4 inv = inverse(w);
    SculptBrush b = sculptBrush_;
    b.radius /= scaleOf(w);
    if (io.KeyCtrl) b.mode = SculptBrush::Smooth;
    b.lower = io.KeyShift;
    const bool refine = sculptRefine_ && !io.KeyCtrl;
    const CameraView view = editorView();
    const float t = std::tan(radians(view.fov) * 0.5f);
    const Vec3 eye = transformPoint(inv, view.position);
    const auto way = [&](const ImVec2& m) {
        const float x = (m.x - origin.x) / size.x * 2 - 1, y = 1 - (m.y - origin.y) / size.y * 2;
        return transformDirection(inv, rotate(view.rotation, Vec3{x * t * size.x / size.y, y * t, -1}));
    };
    const auto aim = [&](const ImVec2& m) {
        float distance = FLT_MAX;
        const int face = sculptor_.ray(s->mesh, eye, way(m), distance);
        if (face < 0) return false;
        sculptFace_ = face;
        sculptAt_ = eye + way(m) * distance;
        sculptNormal_ = s->mesh.normal(face);
        return true;
    };
    const ImVec2 mouse = io.MousePos;
    const bool grabbing = sculptStroke_ && b.mode == SculptBrush::Grab && !refine;
    if (!sculptStroke_) {
        if (!hovered || flying_ || !aim(mouse)) sculptFace_ = -1;
        if (sculptFace_ >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.KeyAlt) {
            updateEdit();
            sculptor_.begin(s->mesh);
            sculptFaces_.clear();
            sculptStroke_ = true;
            sculptFrom_ = sculptAt_;
            sculptMouse_ = mouse;
        }
    }
    if (sculptStroke_ && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        endSculptStroke();
    } else if (sculptStroke_ && grabbing) {
        // In the plane of the picture, at the depth where it began.
        const Vec3 from = way(sculptMouse_), to = way(mouse);
        const float depth = length(sculptFrom_ - eye) / std::max(length(from), 1e-9f);
        const Vec3 by = (to - from) * depth;
        if (sculptor_.grab(s->mesh, b, sculptFrom_, sculptFace_, by)) world_.assets.sculpted(*s, sculptor_);
        sculptAt_ = sculptFrom_ + by;
    } else if (sculptStroke_) {
        // A quick mouse leaves no gaps: it touches the way in between as well.
        const float moved = std::hypot(mouse.x - sculptMouse_.x, mouse.y - sculptMouse_.y);
        const float pixels = b.radius / std::max(length(sculptAt_ - eye), 1e-6f) * size.y / (2 * t) * length(way(mouse));
        const int steps = std::clamp(static_cast<int>(std::ceil(moved / std::max(pixels * 0.3f, 2.0f))), 1, 12);
        const ImVec2 last = sculptMouse_;
        for (int i = 1; i <= steps; ++i) {
            const float k = static_cast<float>(i) / static_cast<float>(steps);
            if (!aim(ImVec2(last.x + (mouse.x - last.x) * k, last.y + (mouse.y - last.y) * k))) continue;
            if (refine) {
                for (const int f : sculptor_.under(s->mesh, sculptAt_, sculptFace_, b.radius)) {
                    if (s->mesh.faces.size() + sculptFaces_.size() * 3 < 1000000) sculptFaces_.insert(f);
                }
            } else if (sculptor_.dab(s->mesh, b, sculptAt_, sculptFace_, std::min(io.DeltaTime, 0.05f) / static_cast<float>(steps))) {
                world_.assets.sculpted(*s, sculptor_);
            }
        }
        sculptMouse_ = mouse;
    }
    if (!io.WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket)) sculptBrush_.radius = std::max(sculptBrush_.radius / 1.15f, 0.005f);
        if (ImGui::IsKeyPressed(ImGuiKey_RightBracket)) sculptBrush_.radius = std::min(sculptBrush_.radius * 1.15f, 100.0f);
    }
    return sculptStroke_ || (sculptFace_ >= 0 && !io.KeyAlt);
}

void Editor::sculptOverlay(const ImVec2& origin, const ImVec2& size) {
    Entity e = kNoEntity;
    const ShapeAsset* s = editedShape(&e);
    if (s == nullptr) return;
    ImDrawList* list = ImGui::GetWindowDrawList();
    const Mat4& w = world_.scene.transform(e).world;
    const CameraView view = editorView();
    const Mat4 m = gizmoProjection(view.fov, size.x / size.y) * SceneRenderer::viewMatrix(view) * w;
    const auto on = [&](const Vec3& p, ImVec2& out) {
        const Vec4 c = m * Vec4{p.x, p.y, p.z, 1};
        out = ImVec2(origin.x + (c.x / c.w * 0.5f + 0.5f) * size.x, origin.y + (0.5f - c.y / c.w * 0.5f) * size.y);
        return c.w > 0.02f;
    };
    if (sculptFace_ >= 0) {
        const float radius = sculptBrush_.radius / scaleOf(w);
        const Vec3 up = std::fabs(sculptNormal_.y) > 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0};
        const Vec3 x = normalizedOrZero(cross(up, sculptNormal_)), y = cross(sculptNormal_, x);
        for (const bool other : {false, true}) {
            if (other && !sculptBrush_.mirror) continue;
            const auto side = [&](const Vec3& v) { return other ? Vec3{-v.x, v.y, v.z} : v; };
            for (const float k : {1.0f, std::max(sculptBrush_.hardness, 0.05f)}) {
                ImVec2 last, now;
                bool had = false;
                for (int i = 0; i <= 48; ++i) {
                    const float a = static_cast<float>(i) / 48 * 6.2831853f;
                    const bool good = on(side(sculptAt_ + (x * std::cos(a) + y * std::sin(a)) * (radius * k)), now);
                    if (had && good) list->AddLine(last, now, k >= 1 ? IM_COL32(255, 138, 30, other ? 130 : 255) : IM_COL32(255, 200, 140, 110), k >= 1 ? 2.0f : 1.0f);
                    last = now;
                    had = good;
                }
            }
        }
    }
    std::size_t shown = 0;
    for (const int f : sculptFaces_) {
        ImVec2 p;
        if (++shown > 20000) break;
        if (on(s->mesh.center(f), p)) list->AddRectFilled(ImVec2(p.x - 2, p.y - 2), ImVec2(p.x + 2, p.y + 2), IM_COL32(255, 138, 30, 200));
    }
    const char* text = sculptRefine_ ? "Paint where faces should be finer   [ ]: size   V: stop" : "Shift: the other way   Ctrl: smooth   [ ]: size   V: stop";
    const ImVec2 ts = ImGui::CalcTextSize(text);
    const ImVec2 p(origin.x + (size.x - ts.x) * 0.5f, origin.y + 14);
    list->AddRectFilled(ImVec2(p.x - 10, p.y - 5), ImVec2(p.x + ts.x + 10, p.y + ts.y + 5), IM_COL32(16, 17, 20, 205), 6);
    list->AddText(p, IM_COL32(230, 230, 235, 255), text);
}

void Editor::drawSculptPanel(const ShapeAsset& s) {
    const bool on = modelTool_ == 3;
    if (on) ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(255, 138, 30, 110));
    if (ImGui::Button(on ? ICON_FA_PAINTBRUSH " Sculpting" : ICON_FA_PAINTBRUSH " Sculpt")) runAction("Sculpt");
    if (on) ImGui::PopStyleColor();
    ImGui::SetItemTooltip("%s", "V. Push and pull the surface with a brush");
    if (modelTool_ != 3) return;
    const float third = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2) / 3;
    static const char* const tips[] = {"Out along the surface. Shift: in", "Every point along its own normal. Shift: thinner", "Evens out. Ctrl does this with every brush", "Into one plane", "Pulls together, for edges and folds. Shift: apart", "Takes what is under the brush along"};
    for (int k = 0; k < 6; ++k) {
        const bool active = !sculptRefine_ && sculptBrush_.mode == k;
        if (active) ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(255, 138, 30, 110));
        if (ImGui::Button(SculptBrush::kModes[k], ImVec2(third, 0))) {
            sculptBrush_.mode = k;
            sculptRefine_ = false;
        }
        if (active) ImGui::PopStyleColor();
        ImGui::SetItemTooltip("%s", tips[k]);
        if (k % 3 != 2) ImGui::SameLine();
    }
    const auto slider = [&](const char* name, float* v, float lo, float hi, const char* format, int flags = 0) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(name);
        ImGui::SameLine(110);
        ImGui::SetNextItemWidth(-1);
        ImGui::PushID(name);
        ImGui::SliderFloat("##v", v, lo, hi, format, flags | ImGuiSliderFlags_AlwaysClamp);
        ImGui::PopID();
    };
    slider("Size", &sculptBrush_.radius, 0.005f, 20, "%.3f m", ImGuiSliderFlags_Logarithmic);
    slider("Strength", &sculptBrush_.strength, 0.01f, 1, "%.2f");
    slider("Hardness", &sculptBrush_.hardness, 0, 0.95f, "%.2f");
    ImGui::Checkbox("Both sides alike", &sculptBrush_.mirror);
    ImGui::SetItemTooltip("%s", "The same on the other side of the middle, along X");
    ImGui::SeparatorText("More faces");
    const bool refining = sculptRefine_;
    if (refining) ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(255, 138, 30, 110));
    if (ImGui::Button("Finer with the brush")) sculptRefine_ = !sculptRefine_;
    if (refining) ImGui::PopStyleColor();
    ImGui::SetItemTooltip("%s", "Every face that you touch becomes four when you let go");
    ImGui::SameLine();
    if (ImGui::Button("Finer everywhere")) runAction("Finer everywhere");
    ImGui::SetItemTooltip("%s", "Every face becomes four");
    ImGui::SameLine();
    if (ImGui::Button("Rounder")) runAction("Round shape");
    ImGui::SetItemTooltip("%s", "Every face becomes four and the whole shape softer");
    if (s.mesh.faces.size() < 400) ImGui::TextWrapped("Only %zu faces. A brush needs many to work with.", s.mesh.faces.size());
}

}  // namespace orange
