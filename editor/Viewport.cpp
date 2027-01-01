#include <SDL2/SDL.h>
#include <imgui.h>
#include <ImGuizmo.h>

#include <algorithm>
#include <cfloat>

#include "editor/Editor.h"
#include "engine/runtime/IconsFontAwesome6.h"
#include "engine/water/Water.h"

namespace orange {

Mat4 gizmoProjection(float fov, float aspect) {
    Mat4 m{};
    for (auto& column : m.m) {
        for (float& v : column) v = 0;
    }
    const float n = 0.1f;
    const float f = 2000.0f;
    const float t = 1.0f / std::tan(radians(fov) * 0.5f);
    m.m[0][0] = t / aspect;
    m.m[1][1] = t;
    m.m[2][2] = -(f + n) / (f - n);
    m.m[2][3] = -1;
    m.m[3][2] = -2 * f * n / (f - n);
    return m;
}

namespace {

Vec3 translation(const Mat4& m) {
    return Vec3{m.m[3][0], m.m[3][1], m.m[3][2]};
}

}  // namespace

CameraView Editor::editorView() const {
    CameraView v;
    v.position = camera.position;
    v.rotation = camera.rotation();
    v.fov = 60;
    v.nearPlane = 0.05f;
    if (!posed_.empty() || world_.sequences.shot.active) {
        // The preview of a sequence can show its own cameras.
        CameraView shown = v;
        if (!playing() && world_.sequences.shot.active && world_.activeCamera(shown)) return shown;
    }
    return v;
}

void Editor::event(const SDL_Event& e) {
    if (e.type == SDL_DROPFILE) {
        importFile(e.drop.file);
        SDL_free(e.drop.file);
        return;
    }
    if (!listening_.empty()) {  // The Input panel waits for a control.
        Input heard;
        heard.handleEvent(e);
        std::string control = heard.lastPressed();
        if (e.type == SDL_MOUSEWHEEL) control = e.wheel.y > 0 ? "wheel up" : "wheel down";
        if (control.empty()) return;
        Input& input = playing() ? inputSetup_ : world_.input;
        std::vector<std::string>& controls = input.actions[listening_];
        if (std::find(controls.begin(), controls.end(), control) == controls.end()) controls.push_back(control);
        listening_.clear();
        saveInput(input);
        return;
    }
    if (flying_) {
        if (e.type == SDL_MOUSEMOTION) {
            flyDelta_.x += static_cast<float>(e.motion.xrel);
            flyDelta_.y += static_cast<float>(e.motion.yrel);
        }
        if (e.type == SDL_MOUSEWHEEL) flyWheel_ += static_cast<float>(e.wheel.y);
        if ((e.type == SDL_MOUSEBUTTONUP && e.button.button == SDL_BUTTON_RIGHT) || (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_FOCUS_LOST)) flying_ = false;
        return;
    }
    if (!playing() || !gameFocused_) return;
    if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) gameFocused_ = false;
    if (e.type == SDL_KEYDOWN) {
        const SDL_Scancode key = e.key.keysym.scancode;
        const bool ctrl = (e.key.keysym.mod & KMOD_CTRL) != 0;
        // A game with its own menu gets Escape, and Shift+Escape leaves it.
        const bool leave = key == SDL_SCANCODE_ESCAPE && ((e.key.keysym.mod & KMOD_SHIFT) != 0 || !world_.input.uses("Escape"));
        if (leave || key == SDL_SCANCODE_F8 || (ctrl && key == SDL_SCANCODE_P)) {
            gameFocused_ = false;
            world_.input.reset();
            if (key == SDL_SCANCODE_F8) runAction("Free camera while playing");
            if (key == SDL_SCANCODE_P) stop();
            return;
        }
    }
    world_.input.handleEvent(e);
}

void Editor::navigate(float dt, bool hovered) {
    ImGuiIO& io = ImGui::GetIO();
    if (hovered && !flying_ && ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        flying_ = true;
        flyDelta_ = {};
        flyWheel_ = 0;
        ImGui::SetWindowFocus();
    }
    const Quat q = camera.rotation();
    const Vec3 forward = rotate(q, Vec3{0, 0, -1});
    const Vec3 right = rotate(q, Vec3{1, 0, 0});
    const Vec3 up = rotate(q, Vec3{0, 1, 0});
    Vec3 wish{};
    if (flying_) {
        camera.yaw -= flyDelta_.x * 0.13f;
        camera.pitch = std::clamp(camera.pitch - flyDelta_.y * 0.13f, -89.5f, 89.5f);
        if (flyWheel_ != 0) camera.speed = std::clamp(camera.speed * std::pow(1.18f, flyWheel_), 0.5f, 200.0f);
        flyDelta_ = {};
        flyWheel_ = 0;
        const Uint8* keys = SDL_GetKeyboardState(nullptr);
        const auto axis = [&](SDL_Scancode a, SDL_Scancode b) { return static_cast<float>(keys[b] - keys[a]); };
        wish = right * axis(SDL_SCANCODE_A, SDL_SCANCODE_D) + forward * axis(SDL_SCANCODE_S, SDL_SCANCODE_W) + Vec3{0, axis(SDL_SCANCODE_Q, SDL_SCANCODE_E), 0};
        wish = wish * (camera.speed * (keys[SDL_SCANCODE_LSHIFT] != 0 ? 3.0f : 1.0f));
    }
    // Frame rate independent smoothing.
    flyVelocity_ = mathLerp(flyVelocity_, wish, 1.0f - std::exp(-14.0f * dt));
    camera.position += flyVelocity_ * dt;
    if (!hovered || flying_) return;
    if (io.MouseWheel != 0) {
        const float step = std::max(camera.focus * 0.12f, 0.15f) * io.MouseWheel;
        camera.position += forward * step;
        camera.focus = std::max(camera.focus - step, 1.0f);
    }
    if (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0)) {
        const float k = camera.focus * 0.0016f;
        camera.position += right * (-io.MouseDelta.x * k) + up * (io.MouseDelta.y * k);
    }
    if (io.KeyAlt && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0)) {
        const Vec3 pivot = camera.position + forward * camera.focus;
        camera.yaw -= io.MouseDelta.x * 0.3f;
        camera.pitch = std::clamp(camera.pitch - io.MouseDelta.y * 0.3f, -89.5f, 89.5f);
        camera.position = pivot - rotate(camera.rotation(), Vec3{0, 0, -1}) * camera.focus;
    }
}

