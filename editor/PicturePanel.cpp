// The Picture layout panel: where each face of a shape lies in the picture that is painted on it.
#include <imgui.h>
#include <imgui_internal.h>
#include <stb_image_write.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <filesystem>

#include "editor/Editor.h"
#include "engine/core/Log.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace fs = std::filesystem;

namespace orange {
namespace {

constexpr float kHandle = 5;

bool inside(const std::vector<Vec2>& polygon, const Vec2& p) {
    bool in = false;
    for (std::size_t i = 0, j = polygon.size() - 1; i < polygon.size(); j = i++) {
        const Vec2 &a = polygon[i], &b = polygon[j];
        if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) in = !in;
    }
    return in;
}

// Blue where the picture is coarser than the rest, red where it is finer or pulled to one side.
ImU32 strain(const Vec2& grain, float usual) {
    if (usual <= 0 || grain.y <= 0) return IM_COL32(255, 0, 200, 150);
    const float size = std::log2(std::sqrt(std::max(grain.x * grain.y, 1e-12f)) / usual);
    const float bent = std::log2(grain.y / std::max(grain.x, grain.y * 0.01f));
    const float red = std::clamp(std::max(size, bent), 0.0f, 1.0f), blue = std::clamp(-size, 0.0f, 1.0f);
    return ImColor(0.15f + 0.8f * red, 0.65f * (1 - std::max(red, blue)) + 0.1f, 0.2f + 0.75f * blue, 0.55f);
}

}  // namespace

// The lines of all faces as a picture with a clear ground, to paint below them in another program.
bool Editor::saveLayout(const std::string& shape, const std::string& file, int side) {
    const ShapeAsset* s = world_.assets.shape(shape);
    if (s == nullptr) return false;
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(side) * static_cast<std::size_t>(side) * 4, 0);
    for (int f = 0; f < static_cast<int>(s->mesh.faces.size()); ++f) {
        const int n = static_cast<int>(s->mesh.faces[static_cast<std::size_t>(f)].points.size());
        for (int i = 0; i < n; ++i) {
            const Vec2 a = s->mesh.uvAt(f, i), b = s->mesh.uvAt(f, (i + 1) % n);
            const float size = static_cast<float>(side);
            const int steps = std::clamp(static_cast<int>(std::max(std::fabs(a.x - b.x), std::fabs(a.y - b.y)) * size) + 1, 1, side * 4);
            for (int k = 0; k <= steps; ++k) {
                const float t = static_cast<float>(k) / static_cast<float>(steps);
                const int x = static_cast<int>((a.x + (b.x - a.x) * t) * size), y = static_cast<int>((a.y + (b.y - a.y) * t) * size);
                if (x < 0 || y < 0 || x >= side || y >= side) continue;
                std::uint8_t* p = &pixels[(static_cast<std::size_t>(y) * static_cast<std::size_t>(side) + static_cast<std::size_t>(x)) * 4];
                p[0] = p[1] = p[2] = 0;
                p[3] = 255;
            }
        }
    }
    const fs::path to = world_.assets.resolve(file);
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    if (stbi_write_png(to.string().c_str(), side, side, 4, pixels.data(), side * 4) == 0) {
        ORANGE_ERROR("Cannot write %s", file.c_str());
        return false;
    }
    ORANGE_INFO("Saved %s", file.c_str());
    return true;
}

