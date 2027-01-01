// The Model panel: making shapes, and the numbers of the tools that change them. The tools are in Modeling.cpp.
#include <imgui.h>

#include <algorithm>
#include <cfloat>

#include "editor/Editor.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace orange {
namespace {

void label(const char* name) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(name);
    ImGui::SameLine(96);
    ImGui::SetNextItemWidth(-1);
}

bool number(const char* name, float* v, float speed, float lo, float hi, const char* format, const char* tip = nullptr) {
    label(name);
    ImGui::PushID(name);
    const bool changed = ImGui::DragFloat("##v", v, speed, lo, hi, format, ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopID();
    if (tip != nullptr) ImGui::SetItemTooltip("%s", tip);
    return changed;
}

bool numbers(const char* name, Vec2* v, float speed, float lo, float hi, const char* format, const char* tip = nullptr) {
    label(name);
    ImGui::PushID(name);
    const bool changed = ImGui::DragFloat2("##v", &v->x, speed, lo, hi, format, ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopID();
    if (tip != nullptr) ImGui::SetItemTooltip("%s", tip);
    return changed;
}

bool whole(const char* name, int* v, int lo, int hi, const char* tip = nullptr) {
    label(name);
    ImGui::PushID(name);
    const bool changed = ImGui::SliderInt("##v", v, lo, hi, "%d", ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopID();
    if (tip != nullptr) ImGui::SetItemTooltip("%s", tip);
    return changed;
}

}  // namespace

void Editor::drawModel() {
    if (!beginPanel("Model")) return;
    ImGui::BeginDisabled(playing());
    Scene& scene = world_.scene;
    Entity e = kNoEntity;
    ShapeAsset* s = editedShape(&e);
    const float width = ImGui::GetContentRegionAvail().x;
    // Buttons in rows, as many as fit.
    const auto button = [&](const char* text, const char* tip, bool active = false, float wide = 0) {
        const float w = wide > 0 ? wide : ImGui::CalcTextSize(text).x + ImGui::GetStyle().FramePadding.x * 2;
        if (ImGui::GetCursorPosX() > ImGui::GetStyle().WindowPadding.x + 1 && ImGui::GetContentRegionAvail().x < w) ImGui::NewLine();
        if (active) ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(255, 138, 30, 110));
        const bool pressed = ImGui::Button(text, ImVec2(wide, 0));
        if (active) ImGui::PopStyleColor();
        ImGui::SetItemTooltip("%s", tip);
        ImGui::SameLine();
        return pressed;
    };
    const auto tool = [&](const char* text, const char* action, const char* tip) {
        if (button(text, tip)) runAction(action);
    };

    if (ImGui::CollapsingHeader(ICON_FA_CIRCLE_PLUS "  New shape", s == nullptr ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
        for (int k = 0; k < static_cast<int>(std::size(PolyRecipe::kKinds)); ++k) {
            if (!button(PolyRecipe::kKinds[k], "Its size and steps can be changed right after")) continue;
            ModelStep step;
            step.kind = ModelStep::Make;
            step.recipe.kind = k;
            if (k == PolyRecipe::Wall) step.recipe.size = {4, 3, 0.25f};
            if (k == PolyRecipe::Room) step.recipe.size = {6, 3, 5};
            if (k == PolyRecipe::Arch) step.recipe.size = {3, 3, 0.5f};
            if (k == PolyRecipe::Stairs) step.recipe.size = {2, 1.6f, 2.4f};
            if (k == PolyRecipe::Plane) step.recipe.size = {4, 0, 4};
            if (k == PolyRecipe::Sphere) step.recipe.sides = 24, step.recipe.steps = 12;
            createShape(k == PolyRecipe::Wall ? "Wall" : PolyRecipe::kKinds[k], std::move(step));
            s = editedShape(&e);
        }
        tool(ICON_FA_PENCIL " Draw it", "Draw a footprint", "Click the corners of a footprint in the viewport. It is then pulled up");
        ImGui::NewLine();
        number("Drawn height", &drawHeight_, 0.05f, -100, 100, "%.2f m");
    }

    if (stepAdjustable()) {
        ImGui::SeparatorText("Last step");
        bool changed = false;
        ModelStep& step = modelStep_;
        PolyRecipe& r = step.recipe;
        switch (step.kind) {
            case ModelStep::Make: {
                label("Size");
                changed |= ImGui::DragFloat3("##size", &r.size.x, 0.05f, 0.01f, 1000, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
                const bool round = r.kind == PolyRecipe::Cylinder || r.kind == PolyRecipe::Cone || r.kind == PolyRecipe::Sphere || r.kind == PolyRecipe::Pipe || r.kind == PolyRecipe::Arch;
                if (round) changed |= whole("Sides", &r.sides, 3, 64);
                if (r.kind == PolyRecipe::Stairs || r.kind == PolyRecipe::Sphere) changed |= whole("Steps", &r.steps, 1, 64);
                if (r.kind == PolyRecipe::Pipe || r.kind == PolyRecipe::Arch || r.kind == PolyRecipe::Room) changed |= number("Thickness", &r.thick, 0.01f, 0.01f, 100, "%.2f m");
                if (r.kind == PolyRecipe::Wall || r.kind == PolyRecipe::Room) changed |= numbers("Door", &r.opening, 0.02f, 0, 100, "%.2f m", "Width and height. 0 for none");
                break;
            }
            case ModelStep::Prism: changed |= number("Height", &step.amount, 0.05f, -1000, 1000, "%.2f m"); break;
            case ModelStep::Extrude:
                changed |= number("Distance", &step.amount, 0.01f, -1000, 1000, "%.3f m");
                if (picked_.mode == PolySelection::Faces) changed |= (label("Each face"), ImGui::Checkbox("##each", &step.each));
                break;
            case ModelStep::Inset:
                changed |= number("Width", &step.amount, 0.005f, 0, 1000, "%.3f m");
                changed |= number("Depth", &step.second, 0.005f, -1000, 1000, "%.3f m");
                changed |= (label("Each face"), ImGui::Checkbox("##each", &step.each));
                break;
            case ModelStep::Bevel:
                changed |= number("Width", &step.amount, 0.005f, 0.0001f, 1000, "%.3f m");
                changed |= whole("Steps", &step.count, 1, 16, "1 cuts the edge off, more make it round");
                break;
            case ModelStep::LoopCut:
                changed |= whole("Cuts", &step.count, 1, 32);
                changed |= number("Slide", &step.amount, 0.005f, -1, 1, "%.3f");
                break;
            case ModelStep::Subdivide: changed |= whole("Times", &step.count, 1, 5); break;
            case ModelStep::Bridge:
                changed |= whole("Steps", &step.count, 1, 32);
                changed |= number("Twist", &step.amount, 0.005f, -1, 1, "%.3f", "1 is once around");
                break;
            default: break;
        }
        if (changed) adjustStep();
    }

    const MeshRenderer* renderer = scene.valid(primary()) ? scene.get<MeshRenderer>(primary()) : nullptr;
    if (selection_.size() > 1 && renderer != nullptr) {
        ImGui::SeparatorText("With the other selected objects");
        tool("Combine", "Combine shapes", "Makes one closed shape of them. What was inside goes");
        tool("Subtract", "Subtract shapes", "Cuts the others out of the one selected last, as for windows and doors");
        tool("Keep shared", "Keep what shapes share", "Leaves what all of them cover");
        ImGui::NewLine();
    }
    if (s == nullptr) {
        ImGui::Spacing();
        if (renderer != nullptr) {
            ImGui::TextWrapped("%s", "This object shows a finished mesh. As a shape of its own its points, edges and faces can be changed.");
            tool(ICON_FA_DRAW_POLYGON " Turn into a shape", "Turn into a shape", "The mesh it came from stays as it is");
            ImGui::NewLine();
        } else {
            ImGui::TextWrapped("%s", "Select an object with a mesh, or make a new shape.");
        }
        ImGui::EndDisabled();
        ImGui::End();
        return;
    }

    ImGui::SeparatorText(s->name.c_str());
    if (button(modeling_ ? ICON_FA_DRAW_POLYGON " Editing parts" : ICON_FA_DRAW_POLYGON " Edit parts", "Tab. Pick points, edges or faces in the viewport and move, turn and scale them with the usual tools. With Shift, something new grows out of them", modeling_)) setModeling(!modeling_);
    ImGui::NewLine();
    if (modeling_) drawSculptPanel(*s);
    drawRigPanel(*s);
    if (modeling_ && modelTool_ < 3) {
        const float third = (width - ImGui::GetStyle().ItemSpacing.x * 2) / 3;
        static const char* const modes[] = {"Points", "Edges", "Faces"};
        static const char* const tips[] = {"1", "2. Double click: the whole loop", "3. Double click: all that lie flat with it"};
        for (int m = 0; m < 3; ++m) {
            if (button(modes[m], tips[m], picked_.mode == m, third)) runAction(std::string("Pick ") + (m == 0 ? "points" : (m == 1 ? "edges" : "faces")));
        }
        ImGui::NewLine();
        tool("Extrude", "Extrude", "T. Pulls faces or open edges out");
        tool("Inset", "Inset", "I. A smaller face inside of each face");
        tool("Bevel", "Bevel", "B. Cuts edges off, or rounds them with more steps");
        tool("Loop cut", "Loop cut", "C. A new edge around, across the picked one");
        tool("Cut", "Cut along a line", "K. Through the picked faces, or through everything");
        tool("Subdivide", "Subdivide", "Four faces for each one");
        tool("Bridge", "Bridge", "Joins two faces or two open rims, as a tunnel does");
        tool("Fill", "Fill hole", "P. Closes the hole that the picked edges belong to, or makes a face of points");
        tool("Connect", "Connect points", "J. An edge between picked points of a face");
        tool("Merge", "Merge points", "M. All picked points become one");
        tool("Dissolve", "Dissolve", "Backspace. Takes edges, points or the borders between faces away without leaving a hole");
        tool("Flip", "Flip faces", "N. Turns faces inside out");
        tool("Flatten", "Flatten", "Moves what is picked into one plane");
        tool("To grid", "Snap points to the grid", "Moves points to the nearest step of the snapping");
        tool("Separate", "Separate faces", "The picked faces become an object of their own");
        ImGui::NewLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Pick");
        ImGui::SameLine();
        tool("Loop", "Pick loop", "Edges that go on from the picked one");
        tool("Ring", "Pick ring", "Edges across, all the way around");
        tool("More", "Pick more", "And all neighbors");
        tool("Less", "Pick less", "Without the outermost ones");
        tool("Linked", "Pick linked", "Everything that hangs together");
        tool("Invert", "Pick the others", "What is not picked");
        ImGui::NewLine();
        ImGui::Checkbox("Pick through", &modelXray_);
        ImGui::SetItemTooltip("Also what lies behind something else");

        const std::vector<int> faces = s->mesh.as(picked_, PolySelection::Faces).faces;
        ImGui::SeparatorText("Picked faces");
        if (faces.empty()) {
            ImGui::TextDisabled("%s", "None");
        } else {
            label("Material");
            std::string material = faceMaterial();
            if (assetPicker("##material", material, FieldKind::Material)) setFaceMaterial(material);
            // A drag changes the picture of all of them, and is one step.
            const PolyFace& f = s->mesh.faces[static_cast<std::size_t>(faces[0])];
            Vec2 repeat = f.repeat, shift = f.shift;
            float angle = f.angle;
            const auto edit = [&](const char* name, const std::function<void(PolyFace&)>& change) {
                if (fieldBase_ == nullptr) {
                    fieldBase_ = std::make_shared<const ShapeState>(shapeState(*s));
                    fieldLabel_ = name;
                    fieldShape_ = s->name;
                }
                ShapeState now = shapeState(*s);
                for (const int k : faces) change(now.mesh.faces[static_cast<std::size_t>(k)]);
                showShape(s->name, now, !ImGui::IsAnyItemActive());
            };
            if (numbers("Repeat", &repeat, 0.005f, -1000, 1000, "%.3f", "Of the picture, per meter")) edit("Picture repeat", [&](PolyFace& x) { x.repeat = repeat; });
            if (numbers("Shift", &shift, 0.005f, -1000, 1000, "%.3f")) edit("Picture shift", [&](PolyFace& x) { x.shift = shift; });
            if (number("Turn", &angle, 0.5f, -360, 360, "%.1f deg")) edit("Picture turn", [&](PolyFace& x) { x.angle = angle; });
            tool("Fit", "Fit picture", "The picture once over what is picked");
            tool("Lay by size", "Lay picture by size", "Without regard to how it lay before: one repeat per meter, straight from the front");
            ImGui::NewLine();
        }
    }

    if (ImGui::CollapsingHeader("One picture around it")) {
        number("Cut above", &unwrapAngle_, 0.5f, 5, 89, "%.0f deg", "A new piece begins where faces turn away by more than this. Larger angles make fewer pieces that are more distorted");
        tool("Unwrap", "Unwrap", "Lays all faces out flat next to each other, so that a painted picture fits around the shape. Picked edges are cut as well");
        if (button("Arrange...", "Opens the Picture layout panel, to move, turn and scale the pieces by hand")) showPanel("Picture layout");
        tool("Lay all by size", "Lay everything by size", "Back to one repeat per meter");
        ImGui::NewLine();
        const float side = std::min(width, 320.0f);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(side, side));
        ImDrawList* list = ImGui::GetWindowDrawList();
        list->AddRectFilled(at, ImVec2(at.x + side, at.y + side), IM_COL32(24, 25, 28, 255));
        const std::string& picture = world_.assets.materials()[static_cast<std::size_t>(world_.assets.material(scene.get<MeshRenderer>(e)->material))].albedoMap;
        if (!picture.empty()) {
            if (const std::uint64_t texture = app_.assetTexture(world_.assets.thumbnail(picture)); texture != 0) list->AddImage(ImTextureRef(static_cast<ImTextureID>(texture)), at, ImVec2(at.x + side, at.y + side), ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, 150));
        }
        list->PushClipRect(at, ImVec2(at.x + side, at.y + side), true);
        const std::vector<int> chosen = s->mesh.as(picked_, PolySelection::Faces).faces;
        std::size_t drawn = 0;
        for (std::size_t f = 0; f < s->mesh.faces.size() && drawn < 40000; ++f) {
            const PolyFace& g = s->mesh.faces[f];
            if (g.uv.size() != g.points.size()) continue;
            const bool mine = std::binary_search(chosen.begin(), chosen.end(), static_cast<int>(f));
            for (std::size_t i = 0; i < g.points.size(); ++i, ++drawn) list->PathLineTo(ImVec2(at.x + g.uv[i].x * side, at.y + g.uv[i].y * side));
            if (mine) list->AddConvexPolyFilled(list->_Path.Data, list->_Path.Size, IM_COL32(255, 138, 30, 90));
            list->PathStroke(mine ? IM_COL32(255, 138, 30, 255) : IM_COL32(210, 212, 220, 120), 1.0f, ImDrawFlags_Closed);
        }
        list->PopClipRect();
        if (drawn == 0) list->AddText(ImVec2(at.x + 10, at.y + 10), IM_COL32(140, 142, 150, 255), "Faces show pictures by their size");
    }

    if (ImGui::CollapsingHeader("Whole shape", ImGuiTreeNodeFlags_DefaultOpen)) {
        float smooth = s->mesh.smooth;
        if (number("Smooth below", &smooth, 0.5f, 0, 180, "%.0f deg", "Faces that meet at a smaller angle look like one round surface. 0 shows every face")) {
            if (fieldBase_ == nullptr) {
                fieldBase_ = std::make_shared<const ShapeState>(shapeState(*s));
                fieldLabel_ = "Smooth angle";
                fieldShape_ = s->name;
            }
            ShapeState now = shapeState(*s);
            now.mesh.smooth = smooth;
            showShape(s->name, now, !ImGui::IsAnyItemActive());
        }
        tool("Rounder", "Round shape", "Every face becomes four and the whole shape softer");
        tool("Weld", "Weld points", "Joins points that lie in the same place");
        tool("Mirror X", "Mirror shape along X", "Adds the other half and joins them where they touch the middle");
        tool("Mirror Y", "Mirror shape along Y", "Adds the other half and joins them where they touch the middle");
        tool("Mirror Z", "Mirror shape along Z", "Adds the other half and joins them where they touch the middle");
        tool("Origin below", "Origin below", "The point that the object stands on and turns around goes under the middle of it");
        tool("Apply scale", "Apply scale", "The scale of the object becomes part of the shape, so that pictures keep their size");
        ImGui::NewLine();
        int users = 0;
        for (const MeshRenderer& r : scene.pool<MeshRenderer>().data()) users += r.mesh == s->name ? 1 : 0;
        if (users > 1) {
            ImGui::TextWrapped("%d objects show this shape and change with it.", users);
            tool("Make its own", "Make shape its own", "A copy for this object alone");
            ImGui::NewLine();
        }
        ImGui::TextDisabled("%zu points, %zu faces, %d %s", s->mesh.points.size(), s->mesh.faces.size(), s->mesh.slots(), s->mesh.slots() == 1 ? "material" : "materials");
        static std::uint64_t seen = 0;
        static bool closed = true;
        static std::string of;
        if ((seen != world_.assets.meshVersion && modelTool_ != 3) || of != s->name) {
            seen = world_.assets.meshVersion;
            of = s->name;
            closed = s->mesh.closed();
        }
        if (!closed) ImGui::TextDisabled("%s", "Open: some edges have a face on one side only");
        if (!dirtyShapes_.empty()) ImGui::TextDisabled("%s", "Saved together with the scene");
    }
    ImGui::EndDisabled();
    ImGui::End();
}

}  // namespace orange