void Editor::frameSelection() {
    Scene& s = world_.scene;
    s.updateTransforms();
    Vec3 lo{FLT_MAX, FLT_MAX, FLT_MAX};
    Vec3 hi = -lo;
    std::vector<Entity> stack = selection_;
    while (!stack.empty()) {
        const Entity e = stack.back();
        stack.pop_back();
        if (!s.valid(e)) continue;
        const Transform& t = s.transform(e);
        Vec3 center = translation(t.world);
        float radius = 0.3f;
        if (const MeshRenderer* m = s.get<MeshRenderer>(e)) {
            const MeshAsset& mesh = world_.assets.meshes()[static_cast<std::size_t>(world_.assets.mesh(m->mesh))];
            const float scale = std::max({length(transformDirection(t.world, Vec3{1, 0, 0})), length(transformDirection(t.world, Vec3{0, 1, 0})), length(transformDirection(t.world, Vec3{0, 0, 1}))});
            center = transformPoint(t.world, mesh.center);
            radius = mesh.radius * scale;
        }
        lo = minVec(lo, center - Vec3{radius, radius, radius});
        hi = maxVec(hi, center + Vec3{radius, radius, radius});
        stack.insert(stack.end(), t.children.begin(), t.children.end());
    }
    if (lo.x > hi.x) return;
    camera.focus = std::clamp(length(hi - lo) * 0.95f, 1.5f, 400.0f);
    camera.position = (lo + hi) * 0.5f - rotate(camera.rotation(), Vec3{0, 0, -1}) * camera.focus;
    Vec3 ground;
    Vec3 normal;
    if (TerrainSystem::ground(s, world_.assets, camera.position.x, camera.position.z, ground, normal)) camera.position.y = std::max(camera.position.y, ground.y + 2);
}

void Editor::mouseRay(const ImVec2& origin, const ImVec2& size, Vec3& from, Vec3& direction) {
    const ImVec2 m = ImGui::GetMousePos();
    const float x = (m.x - origin.x) / size.x * 2 - 1;
    const float y = 1 - (m.y - origin.y) / size.y * 2;
    CameraView v = editorView();
    if (playing() && !ejected_) world_.activeCamera(v);
    const float t = std::tan(radians(v.fov) * 0.5f);
    from = v.position;
    direction = normalizedOrZero(rotate(v.rotation, Vec3{x * t * size.x / size.y, y * t, -1}));
}