void Editor::drawPictureLayout() {
    if (!beginPanel("Picture layout")) return;
    Entity e = kNoEntity;
    ShapeAsset* s = playing() ? nullptr : editedShape(&e);
    if (s == nullptr) {
        ImGui::TextWrapped("%s", "Select a shape to see how its picture lies on it. Any mesh becomes a shape in the Model panel.");
        ImGui::End();
        return;
    }
    PictureView& v = picture_;
    const PolyMesh& mesh = s->mesh;
    if (v.shape != s->name) {
        v = PictureView{};
        v.shape = s->name;
    }

    // The tools. Each is one step to undo.
    const std::vector<int> chosen = mesh.as(picked_, PolySelection::Faces).faces;
    const auto all = [&] {
        std::vector<int> out(mesh.faces.size());
        for (std::size_t i = 0; i < out.size(); ++i) out[i] = static_cast<int>(i);
        return out;
    };
    const std::vector<int> touched = chosen.empty() ? all() : chosen;
    const auto boxOf = [&](const std::vector<int>& which, Vec2& lo, Vec2& hi) {
        lo = {FLT_MAX, FLT_MAX};
        hi = {-FLT_MAX, -FLT_MAX};
        for (const int f : which) {
            for (int c = 0; c < static_cast<int>(mesh.faces[static_cast<std::size_t>(f)].points.size()); ++c) {
                const Vec2 p = mesh.uvAt(f, c);
                lo = {std::min(lo.x, p.x), std::min(lo.y, p.y)};
                hi = {std::max(hi.x, p.x), std::max(hi.y, p.y)};
            }
        }
    };
    Vec2 lo, hi;
    boxOf(touched, lo, hi);
    const Vec2 middle{(lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f};
    const auto button = [&](const char* text, const char* tip) {
        const float w = ImGui::CalcTextSize(text).x + ImGui::GetStyle().FramePadding.x * 2;
        if (ImGui::GetCursorPosX() > ImGui::GetStyle().WindowPadding.x + 1 && ImGui::GetContentRegionAvail().x < w) ImGui::NewLine();
        const bool pressed = ImGui::Button(text);
        ImGui::SetItemTooltip("%s", tip);
        ImGui::SameLine();
        return pressed;
    };
    if (button("Unwrap", "Cuts the shape into pieces and lays them out. Picked edges are cut as well")) runAction("Unwrap");
    if (button("Pack", "Lays the pieces next to each other again, all with the same grain")) changeShape("Pack picture", [](ShapeState& now) { return now.mesh.packPicture() > 0; });
    if (button(ICON_FA_ROTATE_LEFT, "A quarter turn to the left")) changeShape("Turn picture", [&](ShapeState& now) { return now.mesh.placePicture(touched, middle, -90, {1, 1}, {}); });
    if (button(ICON_FA_ROTATE_RIGHT, "A quarter turn to the right")) changeShape("Turn picture", [&](ShapeState& now) { return now.mesh.placePicture(touched, middle, 90, {1, 1}, {}); });
    if (button(ICON_FA_LEFT_RIGHT, "The other way around, as in a mirror")) changeShape("Mirror picture", [&](ShapeState& now) { return now.mesh.placePicture(touched, middle, 0, {-1, 1}, {}); });
    if (button("Fill", "As large as the picture allows")) {
        const float grow = 1 / std::max({hi.x - lo.x, hi.y - lo.y, 1e-6f});
        changeShape("Fill picture", [&](ShapeState& now) { return now.mesh.placePicture(touched, middle, 0, {grow, grow}, {0.5f - middle.x, 0.5f - middle.y}); });
    }
    if (button("Save lines", "The layout as a picture of 2048 x 2048 in the textures folder, to paint below the lines in another program")) {
        saveLayout(s->name, "textures/" + fs::path(s->name).stem().string() + "_layout.png", 2048);
    }
    ImGui::NewLine();
    ImGui::Checkbox("Points", &v.points);
    ImGui::SetItemTooltip("Move single points. What lies in the same place in the picture moves together");
    ImGui::SameLine();
    ImGui::Checkbox("Strain", &v.strain);
    ImGui::SetItemTooltip("Blue faces show the picture larger than the rest, red ones show it smaller or pulled to one side");
    ImGui::SameLine();
    ImGui::Checkbox("Snap", &v.snap);
    ImGui::SetItemTooltip("To the edges of the picture and to steps of 1/16, and turns to steps of 15 degrees. Ctrl does the other");
    ImGui::SameLine();
    ImGui::TextDisabled(chosen.empty() ? "%zu faces" : "%zu faces, %zu picked", mesh.faces.size(), chosen.size());

    const ImVec2 room = ImGui::GetContentRegionAvail();
    if (room.x < 60 || room.y < 60) {
        ImGui::End();
        return;
    }
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("canvas", room, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const bool over = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    ImGuiIO& io = ImGui::GetIO();
    if (v.zoom <= 0) {
        v.zoom = std::min(room.x, room.y) * 0.9f;
        v.center = {0.5f, 0.5f};
    }
    const auto screen = [&](const Vec2& p) { return ImVec2(at.x + room.x * 0.5f + (p.x - v.center.x) * v.zoom, at.y + room.y * 0.5f + (p.y - v.center.y) * v.zoom); };
    const auto place = [&](const ImVec2& p) { return Vec2{(p.x - at.x - room.x * 0.5f) / v.zoom + v.center.x, (p.y - at.y - room.y * 0.5f) / v.zoom + v.center.y}; };
    if (over && io.MouseWheel != 0) {
        const Vec2 before = place(io.MousePos);
        v.zoom = std::clamp(v.zoom * std::pow(1.15f, io.MouseWheel), 20.0f, 50000.0f);
        const Vec2 after = place(io.MousePos);
        v.center = {v.center.x + before.x - after.x, v.center.y + before.y - after.y};
    }
    if (held && v.drag == PictureView::None && (ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0))) {
        v.center = {v.center.x - io.MouseDelta.x / v.zoom, v.center.y - io.MouseDelta.y / v.zoom};
    }
    if (over && ImGui::IsKeyPressed(ImGuiKey_F) && !io.WantTextInput) {
        v.center = middle;
        v.zoom = std::min(room.x, room.y) * 0.8f / std::max({hi.x - lo.x, hi.y - lo.y, 1e-3f});
    }

    // ---- What is there
    ImDrawList* list = ImGui::GetWindowDrawList();
    list->PushClipRect(at, ImVec2(at.x + room.x, at.y + room.y), true);
    list->AddRectFilled(at, ImVec2(at.x + room.x, at.y + room.y), IM_COL32(20, 21, 24, 255));
    const ImVec2 corner = screen({0, 0}), end = screen({1, 1});
    list->AddRectFilled(corner, end, IM_COL32(40, 42, 47, 255));
    const int slot = chosen.empty() ? 0 : mesh.faces[static_cast<std::size_t>(chosen[0])].slot;
    const std::string& first = world_.scene.get<MeshRenderer>(e)->material;
    const std::string& material = slot > 0 && static_cast<std::size_t>(slot) <= s->materials.size() && !s->materials[static_cast<std::size_t>(slot) - 1].empty() ? s->materials[static_cast<std::size_t>(slot) - 1] : first;
    const std::string picture = world_.assets.materials()[static_cast<std::size_t>(world_.assets.material(material))].albedoMap;
    if (!picture.empty()) {
        if (const std::uint64_t texture = app_.assetTexture(world_.assets.thumbnail(picture)); texture != 0) list->AddImage(ImTextureRef(static_cast<ImTextureID>(texture)), corner, end, ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, 170));
    }
    for (int i = 0; i <= 8; ++i) {
        const float t = static_cast<float>(i) / 8;
        const ImU32 color = i % 8 == 0 ? IM_COL32(190, 192, 200, 200) : IM_COL32(255, 255, 255, 22);
        list->AddLine(screen({t, 0}), screen({t, 1}), color);
        list->AddLine(screen({0, t}), screen({1, t}), color);
    }
    float usual = 0;
    if (v.strain) {
        std::vector<float> sizes;
        for (int f = 0; f < static_cast<int>(mesh.faces.size()); ++f) {
            const Vec2 g = mesh.grain(f);
            sizes.push_back(std::sqrt(g.x * g.y));
        }
        std::nth_element(sizes.begin(), sizes.begin() + static_cast<std::ptrdiff_t>(sizes.size() / 2), sizes.end());
        usual = sizes[sizes.size() / 2];
    }
    std::vector<std::uint8_t> mine(mesh.faces.size());
    for (const int f : chosen) mine[static_cast<std::size_t>(f)] = 1;
    std::vector<ImVec2> line;
    std::size_t drawn = 0;
    for (int pass = 0; pass < 2; ++pass) {  // What is picked lies on top.
        for (int f = 0; f < static_cast<int>(mesh.faces.size()) && drawn < 150000; ++f) {
            const bool picked = mine[static_cast<std::size_t>(f)] != 0;
            if (picked != (pass == 1)) continue;
            line.clear();
            bool seen[4] = {true, true, true, true};
            for (int c = 0; c < static_cast<int>(mesh.faces[static_cast<std::size_t>(f)].points.size()); ++c) {
                const ImVec2 p = screen(mesh.uvAt(f, c));
                line.push_back(p);
                seen[0] = seen[0] && p.x < at.x;
                seen[1] = seen[1] && p.x > at.x + room.x;
                seen[2] = seen[2] && p.y < at.y;
                seen[3] = seen[3] && p.y > at.y + room.y;
            }
            if (seen[0] || seen[1] || seen[2] || seen[3]) continue;
            drawn += line.size();
            const int n = static_cast<int>(line.size());
            if (v.strain) list->AddConcavePolyFilled(line.data(), n, strain(mesh.grain(f), usual));
            if (picked) list->AddConcavePolyFilled(line.data(), n, IM_COL32(255, 138, 30, v.strain ? 40 : 80));
            list->AddPolyline(line.data(), n, picked ? IM_COL32(255, 138, 30, 255) : IM_COL32(215, 217, 225, 130), ImDrawFlags_Closed, picked ? 1.5f : 1.0f);
        }
    }

    // ---- The hand
    const Vec2 mouse = place(io.MousePos);
    const auto faceAt = [&](const Vec2& p) {
        int found = -1;
        for (int f = 0; f < static_cast<int>(mesh.faces.size()); ++f) {
            std::vector<Vec2> polygon;
            for (int c = 0; c < static_cast<int>(mesh.faces[static_cast<std::size_t>(f)].points.size()); ++c) polygon.push_back(mesh.uvAt(f, c));
            if (inside(polygon, p) && (found < 0 || mine[static_cast<std::size_t>(f)] != 0)) found = f;  // One that is picked first.
        }
        return found;
    };
    const auto pick = [&](std::vector<int> faces, bool add) {
        if (!modeling_) {  // Not setModeling, which would bring another panel to the front in the middle of a drag.
            modeling_ = true;
            modelTool_ = 0;
            modelHover_.clear();
        }
        if (add) {
            // All of them are picked already: take them away again.
            const bool there = std::all_of(faces.begin(), faces.end(), [&](int f) { return mine[static_cast<std::size_t>(f)] != 0; });
            std::vector<int> now;
            for (const int f : chosen) {
                if (!there || std::find(faces.begin(), faces.end(), f) == faces.end()) now.push_back(f);
            }
            if (!there) now.insert(now.end(), faces.begin(), faces.end());
            faces = std::move(now);
        }
        std::sort(faces.begin(), faces.end());
        faces.erase(std::unique(faces.begin(), faces.end()), faces.end());
        picked_.clear();
        picked_.mode = PolySelection::Faces;
        picked_.faces = std::move(faces);
    };
    const ImVec2 low = screen(lo), high = screen(hi);
    const ImVec2 knob((low.x + high.x) * 0.5f, low.y - 24);
    const bool framed = !chosen.empty() && !v.points;
    const ImVec2 handles[8] = {low, ImVec2((low.x + high.x) * 0.5f, low.y), ImVec2(high.x, low.y), ImVec2(high.x, (low.y + high.y) * 0.5f), high, ImVec2((low.x + high.x) * 0.5f, high.y), ImVec2(low.x, high.y), ImVec2(low.x, (low.y + high.y) * 0.5f)};
    const auto close = [&](const ImVec2& p) { return std::fabs(p.x - io.MousePos.x) < kHandle + 4 && std::fabs(p.y - io.MousePos.y) < kHandle + 4; };
    int handle = -1;
    if (framed && over) {
        for (int i = 0; i < 8; ++i) if (close(handles[i])) handle = i;
    }
    const bool turning = framed && over && handle < 0 && close(knob);
    if (ImGui::IsItemActivated() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        settleModel();
        v.from = mouse;
        v.base = nullptr;
        v.low = lo;
        v.high = hi;
        v.moved = false;
        v.drag = PictureView::Box;
        if (handle >= 0) {
            v.drag = PictureView::Scale;
            v.handle = handle;
        } else if (turning) {
            v.drag = PictureView::Turn;
        } else if (v.points) {
            // The nearest corner, and everything that lies there as well.
            float best = 10 / v.zoom;
            Vec2 there;
            bool found = false;
            for (int f = 0; f < static_cast<int>(mesh.faces.size()); ++f) {
                for (int c = 0; c < static_cast<int>(mesh.faces[static_cast<std::size_t>(f)].points.size()); ++c) {
                    const Vec2 p = mesh.uvAt(f, c);
                    const float d = std::hypot(p.x - mouse.x, p.y - mouse.y);
                    if (d >= best) continue;
                    best = d;
                    there = p;
                    found = true;
                }
            }
            if (found) {
                v.drag = PictureView::Point;
                v.from = there;
            }
        } else if (const int f = faceAt(mouse); f >= 0) {
            v.drag = PictureView::Move;
            if (mine[static_cast<std::size_t>(f)] == 0 || io.KeyShift) {
                std::vector<int> faces{f};
                if (!io.KeyAlt) {
                    for (std::vector<int>& piece : mesh.pieces()) {
                        if (std::find(piece.begin(), piece.end(), f) != piece.end()) faces = std::move(piece);
                    }
                }
                pick(faces, io.KeyShift);
                boxOf(mesh.as(picked_, PolySelection::Faces).faces, v.low, v.high);
            }
        }
    }
    const bool snap = v.snap != io.KeyCtrl;
    const auto stepped = [&](float x) { return std::round(x * 16) / 16; };
    if (held && v.drag != PictureView::None && v.drag != PictureView::Box && ImGui::IsMouseDragging(ImGuiMouseButton_Left, v.moved ? 0.0f : 3.0f)) {
        v.moved = true;
        static const char* const labels[] = {"", "", "Move picture", "Turn picture", "Scale picture", "Move picture point"};
        if (v.base == nullptr) v.base = std::make_shared<const ShapeState>(shapeState(*s));
        if (fieldBase_ == nullptr) {
            fieldBase_ = v.base;
            fieldLabel_ = labels[v.drag];
            fieldShape_ = s->name;
        }
        ShapeState now = *v.base;
        now.picked = picked_;
        const std::vector<int> faces = now.mesh.as(picked_, PolySelection::Faces).faces;
        const Vec2 mid{(v.low.x + v.high.x) * 0.5f, (v.low.y + v.high.y) * 0.5f};
        bool changed = false;
        if (v.drag == PictureView::Move) {
            Vec2 by{mouse.x - v.from.x, mouse.y - v.from.y};
            if (io.KeyShift) (std::fabs(by.x) > std::fabs(by.y) ? by.y : by.x) = 0;
            if (snap) by = {stepped(v.low.x + by.x) - v.low.x, stepped(v.low.y + by.y) - v.low.y};
            changed = now.mesh.placePicture(faces, {}, 0, {1, 1}, by);
        } else if (v.drag == PictureView::Turn) {
            float angle = (std::atan2(mouse.y - mid.y, mouse.x - mid.x) - std::atan2(v.from.y - mid.y, v.from.x - mid.x)) * 57.29578f;
            if (snap) angle = std::round(angle / 15) * 15;
            changed = now.mesh.placePicture(faces, mid, angle, {1, 1}, {});
        } else if (v.drag == PictureView::Scale) {
            // The side across from the handle stays. Corners keep the proportions unless Shift is held.
            const bool left = v.handle == 0 || v.handle == 6 || v.handle == 7, right = v.handle >= 2 && v.handle <= 4;
            const bool top = v.handle <= 2, bottom = v.handle >= 4 && v.handle <= 6;
            const Vec2 stay{left ? v.high.x : (right ? v.low.x : mid.x), top ? v.high.y : (bottom ? v.low.y : mid.y)};
            const Vec2 to = snap ? Vec2{stepped(mouse.x), stepped(mouse.y)} : mouse;
            const Vec2 size{std::max(v.high.x - v.low.x, 1e-6f), std::max(v.high.y - v.low.y, 1e-6f)};
            Vec2 scale{1, 1};
            if (left || right) scale.x = std::max((left ? stay.x - to.x : to.x - stay.x) / size.x, 0.001f);
            if (top || bottom) scale.y = std::max((top ? stay.y - to.y : to.y - stay.y) / size.y, 0.001f);
            if ((left || right) && (top || bottom) && !io.KeyShift) scale.x = scale.y = std::max(scale.x, scale.y);
            changed = now.mesh.placePicture(faces, stay, 0, scale, {});
        } else if (v.drag == PictureView::Point) {
            const Vec2 to = snap ? Vec2{stepped(mouse.x), stepped(mouse.y)} : mouse;
            for (int f = 0; f < static_cast<int>(now.mesh.faces.size()); ++f) {
                for (int c = 0; c < static_cast<int>(now.mesh.faces[static_cast<std::size_t>(f)].points.size()); ++c) {
                    const Vec2 p = now.mesh.uvAt(f, c);
                    if (std::hypot(p.x - v.from.x, p.y - v.from.y) > 1e-5f) continue;
                    now.mesh.fixPicture({f});
                    now.mesh.faces[static_cast<std::size_t>(f)].uv[static_cast<std::size_t>(c)] = to;
                    changed = true;
                }
            }
        }
        if (changed) showShape(s->name, now, false);
    }
    if (v.drag == PictureView::Box && held) {
        v.moved = v.moved || ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3);
        if (v.moved) {
            list->AddRectFilled(screen(v.from), io.MousePos, IM_COL32(255, 138, 30, 30));
            list->AddRect(screen(v.from), io.MousePos, IM_COL32(255, 138, 30, 180));
        }
    }
    if (v.drag != PictureView::None && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (v.drag == PictureView::Box) {
            std::vector<int> faces;
            if (v.moved) {
                const Vec2 a{std::min(v.from.x, mouse.x), std::min(v.from.y, mouse.y)}, b{std::max(v.from.x, mouse.x), std::max(v.from.y, mouse.y)};
                for (const std::vector<int>& piece : mesh.pieces()) {
                    Vec2 l, h;
                    boxOf(piece, l, h);
                    if (l.x >= a.x && l.y >= a.y && h.x <= b.x && h.y <= b.y) faces.insert(faces.end(), piece.begin(), piece.end());
                }
            }
            if (!v.points && (!faces.empty() || !io.KeyShift)) pick(faces, io.KeyShift);
        } else if (v.moved) {
            showShape(s->name, shapeState(*s), true);  // updateModel puts the step on the list.
        }
        v.drag = PictureView::None;
        v.base = nullptr;
    }

    // ---- The frame
    if (framed) {
        const ImU32 color = IM_COL32(255, 255, 255, 220);
        list->AddRect(low, high, IM_COL32(255, 255, 255, 110));
        list->AddLine(ImVec2(knob.x, low.y), knob, IM_COL32(255, 255, 255, 110));
        list->AddCircleFilled(knob, kHandle + 1, turning || v.drag == PictureView::Turn ? IM_COL32(255, 138, 30, 255) : color);
        for (int i = 0; i < 8; ++i) list->AddRectFilled(ImVec2(handles[i].x - kHandle + 1, handles[i].y - kHandle + 1), ImVec2(handles[i].x + kHandle - 1, handles[i].y + kHandle - 1), i == handle ? IM_COL32(255, 138, 30, 255) : color);
        if (handle >= 0) {
            static constexpr ImGuiMouseCursor cursors[] = {ImGuiMouseCursor_ResizeNWSE, ImGuiMouseCursor_ResizeNS, ImGuiMouseCursor_ResizeNESW, ImGuiMouseCursor_ResizeEW};
            ImGui::SetMouseCursor(cursors[handle % 4]);
        } else if (turning) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        }
    }
    if (v.points) {
        for (int f = 0; f < static_cast<int>(mesh.faces.size()) && drawn < 20000; ++f) {
            for (int c = 0; c < static_cast<int>(mesh.faces[static_cast<std::size_t>(f)].points.size()); ++c) {
                const ImVec2 p = screen(mesh.uvAt(f, c));
                list->AddRectFilled(ImVec2(p.x - 2.5f, p.y - 2.5f), ImVec2(p.x + 2.5f, p.y + 2.5f), IM_COL32(255, 255, 255, close(p) ? 255 : 170));
            }
        }
    }
    v.origin = at;
    v.room = room;
    list->PopClipRect();
    ImGui::End();
}

}  // namespace orange