Entity Editor::pick(const Vec3& origin, const Vec3& direction, float* distance, Vec3* normal) {
    Scene& s = world_.scene;
    Pool<MeshRenderer>& pool = s.pool<MeshRenderer>();
    Entity best = kNoEntity;
    float nearest = FLT_MAX;
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Entity e = pool.entities()[i];
        const MeshRenderer& r = pool.data()[i];
        const bool planted = s.info(e).transient;  // A tree of a Scatter selects the Scatter, a road its Path.
        if (!r.visible || (planted && s.get<Scatter>(s.transform(e).parent) == nullptr && s.get<Path>(s.transform(e).parent) == nullptr && s.get<MeshRenderer>(s.transform(e).parent) == nullptr)) continue;
        const Mat4& world = s.transform(e).display;
        const MeshAsset& mesh = world_.assets.meshes()[static_cast<std::size_t>(world_.assets.mesh(r.mesh))];
        const float scale = std::max({length(transformDirection(world, Vec3{1, 0, 0})), length(transformDirection(world, Vec3{0, 1, 0})), length(transformDirection(world, Vec3{0, 0, 1}))});
        const Vec3 to = transformPoint(world, mesh.center) - origin;
        const float along = dot(to, direction);
        const float radius = mesh.radius * scale;
        if (along < -radius || along - radius > nearest || lengthSquared(to) - along * along > radius * radius) continue;
        if (!s.activeInHierarchy(e)) continue;
        // Unnormalized local direction keeps distances in world units.
        const Mat4 inv = inverse(world);
        float d = nearest;
        Vec3 up;
        if (AssetLibrary::rayMesh(mesh, transformPoint(inv, origin), transformDirection(inv, direction), d, &up) && d < nearest) {
            nearest = d;
            if (normal != nullptr) {
                // Normals turn with the transposed inverse.
                *normal = normalizedOrZero(Vec3{inv.m[0][0] * up.x + inv.m[0][1] * up.y + inv.m[0][2] * up.z, inv.m[1][0] * up.x + inv.m[1][1] * up.y + inv.m[1][2] * up.z, inv.m[2][0] * up.x + inv.m[2][1] * up.y + inv.m[2][2] * up.z});
                if (dot(*normal, direction) > 0) *normal = *normal * -1.0f;
            }
            best = planted ? s.transform(e).parent : e;
        }
    }
    for (std::size_t i = 0; i < s.pool<Terrain>().size(); ++i) {
        const Entity e = s.pool<Terrain>().entities()[i];
        const TerrainAsset* t = world_.assets.terrain(s.pool<Terrain>().data()[i].file);
        if (t == nullptr || !s.activeInHierarchy(e)) continue;
        const Mat4 inv = inverse(s.transform(e).display);
        float d = nearest;
        Vec3 slope;
        if (t->raycast(transformPoint(inv, origin), transformDirection(inv, direction), d, slope) && d < nearest) {
            nearest = d;
            if (normal != nullptr) *normal = normalizedOrZero(transformDirection(s.transform(e).display, slope));
            best = e;
        }
    }
    for (std::size_t i = 0; app_.renderer.settings.water && i < s.pool<Water>().size(); ++i) {
        const Entity e = s.pool<Water>().entities()[i];
        const Mat4& at = s.transform(e).display;
        const float d = std::fabs(direction.y) > 1e-5f ? (at.m[3][1] - origin.y) / direction.y : -1;
        if (d <= 0 || d >= nearest || !s.activeInHierarchy(e) || !coversWater(s.pool<Water>().data()[i], at, origin.x + direction.x * d, origin.z + direction.z * d)) continue;
        nearest = d;
        best = e;
        if (normal != nullptr) *normal = Vec3{0, direction.y < 0 ? 1.0f : -1.0f, 0};
    }
    if (distance != nullptr) *distance = nearest;
    return best;
}

Entity Editor::decalAt(const Vec3& point) {
    Scene& s = world_.scene;
    Pool<Decal>& pool = s.pool<Decal>();
    Entity best = kNoEntity;
    float order = -FLT_MAX;
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Entity e = pool.entities()[i];
        const Vec3 p = transformPoint(inverse(s.transform(e).display), point);
        // The corners of a picture tend to be empty.
        if (std::fabs(p.y) > 0.5f || p.x * p.x + p.z * p.z > 0.25f || pool.data()[i].order < order || !s.activeInHierarchy(e)) continue;
        order = pool.data()[i].order;
        best = e;
    }
    return best;
}

void Editor::drawGizmo(const ImVec2& origin, const ImVec2& size) {
    Scene& s = world_.scene;
    const bool wasUsed = gizmoUsed_;
    gizmoUsed_ = false;
    const std::vector<Entity> roots = selectionRoots();
    if (gizmo_ == 0 || roots.empty()) return;
    s.updateTransforms();
    ImGuizmo::SetOrthographic(false);
    ImGuizmo::SetDrawlist();
    ImGuizmo::SetRect(origin.x, origin.y, size.x, size.y);
    ImGuizmo::Style& style = ImGuizmo::GetStyle();
    style.TranslationLineThickness = 3.5f;
    style.RotationLineThickness = 3.0f;
    style.ScaleLineThickness = 3.5f;
    const Mat4 view = SceneRenderer::viewMatrix(editorView());
    const Mat4 projection = gizmoProjection(60, size.x / size.y);
    const Entity main = std::find(roots.begin(), roots.end(), primary()) != roots.end() ? primary() : roots.back();
    const Mat4 before = s.transform(main).world;
    Mat4 matrix = before;
    const ImGuizmo::OPERATION op = gizmo_ == 1 ? ImGuizmo::TRANSLATE : (gizmo_ == 2 ? ImGuizmo::ROTATE : ImGuizmo::SCALE);
    const float step = gizmo_ == 1 ? snapMove_ : (gizmo_ == 2 ? snapAngle_ : snapScale_);
    const float steps[3] = {step, step, step};
    const bool snapping = snap_ != ImGui::GetIO().KeyCtrl;
    const bool changed = ImGuizmo::Manipulate(&view.m[0][0], &projection.m[0][0], op, localSpace_ || gizmo_ == 3 ? ImGuizmo::LOCAL : ImGuizmo::WORLD, &matrix.m[0][0], nullptr, snapping ? steps : nullptr);
    gizmoUsed_ = ImGuizmo::IsUsing();
    if (gizmoUsed_ && !wasUsed) beginEdit(gizmo_ == 1 ? "Move" : (gizmo_ == 2 ? "Rotate" : "Scale"));
    if (!changed) return;
    const Mat4 delta = matrix * inverse(before);
    for (const Entity e : roots) {
        Transform& t = s.transform(e);
        const Mat4 target = e == main ? matrix : delta * t.world;
        const Mat4 local = s.valid(t.parent) ? inverse(s.transform(t.parent).world) * target : target;
        Vec3 p;
        Quat q;
        Vec3 k;
        decomposeTransform(local, p, q, k);
        // Only write what the tool changes, so rounding never creeps into the other two.
        if (gizmo_ != 3) t.position = p;
        if (gizmo_ == 2) t.rotation = q;
        if (gizmo_ == 3) {
            t.scale = k;
            if (e != main) t.position = p;
        }
        s.markDirty(e);
        if (playing()) world_.physics.teleport(s, e);
    }
}

void Editor::drawIcons(const ImVec2& origin, const ImVec2& size) {
    if (!showIcons_) return;
    Scene& s = world_.scene;
    const CameraView v = editorView();
    const Mat4 vp = gizmoProjection(v.fov, size.x / size.y) * SceneRenderer::viewMatrix(v);
    ImDrawList* list = ImGui::GetWindowDrawList();
    const auto icon = [&](Entity e, const char* glyph, ImU32 color) {
        const Vec3 at = translation(s.transform(e).display);
        const Vec4 c = vp * Vec4{at.x, at.y, at.z, 1};
        if (c.w < 0.3f || c.w > 120) return;
        const ImVec2 p(origin.x + (c.x / c.w * 0.5f + 0.5f) * size.x, origin.y + (0.5f - c.y / c.w * 0.5f) * size.y);
        const float fade = std::clamp(1.4f - c.w / 90, 0.15f, 1.0f);
        const float fs = std::clamp(150 / c.w, 13.0f, 22.0f);
        const ImVec2 half = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, glyph);
        const ImVec2 q(p.x - half.x * 0.5f, p.y - half.y * 0.5f);
        list->AddText(nullptr, fs, ImVec2(q.x + 1, q.y + 1), IM_COL32(0, 0, 0, static_cast<int>(150 * fade)), glyph);
        list->AddText(nullptr, fs, q, selected(e) ? kAccent : (color & 0x00FFFFFFu) | (static_cast<ImU32>(235 * fade) << 24), glyph);
        const ImVec2 m = ImGui::GetMousePos();
        if (std::fabs(m.x - p.x) < fs * 0.65f && std::fabs(m.y - p.y) < fs * 0.65f && ImGui::IsWindowHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGuizmo::IsOver() && !ImGui::GetIO().KeyAlt) {
            select(e, ImGui::GetIO().KeyShift || ImGui::GetIO().KeyCtrl);
            ImGui::GetIO().MouseClicked[0] = false;  // The mesh behind it stays unselected.
        }
    };
    Pool<Light>& lights = s.pool<Light>();
    for (std::size_t i = 0; i < std::min<std::size_t>(lights.size(), 600); ++i) {
        const Light& l = lights.data()[i];
        const Vec3 c = l.color * 0.5f + Vec3{0.5f, 0.5f, 0.5f};
        icon(lights.entities()[i], l.type == Light::Directional ? ICON_FA_SUN : ICON_FA_LIGHTBULB, packColor(Vec4{c.x, c.y, c.z, 1}));
    }
    for (const Entity e : s.pool<Camera>().entities()) icon(e, ICON_FA_VIDEO, IM_COL32(170, 205, 255, 255));
    for (const Entity e : s.pool<AudioSource>().entities()) icon(e, ICON_FA_VOLUME_HIGH, IM_COL32(240, 215, 130, 255));
    for (const Entity e : s.pool<ParticleEmitter>().entities()) icon(e, ICON_FA_FIRE, IM_COL32(255, 175, 110, 255));
}

// Outlines where agents can walk, as the game would find it, and the paths they are on.
void Editor::drawNavigation() {
    Scene& s = world_.scene;
    Pool<NavArea>& areas = s.pool<NavArea>();
    if (areas.size() == 0) return;
    const Entity at = areas.entities()[0];
    if (!showNavigation_ && (selection_.empty() || std::none_of(selection_.begin(), selection_.end(), [&](Entity e) { return e == at || s.get<NavAgent>(e) != nullptr; }))) return;
    const NavMap* map = &world_.navigation.map;
    std::uint64_t seen = world_.ticks;
    if (!playing()) {
        // Looks again half a second after the last change, not during it.
        const std::uint64_t now = edits_ + s.structureVersion * 1000003u + s.pool<NavArea>().version() * 7919u + 1;
        if (now != navChange_) {
            navChange_ = now;
            navWait_ = navPreview_.empty() ? 0 : 0.4f;
        }
        navWait_ -= ImGui::GetIO().DeltaTime;
        if (navWait_ <= 0 && navBuilt_ != now) {
            navBuilt_ = now;
            navPreview_.build(s, world_.assets, areas.data()[0], translation(s.transform(at).world));
        }
        map = &navPreview_;
        seen = navBuilt_;
    } else {
        navBuilt_ = 0;
        seen = (seen / 30 + s.epoch * 1000003u) * 2 + 1;
    }
    if (seen != navSeen_) {
        navSeen_ = seen;
        navLines_.vertices.clear();
        const float half = map->cell() * 0.5f;
        const int spacing = std::max(1, static_cast<int>(std::lround(1 / map->cell())));
        const ImU32 edge = IM_COL32(90, 200, 255, 255);
        const ImU32 fill = IM_COL32(90, 200, 255, 70);
        map->each([&](const Vec3& c, int x, int z, int edges) {
            if (navLines_.vertices.size() > 1500000) return;
            const Vec3 p = c + Vec3{0, 0.04f, 0};
            if ((edges & 1) != 0) navLines_.line(p + Vec3{half, 0, -half}, p + Vec3{half, 0, half}, edge);
            if ((edges & 2) != 0) navLines_.line(p + Vec3{-half, 0, -half}, p + Vec3{-half, 0, half}, edge);
            if ((edges & 4) != 0) navLines_.line(p + Vec3{-half, 0, half}, p + Vec3{half, 0, half}, edge);
            if ((edges & 8) != 0) navLines_.line(p + Vec3{-half, 0, -half}, p + Vec3{half, 0, -half}, edge);
            if ((x + z) % spacing == 0) navLines_.line(p + Vec3{-half, 0, half}, p + Vec3{half, 0, -half}, fill);
        });
    }
    lines_.vertices.insert(lines_.vertices.end(), navLines_.vertices.begin(), navLines_.vertices.end());
    if (!playing()) return;
    Pool<NavAgent>& agents = s.pool<NavAgent>();
    for (std::size_t i = 0; i < agents.size(); ++i) {
        const NavAgent& a = agents.data()[i];
        if (a.state != NavAgent::Walking) continue;
        Vec3 from = translation(s.transform(agents.entities()[i]).display) + Vec3{0, 0.1f - a.lift, 0};
        for (std::size_t k = a.corner; k < a.path.size(); ++k) {
            const Vec3 to = a.path[k] + Vec3{0, 0.1f, 0};
            lines_.line(from, to, IM_COL32(255, 150, 50, 255));
            from = to;
        }
    }
}

void Editor::buildLines() {
    lines_.vertices.clear();
    Scene& s = world_.scene;
    const ImU32 yellow = IM_COL32(255, 214, 120, 220);
    const ImU32 green = IM_COL32(110, 230, 130, 230);
    const ImU32 blue = IM_COL32(150, 195, 255, 230);
    const auto collider = [&](Entity e) {
        const Mat4& w = s.transform(e).display;
        Vec3 p;
        Quat q;
        Vec3 k;
        decomposeTransform(w, p, q, k);
        k = Vec3{std::fabs(k.x), std::fabs(k.y), std::fabs(k.z)};
        const auto capsule = [&](const Vec3& center, float radius, float half, const Quat& r) {
            const Vec3 x = rotate(r, Vec3{1, 0, 0});
            const Vec3 y = rotate(r, Vec3{0, 1, 0});
            const Vec3 z = rotate(r, Vec3{0, 0, 1});
            for (const float side : {-1.0f, 1.0f}) {
                const Vec3 c = center + y * (half * side);
                lines_.circle(c, x, z, radius, green);
                lines_.circle(c, x, y * side, radius, green, 0, kPi);
                lines_.circle(c, z, y * side, radius, green, 0, kPi);
            }
            if (half > 0) {
                for (const Vec3& o : {x, -x, z, -z}) lines_.line(center + y * half + o * radius, center - y * half + o * radius, green);
            }
        };
        if (const CharacterController* cc = s.get<CharacterController>(e)) {
            capsule(p + Vec3{0, cc->height * 0.5f, 0}, cc->radius, std::max(0.0f, cc->height * 0.5f - cc->radius), Quat{});
            return;
        }
        if (const Joint* j = s.get<Joint>(e)) {
            const ImU32 cyan = IM_COL32(96, 176, 255, 255);
            const Vec3 at = transformPoint(s.transform(e).display, j->anchor);
            const Vec3 axis = normalizedOrZero(rotate(q, j->axis));
            const Vec3 side = normalizedOrZero(std::fabs(axis.x) > 0.7f ? cross(axis, Vec3{0, 1, 0}) : cross(axis, Vec3{1, 0, 0}));
            lines_.circle(at, side, cross(axis, side), 0.15f, cyan);
            if (j->type == Joint::Hinge) lines_.line(at - axis * 0.4f, at + axis * 0.4f, cyan);
        }
        const Collider* c = s.get<Collider>(e);
        if (c == nullptr) return;
        const Vec3 center = p + rotate(q, c->offset * k);
        const MeshRenderer* renderer = s.get<MeshRenderer>(e);
        // A shape is solid just as it is seen.
        if (c->shape == Collider::Mesh && renderer != nullptr && !showColliders_ && AssetLibrary::isShape(renderer->mesh)) return;
        const CollisionMesh* mesh = c->shape == Collider::Mesh && renderer != nullptr ? world_.assets.collision(renderer->mesh) : nullptr;
        if (mesh != nullptr) {
            const Mat4 m = composeTransform(p, q, k);
            const std::size_t every = mesh->triangles().size() / 6000 + 1;  // Enough to read the shape of a huge mesh.
            for (std::size_t i = 0; i < mesh->triangles().size(); i += every) {
                const CollisionMesh::Triangle& t = mesh->triangles()[i];
                const Vec3 v[3] = {transformPoint(m, t.v[0]), transformPoint(m, t.v[1]), transformPoint(m, t.v[2])};
                for (int edge = 0; edge < 3; ++edge) lines_.line(v[edge], v[(edge + 1) % 3], green);
            }
            return;
        }
        if (c->shape == Collider::Box || c->shape == Collider::Mesh) {
            const Vec3 h = c->size * 0.5f;
            lines_.box(composeTransform(center, q, k), -h, h, green);
        } else if (c->shape == Collider::Sphere) {
            capsule(center, c->radius * std::max({k.x, k.y, k.z}), 0, q);
        } else {
            const float r = c->radius * std::max(k.x, k.z);
            capsule(center, r, std::max(0.0f, c->height * 0.5f * k.y - r), q);
        }
    };
    if (showColliders_) {
        std::size_t n = 0;
        for (const Entity e : s.pool<Collider>().entities()) {
            if (n++ < 3000) collider(e);
        }
        for (const Entity e : s.pool<CharacterController>().entities()) collider(e);
    }
    brushLines();
    std::size_t shown = 0;
    for (const Entity e : selection_) {
        if (!s.valid(e) || ++shown > 64) continue;
        const Mat4& w = s.transform(e).display;
        const Vec3 p = translation(w);
        const Vec3 forward = normalizedOrZero(transformDirection(w, Vec3{0, 0, -1}));
        const Vec3 right = normalizedOrZero(transformDirection(w, Vec3{1, 0, 0}));
        const Vec3 up = normalizedOrZero(transformDirection(w, Vec3{0, 1, 0}));
        if (!showColliders_) collider(e);
        if (const Light* l = s.get<Light>(e)) {
            if (l->type == Light::Point) {
                lines_.circle(p, Vec3{1, 0, 0}, Vec3{0, 1, 0}, l->range, yellow);
                lines_.circle(p, Vec3{1, 0, 0}, Vec3{0, 0, 1}, l->range, yellow);
                lines_.circle(p, Vec3{0, 0, 1}, Vec3{0, 1, 0}, l->range, yellow);
            } else if (l->type == Light::Spot) {
                const float r = std::tan(radians(l->outerAngle)) * l->range;
                lines_.circle(p + forward * l->range, right, up, r, yellow);
                lines_.circle(p + forward * l->range, right, up, std::tan(radians(std::min(l->innerAngle, l->outerAngle))) * l->range, yellow & 0x60FFFFFFu);
                for (const Vec3& o : {right, -right, up, -up}) lines_.line(p, p + forward * l->range + o * r, yellow);
            } else {
                lines_.circle(p, right, up, 0.4f, yellow);
                for (int i = 0; i < 8; ++i) {
                    const float a = static_cast<float>(i) * kPi / 4;
                    const Vec3 o = p + right * (std::cos(a) * 0.4f) + up * (std::sin(a) * 0.4f);
                    lines_.line(o, o + forward * 2.0f, yellow);
                }
            }
        }
        if (const Camera* c = s.get<Camera>(e)) {
            const float d = 3;
            const float y = std::tan(radians(c->fov) * 0.5f) * d;
            const float x = y * world_.aspect;
            const Vec3 far = p + forward * d;
            const Vec3 corner[4] = {far + right * x + up * y, far - right * x + up * y, far - right * x - up * y, far + right * x - up * y};
            for (int i = 0; i < 4; ++i) {
                lines_.line(p, corner[i], blue);
                lines_.line(corner[i], corner[(i + 1) % 4], blue);
            }
        }
        if (const Zone* z = s.get<Zone>(e)) {
            Vec3 low = p, high = p;
            std::vector<Entity> all;
            s.collectSubtree(e, all);
            for (const Entity c : all) {
                low = minVec(low, translationOf(s.transform(c).world));
                high = maxVec(high, translationOf(s.transform(c).world));
            }
            const Mat4 still = composeTransform(Vec3{}, Quat{}, Vec3{1, 1, 1});
            const Vec3 reach{z->distance, 0, z->distance};
            lines_.box(still, low, high, IM_COL32(200, 150, 255, 230));
            lines_.box(still, Vec3{low.x, p.y, low.z} - reach, Vec3{high.x, p.y, high.z} + reach, IM_COL32(200, 150, 255, 110));
        }
        if (const NavArea* n = s.get<NavArea>(e)) {
            Mat4 box;
            for (int i = 0; i < 3; ++i) box.m[3][i] = (&p.x)[i];
            lines_.box(box, n->size * -0.5f, n->size * 0.5f, IM_COL32(90, 200, 255, 200));
        }
        if (const Water* lake = s.get<Water>(e)) {
            const Vec3 half{lake->width * 0.5f, 0, lake->length * 0.5f};
            lines_.box(s.transform(e).display, half * -1.0f, half, IM_COL32(80, 170, 255, 230));
        }
        if (s.get<Decal>(e) != nullptr) {
            const ImU32 teal = IM_COL32(90, 230, 190, 230);
            lines_.box(s.transform(e).display, Vec3{-0.5f, -0.5f, -0.5f}, Vec3{0.5f, 0.5f, 0.5f}, teal);
            lines_.line(p, p + transformDirection(s.transform(e).display, Vec3{0, 1, 0}), teal);
        }
        const Entity way = s.get<Path>(e) != nullptr ? e : s.transform(e).parent;
        if (const PathCurve* curve = s.valid(way) ? world_.paths.curve(way) : nullptr) {
            const ImU32 orange = IM_COL32(255, 150, 60, 240);
            const int steps = std::clamp(static_cast<int>(curve->length() * 2), 16, 4000);
            Vec3 last = curve->at(0);
            for (int i = 1; i <= steps; ++i) {
                const float d = curve->length() * static_cast<float>(i) / static_cast<float>(steps);
                const Vec3 at = i == steps && !curve->closed() ? curve->at(curve->length()) : curve->at(d);
                lines_.line(last, at, orange);
                last = at;
            }
            for (const Vec3& point : curve->points()) {
                lines_.circle(point, Vec3{1, 0, 0}, Vec3{0, 0, 1}, 0.25f, orange);
                lines_.circle(point, Vec3{1, 0, 0}, Vec3{0, 1, 0}, 0.25f, orange);
            }
            // Which way it goes.
            for (float d = 2; d < curve->length(); d += 8) {
                const Vec3 tip = curve->at(d);
                const Vec3 dir = curve->direction(d);
                const Vec3 beside = normalizedOrZero(cross(dir, Vec3{0, 1, 0})) * 0.2f;
                lines_.line(tip, tip - dir * 0.4f + beside, orange);
                lines_.line(tip, tip - dir * 0.4f - beside, orange);
            }
        }
        if (const Scatter* c = s.get<Scatter>(e)) {
            // The edge of the area, laid over the ground.
            Vec3 last;
            for (int i = 0; i <= 96; ++i) {
                const float a = static_cast<float>(i) / 96 * 6.2831853f;
                Vec3 at = p + Vec3{std::cos(a), 0, std::sin(a)} * c->radius;
                Vec3 ground;
                Vec3 normal;
                if (TerrainSystem::ground(s, world_.assets, at.x, at.z, ground, normal)) at.y = ground.y + 0.1f;
                if (i > 0) lines_.line(last, at, IM_COL32(120, 210, 110, 220));
                last = at;
            }
        }
        if (const ParticleEmitter* pe = s.get<ParticleEmitter>(e)) {
            lines_.circle(p, right, forward, std::max(pe->radius, 0.05f), IM_COL32(255, 170, 90, 220));
            lines_.line(p, p + up, IM_COL32(255, 170, 90, 220));
        }
    }
}

void Editor::drawStats(const ImVec2& origin, const ImVec2& size) {
    if (!showStats_) return;
    const RenderStats& r = app_.renderer.stats();
    char text[640];
    const double shaded = r.screenPixels > 0 ? static_cast<double>(r.shadedPixels) / static_cast<double>(r.screenPixels) : 0;
    std::snprintf(text, sizeof(text),
                  "GPU  %.2f of %.1f ms budget\nCPU  %.2f ms to record\nDrawn  %u of %u objects\nCulled  %u view, %u hidden\nTriangles  %.2f M of %.2f M\nShading  %.2f per pixel\nLights  %u", r.gpuMs,
                  static_cast<double>(app_.renderer.settings.budgetMs), r.recordMs, r.drawnEarly + r.drawnLate, r.instances, r.frustumCulled, r.occluded, r.triangles / 1e6, static_cast<double>(r.sceneTriangles) / 1e6, shaded, r.lights);
    ImDrawList* list = ImGui::GetWindowDrawList();
    ImGui::PushFont(nullptr, 13);
    const ImVec2 ts = ImGui::CalcTextSize(text);
    const ImVec2 p(origin.x + 10, origin.y + size.y - ts.y - 24);
    list->AddRectFilled(p, ImVec2(p.x + ts.x + 20, p.y + ts.y + 14), IM_COL32(16, 17, 20, 190), 6);
    list->AddText(ImVec2(p.x + 10, p.y + 7), IM_COL32(225, 226, 230, 255), text);
    const float used = std::clamp(static_cast<float>(r.gpuMs) / app_.renderer.settings.budgetMs, 0.0f, 1.0f);
    list->AddRectFilled(ImVec2(p.x, p.y + ts.y + 12), ImVec2(p.x + (ts.x + 20) * used, p.y + ts.y + 14), used < 0.8f ? kAccent : IM_COL32(255, 70, 50, 255));
    ImGui::PopFont();
}

void Editor::drawViewport(float dt) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    const bool open = beginPanel("Viewport", ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    if (!open) {
        gizmoUsed_ = flying_ = false;
        return;
    }
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImVec2 size = ImGui::GetContentRegionAvail();
    size.x = std::max(size.x, 32.0f);
    size.y = std::max(size.y, 32.0f);
    viewportSize_ = size;
    viewportOrigin_ = origin;
    app_.renderer.resize(static_cast<std::uint32_t>(size.x), static_cast<std::uint32_t>(size.y));
    ImGui::Image(ImTextureRef(static_cast<ImTextureID>(app_.sceneTexture())), size);
    bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem);
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload(kAssetPayload)) {
            const std::string path(static_cast<const char*>(p->Data));
            Vec3 from;
            Vec3 direction;
            mouseRay(origin, size, from, direction);
            float distance = 0;
            const Entity under = pick(from, direction, &distance);
            const AssetType type = assetType(path);
            if (type == AssetType::Material && modelActive()) {
                // Onto the face under the mouse, or all that are picked if it is one of them.
                const int mode = picked_.mode;
                PolySelection there;
                picked_.mode = PolySelection::Faces;
                const bool hit = modelPick(origin, size, ImGui::GetMousePos(), there);
                picked_.mode = mode;
                if (hit && (mode != PolySelection::Faces || std::find(picked_.faces.begin(), picked_.faces.end(), there.faces[0]) == picked_.faces.end())) picked_ = there;
                if (hit) setFaceMaterial(path);
            } else if (type == AssetType::Material) {
                if (MeshRenderer* m = world_.scene.get<MeshRenderer>(under)) {
                    select(under);
                    idleSnapshot_ = capture({under});
                    m->material = path;
                    world_.scene.pool<MeshRenderer>().touch();
                    record("Assign material", idleSnapshot_, {});
                }
            } else if (type == AssetType::Scene) {
                guarded([this, path] { openScene(path); });
            } else {
                if (under == kNoEntity) distance = direction.y < -0.02f && from.y > 0 ? std::min(-from.y / direction.y, 60.0f) : 10.0f;
                const Vec3 at = from + direction * distance;
                instantiateAsset(path, &at);
            }
        }
        ImGui::EndDragDropTarget();
    }

    const bool gameView = playing() && !ejected_;
    if (gameView) app_.drawHud(ImGui::GetWindowDrawList(), world_.ui, origin, size);
    const bool overTimeline = drawTimeline(origin, size);
    if (overTimeline) hovered = false;
    if (gameView) {
        flying_ = false;
        if (hovered && !gameFocused_ && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) gameFocused_ = true;
        hudTimer_ = gameFocused_ ? hudTimer_ + dt : 0;
        if (!world_.paused && tape_.mode() != Tape::Replay && (!gameFocused_ || hudTimer_ < 3)) {
            const char* text = gameFocused_ ? (world_.input.uses("Escape") ? "Shift+Esc releases the mouse" : "Esc releases the mouse") : "Click to control the game";
            const ImVec2 ts = ImGui::CalcTextSize(text);
            const ImVec2 p(origin.x + (size.x - ts.x) * 0.5f, origin.y + size.y - 40);
            ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x - 12, p.y - 6), ImVec2(p.x + ts.x + 12, p.y + ts.y + 6), IM_COL32(16, 17, 20, 200), 14);
            ImGui::GetWindowDrawList()->AddText(p, IM_COL32(230, 230, 235, 255), text);
        }
        gizmoUsed_ = false;
        const ImVec2 b(origin.x + 1, origin.y + 1);
        ImGui::GetWindowDrawList()->AddRect(b, ImVec2(origin.x + size.x - 1, origin.y + size.y - 1), kAccent, 0, 2.0f);
        ImGui::End();
        return;
    }
    hudTimer_ = 0;
    const bool modeling = modelActive() || modelTool_ == 2;
    const bool busy = modelLive_;  // Also in the frame in which a click ends it.
    const bool modelMouse = modelView(origin, size, hovered);
    navigate(dt, hovered && !modelLive_ && !busy);
    Vec3 brushFrom;
    Vec3 brushDirection;
    mouseRay(origin, size, brushFrom, brushDirection);
    const bool sculpting = !modeling && sculpt(brushFrom, brushDirection, hovered, dt);
    if (!modeling) drawIcons(origin, size);
    if (sculpting) gizmoUsed_ = false;
    else if (modeling) modelGizmo(origin, size);
    else drawGizmo(origin, size);

    // Orientation cube.
    Mat4 view = SceneRenderer::viewMatrix(editorView());
    const Mat4 old = view;
    if (!flying_) {
        ImGuizmo::SetRect(origin.x, origin.y, size.x, size.y);
        ImGuizmo::ViewManipulate(&view.m[0][0], camera.focus, ImVec2(origin.x + size.x - 104, origin.y + 6), ImVec2(98, 98), IM_COL32(0, 0, 0, 0));
        bool turned = false;
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) turned = turned || std::fabs(view.m[c][r] - old.m[c][r]) > 1e-4f;
        }
        if (turned) {
            Vec3 scale;
            Quat q;
            decomposeTransform(inverse(view), camera.position, q, scale);
            const Vec3 euler = toEuler(q);
            camera.pitch = std::clamp(euler.x, -89.5f, 89.5f);
            camera.yaw = euler.y;
        }
    }
    const bool overCube = ImGuizmo::IsViewManipulateHovered() || ImGuizmo::IsUsingViewManipulate();
    if (modeling || ImGui::GetTime() < modelHintUntil_) modelOverlay(origin, size);
    if (hovered && !sculpting && !modeling && !modelMouse && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::GetIO().KeyAlt && !(ImGuizmo::IsOver() && gizmo_ != 0 && !selection_.empty()) && !overCube) {
        Vec3 from;
        Vec3 direction;
        mouseRay(origin, size, from, direction);
        float distance = 0;
        Entity e = pick(from, direction, &distance);
        if (e != kNoEntity) {
            const Entity decal = decalAt(from + direction * distance);
            if (decal != kNoEntity) e = decal;
        }
        const bool add = ImGui::GetIO().KeyShift || ImGui::GetIO().KeyCtrl;
        if (e != kNoEntity || !add) select(e, add);
    }
    if (flying_) {
        char text[64];
        std::snprintf(text, sizeof(text), "%.1f m/s", static_cast<double>(camera.speed));
        ImGui::GetWindowDrawList()->AddText(ImVec2(origin.x + 14, origin.y + 10), IM_COL32(255, 255, 255, 200), text);
    }
    drawStats(origin, size);
    ImGui::End();
}

}  // namespace orange
