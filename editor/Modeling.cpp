// Modeling in the viewport. What is changed is a shape, a file of its own: see engine/geometry/PolyMesh.h. Every tool
// works on a copy of what was there, so that it can follow the mouse, be changed afterwards, and be undone.
#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>
#include <meshoptimizer.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <set>

#include "editor/Editor.h"
#include "engine/core/Log.h"
#include "engine/runtime/IconsFontAwesome6.h"

namespace fs = std::filesystem;

namespace orange {
namespace {

constexpr std::size_t kMostTriangles = 60000;  // Of a mesh that is turned into a shape.

// From the world to the picture, and how large things are there.
struct Lens {
    Mat4 m;
    Vec3 eye;
    ImVec2 origin, size;
    float scale = 1;
    Lens(const CameraView& v, const ImVec2& o, const ImVec2& s, const Mat4& world) : eye(v.position), origin(o), size(s) {
        m = gizmoProjection(v.fov, s.x / s.y) * SceneRenderer::viewMatrix(v) * world;
        scale = s.y / (2 * std::tan(radians(v.fov) * 0.5f));
    }
    Vec4 clip(const Vec3& p) const { return m * Vec4{p.x, p.y, p.z, 1}; }
    ImVec2 on(const Vec4& c) const { return {origin.x + (c.x / c.w * 0.5f + 0.5f) * size.x, origin.y + (0.5f - c.y / c.w * 0.5f) * size.y}; }
    bool at(const Vec3& p, ImVec2& out) const {
        const Vec4 c = clip(p);
        if (c.w < 0.02f) return false;
        out = on(c);
        return true;
    }
    // What is left of a line in front of the eye.
    bool line(const Vec3& a, const Vec3& b, ImVec2& x, ImVec2& y) const {
        Vec4 p = clip(a), q = clip(b);
        constexpr float kNear = 0.02f;
        if (p.w < kNear && q.w < kNear) return false;
        const auto cut = [&](Vec4& from, const Vec4& to) {
            if (from.w >= kNear) return;
            const float t = (kNear - from.w) / (to.w - from.w);
            from = Vec4{from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t, 0, kNear};
        };
        cut(p, q);
        cut(q, p);
        x = on(p);
        y = on(q);
        return true;
    }
};

float toSegment(const ImVec2& p, const ImVec2& a, const ImVec2& b, float& t) {
    const ImVec2 d(b.x - a.x, b.y - a.y);
    const float l = d.x * d.x + d.y * d.y;
    t = l > 0 ? std::clamp(((p.x - a.x) * d.x + (p.y - a.y) * d.y) / l, 0.0f, 1.0f) : 0;
    return std::hypot(p.x - a.x - d.x * t, p.y - a.y - d.y * t);
}

template <class T>
void toggle(std::vector<T>& list, const std::vector<T>& with, bool add) {
    // What is there already goes, unless more than one thing came at once.
    for (const T& x : with) {
        const auto it = std::find(list.begin(), list.end(), x);
        if (it == list.end()) list.push_back(x);
        else if (!add) list.erase(it);
    }
}

float worldScale(const Mat4& m) {
    return std::cbrt(length(transformDirection(m, {1, 0, 0})) * length(transformDirection(m, {0, 1, 0})) * length(transformDirection(m, {0, 0, 1})));
}

}  // namespace

// ---- What is there --------------------------------------------------------------------------------------

ShapeAsset* Editor::editedShape(Entity* entity) {
    const Entity e = primary();
    const MeshRenderer* r = world_.scene.valid(e) ? world_.scene.get<MeshRenderer>(e) : nullptr;
    ShapeAsset* s = r != nullptr && AssetLibrary::isShape(r->mesh) ? world_.assets.shape(r->mesh) : nullptr;
    if (entity != nullptr) *entity = s != nullptr ? e : kNoEntity;
    return s;
}

bool Editor::modelActive() { return modeling_ && !playing() && editedShape() != nullptr; }

void Editor::setModeling(bool on) {
    settleModel();
    if (on && editedShape() == nullptr) {
        modelHint_ = "Select a shape first, or turn a mesh into one in the Model panel";
        modelHintUntil_ = ImGui::GetTime() + 4;
        return;
    }
    modeling_ = on;
    picked_.clear();
    modelHover_.clear();
    modelTool_ = 0;
    modelLine_.clear();
    if (on) showPanel("Model");
}

ShapeState Editor::shapeState(const ShapeAsset& s) const { return {s.mesh, s.materials, picked_}; }

void Editor::showShape(const std::string& name, const ShapeState& state, bool detail) {
    ShapeAsset* s = world_.assets.shape(name);
    if (s == nullptr) {
        s = world_.assets.putShape(name, state.mesh, state.materials);
    } else {
        s->mesh = state.mesh;
        s->materials = state.materials;
        s->unsaved = true;
        world_.assets.shapeChanged(*s, detail);
    }
    coarse_ = detail ? std::string() : name;
    dirtyShapes_.insert(name);
}

void Editor::pushShape(const std::string& label, const std::string& name, std::shared_ptr<const ShapeState> before, std::uint64_t step) {
    const ShapeAsset* s = world_.assets.shape(name);
    if (s == nullptr) return;
    Change c;
    c.label = label;
    c.shape = name;
    c.shapeBefore = std::move(before);
    c.shapeAfter = std::make_shared<const ShapeState>(shapeState(*s));
    c.step = step;
    dirtyShapes_.insert(name);
    push(std::move(c));
}

bool Editor::changeShape(const std::string& label, const std::function<bool(ShapeState&)>& change) {
    settleModel();
    updateEdit();
    ShapeAsset* s = playing() ? nullptr : editedShape();
    if (s == nullptr) return false;
    const auto before = std::make_shared<const ShapeState>(shapeState(*s));
    ShapeState now = *before;
    if (!change(now)) return false;
    picked_ = now.picked;
    showShape(s->name, now, true);
    pushShape(label, s->name, before);
    return true;
}

// Materials that no face has any more make room.
static void tidyMaterials(ShapeState& s) {
    std::vector<int> to(static_cast<std::size_t>(s.mesh.slots()), -1);
    to[0] = 0;
    for (const PolyFace& f : s.mesh.faces) to[static_cast<std::size_t>(f.slot)] = 0;
    std::vector<std::string> kept;
    for (std::size_t k = 1; k < to.size(); ++k) {
        if (to[k] < 0) continue;
        kept.push_back(k - 1 < s.materials.size() ? s.materials[k - 1] : std::string());
        to[k] = static_cast<int>(kept.size());
    }
    for (PolyFace& f : s.mesh.faces) f.slot = to[static_cast<std::size_t>(f.slot)];
    s.materials = std::move(kept);
}

static int slotOf(ShapeState& s, const std::string& material, const std::string& first) {
    if (material.empty() || material == first) return 0;
    for (std::size_t k = 0; k < s.materials.size(); ++k) {
        if (s.materials[k] == material) return static_cast<int>(k) + 1;
    }
    s.materials.resize(static_cast<std::size_t>(std::max(s.mesh.slots() - 1, static_cast<int>(s.materials.size()))));
    s.materials.push_back(material);
    return static_cast<int>(s.materials.size());
}

std::string Editor::faceMaterial() {
    Entity e = kNoEntity;
    const ShapeAsset* s = editedShape(&e);
    if (s == nullptr) return {};
    const std::vector<int> faces = s->mesh.as(picked_, PolySelection::Faces).faces;
    const int slot = faces.empty() ? 0 : s->mesh.faces[static_cast<std::size_t>(faces[0])].slot;
    if (slot > 0 && slot <= static_cast<int>(s->materials.size()) && !s->materials[static_cast<std::size_t>(slot) - 1].empty()) return s->materials[static_cast<std::size_t>(slot) - 1];
    return world_.scene.get<MeshRenderer>(e)->material;
}

void Editor::setFaceMaterial(const std::string& material) {
    Entity e = kNoEntity;
    if (editedShape(&e) == nullptr) return;
    const std::string first = world_.scene.get<MeshRenderer>(e)->material;
    changeShape("Material of faces", [&](ShapeState& s) {
        const bool changed = s.mesh.setSlot(s.picked, slotOf(s, material, first));
        tidyMaterials(s);
        return changed;
    });
}

// ---- Tools with numbers ---------------------------------------------------------------------------------

bool Editor::runStep(const ModelStep& step, ShapeState& s) {
    PolySelection& p = s.picked;
    switch (step.kind) {
        case ModelStep::Make:
            s.mesh = make(step.recipe);
            p.clear();
            return !s.mesh.faces.empty();
        case ModelStep::Prism:
            s.mesh = prism(step.outline, step.amount);
            p.clear();
            return !s.mesh.faces.empty();
        case ModelStep::Extrude: return s.mesh.extrude(p, step.amount, step.each);
        case ModelStep::Inset: return s.mesh.inset(p, step.amount, step.second, step.each);
        case ModelStep::Bevel: return s.mesh.bevel(p, step.amount, step.count);
        case ModelStep::LoopCut: return s.mesh.loopCut(p, step.count, std::clamp(step.amount, -1.0f, 1.0f));
        case ModelStep::Subdivide: return s.mesh.subdivide(p, step.count);
        case ModelStep::Bridge: return s.mesh.bridge(p, step.count, step.amount);
        default: return false;
    }
}

static const char* stepLabel(int kind) {
    static const char* const names[] = {"", "Create shape", "Draw shape", "Extrude", "Inset", "Bevel", "Loop cut", "Subdivide", "Bridge"};
    return names[kind];
}

bool Editor::applyStep(const ModelStep& step) {
    const bool done = changeShape(stepLabel(step.kind), [&](ShapeState& s) { return runStep(step, s); });
    if (!done) return false;
    modelStep_ = step;
    stepDefaults_[step.kind] = step;
    undo_.back().step = ++stepId_;
    return true;
}

bool Editor::useStep(int kind) {
    settleModel();
    ShapeAsset* s = modelActive() ? editedShape() : nullptr;
    if (s == nullptr) return false;
    ModelStep step = stepDefaults_[kind];
    if (step.kind == ModelStep::None) {
        step.kind = kind;
        step.amount = kind == ModelStep::Extrude ? 0.5f : (kind == ModelStep::Inset || kind == ModelStep::Bevel ? 0.1f : 0);
    }
    const auto hint = [&](const char* text) {
        modelHint_ = text;
        modelHintUntil_ = ImGui::GetTime() + 4;
        return false;
    };
    if (kind == ModelStep::LoopCut) step.amount = 0;
    if (picked_.empty()) return hint("Pick something first");
    if (kind == ModelStep::Inset && picked_.mode != PolySelection::Faces) return hint("This works on faces. Press 3 for faces");
    if (kind == ModelStep::LoopCut && picked_.mode != PolySelection::Edges) return hint("Pick an edge that the cut should go through. Press 2 for edges");
    if (picked_.mode == PolySelection::Points) return hint("This works on edges and faces. Press 2 or 3");
    const bool mouse = kind != ModelStep::Subdivide && kind != ModelStep::Bridge && ImGui::GetCurrentContext() != nullptr && panelVisible_["Viewport"] && !flying_;
    if (!mouse) return applyStep(step) || hint("That is not possible here");
    liveBase_ = std::make_shared<const ShapeState>(shapeState(*s));
    ShapeState trial = *liveBase_;
    if (!runStep(step, trial)) {
        liveBase_.reset();
        return hint(kind == ModelStep::LoopCut ? "A cut runs through faces with four corners, and there is none" : "That is not possible here");
    }
    step.amount = 0;
    modelStep_ = step;
    modelLive_ = true;
    liveShape_ = s->name;
    liveFrom_ = ImGui::GetMousePos();
    return true;
}

void Editor::endLive(bool keep) {
    if (!modelLive_) return;
    modelLive_ = false;
    ShapeState now = *liveBase_;
    if (keep && runStep(modelStep_, now)) {
        picked_ = now.picked;
        showShape(liveShape_, now, true);
        pushShape(stepLabel(modelStep_.kind), liveShape_, liveBase_, ++stepId_);
        const float amount = modelStep_.amount;
        stepDefaults_[modelStep_.kind] = modelStep_;
        stepDefaults_[modelStep_.kind].amount = amount;
    } else {
        picked_ = liveBase_->picked;
        showShape(liveShape_, *liveBase_, true);
    }
    liveBase_.reset();
}

bool Editor::stepAdjustable() const { return !modelLive_ && !undo_.empty() && undo_.back().step != 0 && undo_.back().step == stepId_ && !playing(); }

void Editor::adjustStep() {
    if (!stepAdjustable()) return;
    Change& c = undo_.back();
    ShapeState now;
    if (c.shapeBefore != nullptr) now = *c.shapeBefore;
    if (!runStep(modelStep_, now)) return;
    picked_ = now.picked;
    showShape(c.shape, now, !ImGui::IsAnyItemActive());
    c.shapeAfter = std::make_shared<const ShapeState>(std::move(now));
    stepDefaults_[modelStep_.kind] = modelStep_;
    ++edits_;
    if (savedAt_ == undo_.size()) savedAt_ = static_cast<std::size_t>(-1);
}

void Editor::settleModel() {
    endLive(false);
    endSculptStroke();
    boxing_ = false;
    if (modelDrag_) {
        modelDrag_ = false;
        gizmoUsed_ = false;
        pushShape("Move parts", liveShape_, liveBase_);
        liveBase_.reset();
    }
    if (fieldBase_ != nullptr) {
        pushShape(fieldLabel_, fieldShape_, fieldBase_);
        fieldBase_.reset();
    }
    if (!coarse_.empty()) {
        if (ShapeAsset* s = world_.assets.shape(coarse_)) world_.assets.shapeChanged(*s);
        coarse_.clear();
    }
}

// ---- Whole shapes ---------------------------------------------------------------------------------------

std::string Editor::newShapeName(const std::string& stem) {
    std::string clean;
    for (const char c : stem) clean += std::isalnum(static_cast<unsigned char>(c)) != 0 ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : '_';
    if (clean.empty()) clean = "shape";
    std::error_code ec;
    for (int i = 1;; ++i) {
        const std::string name = "shapes/" + clean + (i > 1 ? "_" + std::to_string(i) : "") + ".shape";
        if (world_.assets.shape(name) == nullptr && !fs::exists(project_.root / name, ec)) return name;
    }
}

Entity Editor::createShape(const std::string& name, ModelStep step) {
    settleModel();
    ShapeState state;
    if (playing() || !runStep(step, state)) return kNoEntity;
    const std::string file = newShapeName(name);
    world_.assets.putShape(file, state.mesh, state.materials);
    const Entity e = createEntity(name, [&](Entity made) {
        Scene& s = world_.scene;
        s.add<MeshRenderer>(made).mesh = file;
        s.add<Collider>(made).shape = Collider::Mesh;
        if (step.kind == ModelStep::Prism) s.transform(made).position = {};
    });
    picked_.clear();
    Change& c = undo_.back();
    c.shape = file;
    c.shapeAfter = std::make_shared<const ShapeState>(std::move(state));
    c.step = ++stepId_;
    dirtyShapes_.insert(file);
    modelStep_ = std::move(step);
    showPanel("Model");
    return e;
}

bool Editor::polygonsOf(Entity e, ShapeState& out) {
    const MeshRenderer* r = world_.scene.valid(e) ? world_.scene.get<MeshRenderer>(e) : nullptr;
    if (r == nullptr) return false;
    if (AssetLibrary::isShape(r->mesh)) {
        const ShapeAsset* s = world_.assets.shape(r->mesh);
        if (s == nullptr) return false;
        out = {s->mesh, s->materials, {}};
        return true;
    }
    const MeshAsset& m = world_.assets.meshes()[static_cast<std::size_t>(world_.assets.mesh(r->mesh))];
    if (m.lods.empty() || !m.skin.empty() || !m.shapes.names.empty() || m.lods[0].indexCount / 3 > kMostTriangles) return false;
    std::vector<Vec3> positions;
    std::vector<Vec2> uvs;
    for (const PackedVertex& v : m.vertices) {
        positions.push_back(v.position);
        uvs.push_back({meshopt_dequantizeHalf(v.uv[0]), meshopt_dequantizeHalf(v.uv[1])});
    }
    const auto begin = m.indices.begin() + static_cast<std::ptrdiff_t>(m.lods[0].firstIndex);
    out = {PolyMesh::fromTriangles(positions, uvs, {begin, begin + static_cast<std::ptrdiff_t>(m.lods[0].indexCount)}), {}, {}};
    return !out.mesh.faces.empty();
}

bool Editor::turnIntoShape(Entity e) {
    settleModel();
    updateEdit();
    ShapeState state;
    if (playing() || !polygonsOf(e, state) || AssetLibrary::isShape(world_.scene.get<MeshRenderer>(e)->mesh)) return false;
    const std::string file = newShapeName(world_.scene.info(e).name);
    const Snapshot before = capture({e});
    world_.assets.putShape(file, state.mesh, state.materials);
    world_.scene.get<MeshRenderer>(e)->mesh = file;
    world_.scene.pool<MeshRenderer>().touch(e);
    if (Collider* c = world_.scene.get<Collider>(e); c != nullptr && !c->trigger && world_.scene.get<RigidBody>(e) == nullptr) {
        c->shape = Collider::Mesh;
        world_.scene.pool<Collider>().touch(e);
    }
    record("Turn into a shape", before, {});
    undo_.back().shape = file;
    undo_.back().shapeAfter = std::make_shared<const ShapeState>(std::move(state));
    dirtyShapes_.insert(file);
    select(e);
    return true;
}

bool Editor::combineSelection(Combine how) {
    settleModel();
    updateEdit();
    Scene& s = world_.scene;
    s.updateTransforms();
    const Entity e = primary();
    ShapeState state;
    const auto trouble = [&](const std::string& why) {
        modelHint_ = why;
        modelHintUntil_ = ImGui::GetTime() + 6;
        ORANGE_WARN("Cannot combine: %s", why.c_str());
        return false;
    };
    if (playing() || selection_.size() < 2) return trouble("Select two objects or more. The one selected last stays");
    if (!polygonsOf(e, state)) return trouble(s.info(e).name + " has no mesh that can be changed");
    const std::string first = s.get<MeshRenderer>(e)->material;
    const Mat4 here = inverse(s.transform(e).world);
    std::vector<Entity> others;
    for (const Entity o : selection_) {
        if (o == e) continue;
        ShapeState with;
        if (!polygonsOf(o, with)) return trouble(s.info(o).name + " has no mesh that can be changed");
        const std::string base = s.get<MeshRenderer>(o)->material;
        for (PolyFace& f : with.mesh.faces) {
            const std::size_t k = static_cast<std::size_t>(f.slot);
            // What is cut open looks like the object that was cut.
            f.slot = how == Combine::Subtract ? 0 : slotOf(state, k > 0 && k <= with.materials.size() && !with.materials[k - 1].empty() ? with.materials[k - 1] : base, first);
        }
        PolyMesh placed;
        placed.append(with.mesh, here * s.transform(o).world);
        std::string why;
        PolyMesh result = combine(state.mesh, placed, how, &why);
        if (result.faces.empty()) return trouble(why);
        state.mesh = std::move(result);
        others.push_back(o);
    }
    tidyMaterials(state);
    std::vector<Entity> touched = others;
    touched.push_back(e);
    const Snapshot before = capture(touched);
    MeshRenderer* r = s.get<MeshRenderer>(e);
    const bool own = AssetLibrary::isShape(r->mesh);
    const std::string file = own ? r->mesh : newShapeName(s.info(e).name);
    const auto was = own ? std::make_shared<const ShapeState>(shapeState(*world_.assets.shape(file))) : nullptr;
    showShape(file, state, true);
    r->mesh = file;
    s.pool<MeshRenderer>().touch(e);
    if (Collider* c = s.get<Collider>(e); c != nullptr && s.get<RigidBody>(e) == nullptr) {
        c->shape = Collider::Mesh;
        s.pool<Collider>().touch(e);
    }
    for (const Entity o : others) {
        // Children that are no part of this stay in the scene.
        for (const Entity c : std::vector<Entity>(s.transform(o).children)) {
            if (!s.info(c).transient) s.setParent(c, kNoEntity, true);
        }
        s.destroy(o);
    }
    static const char* const names[] = {"Combine", "Subtract", "Keep what both share"};
    picked_.clear();
    record(names[static_cast<int>(how)], before, {e});
    undo_.back().shape = file;
    undo_.back().shapeBefore = was;
    undo_.back().shapeAfter = std::make_shared<const ShapeState>(std::move(state));
    dirtyShapes_.insert(file);
    select(e);
    return true;
}

void Editor::centerShape() {
    Entity e = kNoEntity;
    ShapeAsset* a = editedShape(&e);
    if (a == nullptr || a->mesh.points.empty()) return;
    Vec3 lo{FLT_MAX, FLT_MAX, FLT_MAX}, hi = -lo;
    for (const Vec3& p : a->mesh.points) {
        lo = minVec(lo, p);
        hi = maxVec(hi, p);
    }
    const Vec3 to{(lo.x + hi.x) * 0.5f, lo.y, (lo.z + hi.z) * 0.5f};
    if (lengthSquared(to) < 1e-12f) return;
    const Snapshot before = capture({e});
    if (!changeShape("Move origin", [&](ShapeState& s) {
            for (Vec3& p : s.mesh.points) p -= to;
            return true;
        })) return;
    Transform& t = world_.scene.transform(e);
    t.position = transformPoint(composeTransform(t.position, t.rotation, t.scale), to);
    world_.scene.markDirty(e);
    // Both are one step.
    Change shape = std::move(undo_.back());
    undo_.pop_back();
    record(shape.label, before, {});
    undo_.back().shape = shape.shape;
    undo_.back().shapeBefore = shape.shapeBefore;
    undo_.back().shapeAfter = shape.shapeAfter;
}

void Editor::bakeScale() {
    Entity e = kNoEntity;
    if (editedShape(&e) == nullptr) return;
    const Vec3 k = world_.scene.transform(e).scale;
    if (k.x == 1 && k.y == 1 && k.z == 1) return;
    const Snapshot before = capture({e});
    if (!changeShape("Apply scale", [&](ShapeState& s) {
            PolyMesh m;
            m.smooth = s.mesh.smooth;
            m.append(s.mesh, composeTransform({}, {}, k));
            s.mesh = std::move(m);
            return true;
        })) return;
    world_.scene.transform(e).scale = {1, 1, 1};
    world_.scene.markDirty(e);
    Change shape = std::move(undo_.back());
    undo_.pop_back();
    record(shape.label, before, {});
    undo_.back().shape = shape.shape;
    undo_.back().shapeBefore = shape.shapeBefore;
    undo_.back().shapeAfter = shape.shapeAfter;
}

void Editor::saveShapes() {
    // What was made and undone again belongs to nobody, and gets no file.
    std::set<std::string> used;
    for (const MeshRenderer& r : world_.scene.pool<MeshRenderer>().data()) {
        if (AssetLibrary::isShape(r.mesh)) used.insert(r.mesh);
    }
    std::error_code ec;
    std::set<std::string> left;
    for (const std::string& name : dirtyShapes_) {
        if (used.count(name) == 0 && !fs::exists(project_.root / name, ec)) {
            left.insert(name);
        } else if (!world_.assets.saveShape(name)) {
            ORANGE_ERROR("Cannot write %s", name.c_str());
            left.insert(name);
        }
    }
    dirtyShapes_ = std::move(left);
}

void Editor::dropShapeEdits() {
    endLive(false);
    modelDrag_ = boxing_ = false;
    liveBase_.reset();
    fieldBase_.reset();
    coarse_.clear();
    for (const std::string& name : dirtyShapes_) world_.assets.reloadShape(name);
    dirtyShapes_.clear();
    picked_.clear();
    modeling_ = false;
    modelTool_ = 0;
    modelLine_.clear();
    stepId_ = 0;
}

void Editor::separateFaces() {
    Entity e = kNoEntity;
    const ShapeAsset* s = modelActive() ? editedShape(&e) : nullptr;
    const std::vector<int> faces = s != nullptr ? s->mesh.as(picked_, PolySelection::Faces).faces : std::vector<int>{};
    if (faces.empty() || faces.size() == s->mesh.faces.size()) return;
    ShapeState part{s->mesh.part(faces), s->materials, {}};
    tidyMaterials(part);
    const std::string file = newShapeName(world_.scene.info(e).name);
    if (!changeShape("Separate faces", [&](ShapeState& now) {
            PolySelection gone;
            gone.faces = faces;
            now.mesh.remove(gone);
            tidyMaterials(now);
            now.picked.clear();
            return true;
        })) return;
    Change first = std::move(undo_.back());
    undo_.pop_back();
    world_.assets.putShape(file, part.mesh, part.materials);
    dirtyShapes_.insert(file);
    Scene& scene = world_.scene;
    const Entity made = scene.create(scene.info(e).name + " part", scene.transform(e).parent);
    scene.transform(made).position = scene.transform(e).position;
    scene.transform(made).rotation = scene.transform(e).rotation;
    scene.transform(made).scale = scene.transform(e).scale;
    scene.markDirty(made);
    const MeshRenderer from = *scene.get<MeshRenderer>(e);
    scene.add<MeshRenderer>(made) = from;
    scene.get<MeshRenderer>(made)->mesh = file;
    if (scene.get<Collider>(e) != nullptr) {
        const Collider same = *scene.get<Collider>(e);
        scene.add<Collider>(made) = same;
    }
    record(first.label, {}, {made});
    undo_.back().shape = first.shape;
    undo_.back().shapeBefore = first.shapeBefore;
    undo_.back().shapeAfter = first.shapeAfter;
}

void Editor::makeShapeOwn() {
    settleModel();
    Entity e = kNoEntity;
    const ShapeAsset* s = playing() ? nullptr : editedShape(&e);
    if (s == nullptr) return;
    updateEdit();
    ShapeState state = shapeState(*s);
    const std::string file = newShapeName(world_.scene.info(e).name);
    const Snapshot before = capture({e});
    world_.assets.putShape(file, state.mesh, state.materials);
    world_.scene.get<MeshRenderer>(e)->mesh = file;
    world_.scene.pool<MeshRenderer>().touch(e);
    record("Make shape its own", before, {});
    undo_.back().shape = file;
    undo_.back().shapeAfter = std::make_shared<const ShapeState>(std::move(state));
    dirtyShapes_.insert(file);
}

void Editor::modelActions() {
    const auto shape = [this] { return !playing() && editedShape() != nullptr; };
    const auto parts = [this] { return modelActive(); };
    const auto some = [this] { return modelActive() && !picked_.empty(); };
    const auto add = [this](const char* name, const char* icon, ImGuiKeyChord key, std::function<void()> run, std::function<bool()> enabled, bool line = false) {
        actions_.push_back(Action{"Model", name, icon, key, std::move(run), std::move(enabled), {}, line, false});
    };
    const auto change = [this](const char* name, std::function<bool(ShapeState&)> f) {
        return [this, name, f = std::move(f)] {
            if (changeShape(name, f)) return;
            modelHint_ = std::string(name) + ": not possible with what is picked";
            modelHintUntil_ = ImGui::GetTime() + 4;
        };
    };
    add("Edit parts", ICON_FA_DRAW_POLYGON, ImGuiKey_Tab, [this] { setModeling(!modeling_); }, [this] { return !playing() && (modeling_ || editedShape() != nullptr); });
    add("Turn into a shape", "", 0, [this] {
        if (turnIntoShape(primary())) return;
        modelHint_ = "Only a mesh without bones and with less than 60,000 triangles can become a shape";
        modelHintUntil_ = ImGui::GetTime() + 5;
    }, [this] { return !playing() && world_.scene.valid(primary()) && world_.scene.get<MeshRenderer>(primary()) != nullptr && editedShape() == nullptr; });
    add("Sculpt", ICON_FA_PAINTBRUSH, ImGuiKey_V, [this] {
        const bool on = modelTool_ != 3;
        if (on && !modeling_) setModeling(true);
        settleModel();
        modelTool_ = on ? 3 : 0;
        modelLine_.clear();
    }, [this] { return !playing() && editedShape() != nullptr; });
    add("Finer everywhere", "", 0, change("Finer everywhere", [](ShapeState& s) {
        PolySelection all;
        for (std::size_t f = 0; f < s.mesh.faces.size(); ++f) all.faces.push_back(static_cast<int>(f));
        s.picked.clear();
        return s.mesh.faces.size() < 250000 && s.mesh.subdivide(all, 1);
    }), shape);
    add("Unwrap", "", 0, [this] {
        const std::vector<PolyEdge> seams = picked_.mode == PolySelection::Edges ? picked_.edges : std::vector<PolyEdge>{};
        int pieces = 0;
        changeShape("Unwrap", [&](ShapeState& s) { return (pieces = s.mesh.unwrap(unwrapAngle_, seams)) > 0; });
        modelHint_ = "Laid out in " + std::to_string(pieces) + (pieces == 1 ? " piece" : " pieces");
        modelHintUntil_ = ImGui::GetTime() + 4;
    }, shape);
    add("Draw a footprint", ICON_FA_PENCIL, 0, [this] {
        settleModel();
        modelTool_ = 2;
        modelLine_.clear();
    }, [this] { return !playing(); });
    const auto both = [this] { return !playing() && selection_.size() > 1; };
    add("Combine shapes", "", 0, [this] { combineSelection(Combine::Add); }, both, true);
    add("Subtract shapes", "", 0, [this] { combineSelection(Combine::Subtract); }, both);
    add("Keep what shapes share", "", 0, [this] { combineSelection(Combine::Intersect); }, both);

    const auto mode = [this](int m) {
        return [this, m] {
            settleModel();
            picked_ = editedShape()->mesh.as(picked_, m);
        };
    };
    add("Pick points", "", ImGuiKey_1, mode(PolySelection::Points), parts, true);
    add("Pick edges", "", ImGuiKey_2, mode(PolySelection::Edges), parts);
    add("Pick faces", "", ImGuiKey_3, mode(PolySelection::Faces), parts);
    add("Pick loop", "", ImGuiKey_L, [this] {
        const PolyMesh& m = editedShape()->mesh;
        std::set<PolyEdge> all;
        for (const PolyEdge& e : picked_.edges) {
            for (const PolyEdge& x : m.loop(e)) all.insert(x);
        }
        picked_.edges.assign(all.begin(), all.end());
    }, some);
    add("Pick ring", "", 0, [this] {
        const PolyMesh& m = editedShape()->mesh;
        std::set<PolyEdge> all;
        for (const PolyEdge& e : picked_.edges) {
            for (const PolyEdge& x : m.ring(e)) all.insert(x);
        }
        picked_.edges.assign(all.begin(), all.end());
    }, some);
    add("Pick more", "", 0, [this] { picked_ = editedShape()->mesh.grow(picked_); }, some);
    add("Pick less", "", 0, [this] { picked_ = editedShape()->mesh.shrink(picked_); }, some);
    add("Pick linked", "", 0, [this] {
        const PolyMesh& m = editedShape()->mesh;
        const std::vector<int> points = m.pointsOf(picked_);
        std::set<int> all;
        for (std::size_t f = 0; f < m.faces.size(); ++f) {
            const std::vector<int>& p = m.faces[f].points;
            if (all.count(static_cast<int>(f)) == 0 && std::any_of(p.begin(), p.end(), [&](int i) { return std::binary_search(points.begin(), points.end(), i); })) {
                for (const int x : m.connected(static_cast<int>(f))) all.insert(x);
            }
        }
        PolySelection faces;
        faces.faces.assign(all.begin(), all.end());
        picked_ = m.as(faces, picked_.mode);
    }, some);
    add("Pick the others", "", 0, [this] {
        const PolyMesh& m = editedShape()->mesh;
        PolySelection all;
        for (std::size_t f = 0; f < m.faces.size(); ++f) all.faces.push_back(static_cast<int>(f));
        all = m.as(all, picked_.mode);
        const auto without = [](auto& list, const auto& gone) { std::erase_if(list, [&](const auto& x) { return std::find(gone.begin(), gone.end(), x) != gone.end(); }); };
        without(all.points, picked_.points);
        without(all.edges, picked_.edges);
        without(all.faces, picked_.faces);
        picked_ = all;
    }, parts);

    add("Extrude", "", ImGuiKey_T, [this] { useStep(ModelStep::Extrude); }, parts, true);
    add("Inset", "", ImGuiKey_I, [this] { useStep(ModelStep::Inset); }, parts);
    add("Bevel", "", ImGuiKey_B, [this] { useStep(ModelStep::Bevel); }, parts);
    add("Loop cut", "", ImGuiKey_C, [this] { useStep(ModelStep::LoopCut); }, parts);
    add("Cut along a line", ICON_FA_SCISSORS, ImGuiKey_K, [this] {
        settleModel();
        modelTool_ = 1;
        modelLine_.clear();
    }, parts);
    add("Subdivide", "", 0, [this] { useStep(ModelStep::Subdivide); }, some);
    add("Bridge", "", 0, [this] { useStep(ModelStep::Bridge); }, some);
    add("Fill hole", "", ImGuiKey_P, change("Fill hole", [](ShapeState& s) { return s.mesh.fill(s.picked); }), some);
    add("Connect points", "", ImGuiKey_J, change("Connect points", [](ShapeState& s) { return s.mesh.connect(s.picked); }), some);
    add("Merge points", "", ImGuiKey_M, change("Merge points", [](ShapeState& s) { return s.mesh.mergePoints(s.picked); }), some);
    add("Dissolve", "", ImGuiKey_Backspace, change("Dissolve", [](ShapeState& s) { return s.mesh.dissolve(s.picked); }), some);
    add("Flip faces", "", ImGuiKey_N, change("Flip faces", [](ShapeState& s) { return s.mesh.flip(s.picked); }), some);
    add("Flatten", "", 0, change("Flatten", [](ShapeState& s) { return s.mesh.flatten(s.picked); }), some);
    add("Snap points to the grid", "", 0, [this] {
        Entity e = kNoEntity;
        if (editedShape(&e) == nullptr) return;
        const Mat4 w = world_.scene.transform(e).world, back = inverse(w);
        changeShape("Snap points to the grid", [&](ShapeState& s) {
            bool moved = false;
            for (const int i : s.mesh.pointsOf(s.picked)) {
                Vec3& p = s.mesh.points[static_cast<std::size_t>(i)];
                const Vec3 at = transformPoint(w, p);
                const auto step = [&](float v) { return std::round(v / snapMove_) * snapMove_; };
                const Vec3 to = transformPoint(back, {step(at.x), step(at.y), step(at.z)});
                moved = moved || lengthSquared(to - p) > 1e-12f;
                p = to;
            }
            return moved;
        });
    }, some);
    add("Separate faces", "", 0, [this] { separateFaces(); }, some);
    add("Fit picture", "", 0, change("Fit picture", [](ShapeState& s) {
        const std::vector<int> faces = s.mesh.as(s.picked, PolySelection::Faces).faces;
        Vec2 lo{1e30f, 1e30f}, hi{-1e30f, -1e30f};
        for (const int f : faces) {
            PolyFace& g = s.mesh.faces[static_cast<std::size_t>(f)];
            g.shift = {};
            g.angle = 0;
            g.repeat = {1, 1};
            for (std::size_t i = 0; i < g.points.size(); ++i) {
                const Vec2 t = s.mesh.uvAt(f, static_cast<int>(i));
                lo = {std::min(lo.x, t.x), std::min(lo.y, t.y)};
                hi = {std::max(hi.x, t.x), std::max(hi.y, t.y)};
            }
        }
        if (faces.empty() || hi.x - lo.x < 1e-6f || hi.y - lo.y < 1e-6f) return false;
        for (const int f : faces) {
            PolyFace& g = s.mesh.faces[static_cast<std::size_t>(f)];
            g.repeat = {1 / (hi.x - lo.x), 1 / (hi.y - lo.y)};
            g.shift = {-lo.x * g.repeat.x, -lo.y * g.repeat.y};
        }
        return true;
    }), some, true);
    add("Lay picture by size", "", 0, change("Lay picture by size", [](ShapeState& s) {
        const std::vector<int> faces = s.mesh.as(s.picked, PolySelection::Faces).faces;
        for (const int f : faces) {
            PolyFace& g = s.mesh.faces[static_cast<std::size_t>(f)];
            g.uv.clear();
            g.shift = {};
            g.angle = 0;
            g.repeat = {1, 1};
        }
        return !faces.empty();
    }), some);

    add("Lay everything by size", "", 0, change("Lay everything by size", [](ShapeState& s) {
        for (PolyFace& g : s.mesh.faces) {
            g.uv.clear();
            g.shift = {};
            g.angle = 0;
            g.repeat = {1, 1};
        }
        return true;
    }), shape);

    add("Round shape", "", 0, change("Round shape", [](ShapeState& s) {
        s.picked.clear();
        if (s.mesh.faces.size() > 50000) return false;
        s.mesh.rounder(1);
        return true;
    }), shape, true);
    add("Weld points", "", 0, change("Weld points", [](ShapeState& s) {
        s.picked.clear();
        return s.mesh.weld(0.001f) > 0;
    }), shape);
    static const char* const mirrors[] = {"Mirror shape along X", "Mirror shape along Y", "Mirror shape along Z"};
    for (int axis = 0; axis < 3; ++axis) {
        add(mirrors[axis], "", 0, change(mirrors[axis], [axis](ShapeState& s) {
            s.picked.clear();
            s.mesh.mirror(axis, true);
            return true;
        }), shape);
    }
    add("Origin below", "", 0, [this] { centerShape(); }, shape);
    add("Apply scale", "", 0, [this] { bakeScale(); }, shape);
    add("Make shape its own", "", 0, [this] { makeShapeOwn(); }, shape);
}

// ---- Keys -----------------------------------------------------------------------------------------------

void Editor::frameModel() {
    Entity e = kNoEntity;
    const ShapeAsset* s = editedShape(&e);
    if (s == nullptr) return;
    std::vector<int> points = s->mesh.pointsOf(picked_);
    Vec3 lo{FLT_MAX, FLT_MAX, FLT_MAX}, hi = -lo;
    const Mat4& w = world_.scene.transform(e).world;
    for (const int p : points) {
        const Vec3 at = transformPoint(w, s->mesh.points[static_cast<std::size_t>(p)]);
        lo = minVec(lo, at);
        hi = maxVec(hi, at);
    }
    camera.focus = std::clamp(length(hi - lo) * 1.6f, 0.6f, 400.0f);
    camera.position = (lo + hi) * 0.5f - rotate(camera.rotation(), Vec3{0, 0, -1}) * camera.focus;
}

// What these keys do to entities, they do to what is picked.
bool Editor::modelShortcut(const std::string& action) {
    if (modelLive_ && (action == "Undo" || action == "Delete")) {
        endLive(false);
        return true;
    }
    if (!modelActive()) return false;
    if (action == "Delete") {
        if (!picked_.empty()) changeShape("Delete parts", [](ShapeState& s) { return s.mesh.remove(s.picked) && (tidyMaterials(s), true); });
        return true;
    }
    if (action == "Duplicate") {
        if (picked_.mode == PolySelection::Faces) changeShape("Duplicate faces", [](ShapeState& s) { return s.mesh.duplicate(s.picked); });
        return true;
    }
    if (action == "Select all") {
        const ShapeAsset* s = editedShape();
        PolySelection all;
        for (std::size_t f = 0; f < s->mesh.faces.size(); ++f) all.faces.push_back(static_cast<int>(f));
        picked_ = s->mesh.as(all, picked_.mode);
        return true;
    }
    if (action == "Frame selection" && !picked_.empty()) {
        frameModel();
        return true;
    }
    return false;
}

bool Editor::modelEscape() {
    if (modelLive_) {
        endLive(false);
        return true;
    }
    if (modelTool_ != 0) {
        modelTool_ = 0;
        modelLine_.clear();
        return true;
    }
    if (!modelActive()) return false;
    if (!picked_.empty()) picked_.clear();
    else setModeling(false);
    return true;
}

// ---- Picking --------------------------------------------------------------------------------------------

void Editor::modelCache() {
    const ShapeAsset* s = editedShape();
    if (s == nullptr || (modelParts_.name == s->name && modelParts_.version == world_.assets.meshVersion)) return;
    modelParts_.name = s->name;
    modelParts_.version = world_.assets.meshVersion;
    modelParts_.edges.clear();
    for (auto& [e, f] : s->mesh.edges()) modelParts_.edges.emplace_back(e, std::move(f));
    modelParts_.triangles.clear();
    modelParts_.normals.clear();
    for (std::size_t f = 0; f < s->mesh.faces.size(); ++f) {
        modelParts_.triangles.push_back(s->mesh.triangles(static_cast<int>(f)));
        modelParts_.normals.push_back(s->mesh.normal(static_cast<int>(f)));
    }
    // It can also have changed without anybody asking, when its file did.
    for (PolySelection* p : {&picked_, &modelHover_}) {
        const int points = static_cast<int>(s->mesh.points.size()), faces = static_cast<int>(s->mesh.faces.size());
        std::erase_if(p->points, [&](int i) { return i < 0 || i >= points; });
        std::erase_if(p->faces, [&](int i) { return i < 0 || i >= faces; });
        std::erase_if(p->edges, [&](const PolyEdge& e) { return !std::binary_search(modelParts_.edges.begin(), modelParts_.edges.end(), std::pair{e, std::vector<int>{}}, [](const auto& a, const auto& b) { return a.first < b.first; }); });
    }
}

// The nearest face that looks this way. Others cannot be seen either.
static int rayFace(const PolyMesh& m, const std::vector<std::vector<int>>& triangles, const Vec3& from, const Vec3& way, float& distance) {
    int best = -1;
    for (std::size_t f = 0; f < m.faces.size() && f < triangles.size(); ++f) {
        const std::vector<int>& p = m.faces[f].points;
        for (std::size_t i = 0; i + 2 < triangles[f].size(); i += 3) {
            const Vec3& a = m.points[static_cast<std::size_t>(p[static_cast<std::size_t>(triangles[f][i])])];
            const Vec3 e1 = m.points[static_cast<std::size_t>(p[static_cast<std::size_t>(triangles[f][i + 1])])] - a;
            const Vec3 e2 = m.points[static_cast<std::size_t>(p[static_cast<std::size_t>(triangles[f][i + 2])])] - a;
            const Vec3 h = cross(way, e2);
            const float det = dot(e1, h);
            if (det < 1e-12f) continue;
            const Vec3 o = from - a;
            const float u = dot(o, h) / det;
            const Vec3 q = cross(o, e1);
            const float v = dot(way, q) / det, t = dot(e2, q) / det;
            if (u < 0 || v < 0 || u + v > 1 || t <= 0 || t >= distance) continue;
            distance = t;
            best = static_cast<int>(f);
        }
    }
    return best;
}

bool Editor::modelSees(const Vec3& local) {
    if (modelXray_) return true;
    Entity e = kNoEntity;
    const ShapeAsset* s = editedShape(&e);
    const Mat4 w = world_.scene.transform(e).world;
    const Mat4 inv = inverse(w);
    // A little shorter than the way there, so that what it lies on is not in the way.
    const Vec3 eye = transformPoint(inv, editorView().position);
    float distance = 0.999f;
    return rayFace(s->mesh, modelParts_.triangles, eye, local - eye, distance) < 0;
}

bool Editor::modelPick(const ImVec2& origin, const ImVec2& size, const ImVec2& mouse, PolySelection& out) {
    Entity e = kNoEntity;
    const ShapeAsset* s = editedShape(&e);
    out = {};
    out.mode = picked_.mode;
    if (s == nullptr) return false;
    modelCache();
    const Mat4& w = world_.scene.transform(e).world;
    const CameraView view = editorView();
    const Lens lens(view, origin, size, w);
    std::vector<std::pair<float, std::size_t>> near;
    if (picked_.mode == PolySelection::Points) {
        for (std::size_t i = 0; i < s->mesh.points.size(); ++i) {
            ImVec2 p;
            if (!lens.at(s->mesh.points[i], p)) continue;
            if (const float d = std::hypot(p.x - mouse.x, p.y - mouse.y); d < 14) near.emplace_back(d, i);
        }
        std::sort(near.begin(), near.end());
        for (std::size_t k = 0; k < std::min<std::size_t>(near.size(), 12); ++k) {
            if (!modelSees(s->mesh.points[near[k].second])) continue;
            out.points = {static_cast<int>(near[k].second)};
            return true;
        }
        return false;
    }
    if (picked_.mode == PolySelection::Edges) {
        std::vector<Vec3> at(modelParts_.edges.size());
        for (std::size_t i = 0; i < modelParts_.edges.size(); ++i) {
            const Vec3 &a = s->mesh.points[static_cast<std::size_t>(modelParts_.edges[i].first.first)], &b = s->mesh.points[static_cast<std::size_t>(modelParts_.edges[i].first.second)];
            ImVec2 p, q;
            if (!lens.line(a, b, p, q)) continue;
            float t = 0;
            const float d = toSegment(mouse, p, q, t);
            if (d >= 11) continue;
            // Even steps on the picture are not even in the world.
            const float wa = std::max(lens.clip(a).w, 0.02f), wb = std::max(lens.clip(b).w, 0.02f);
            const float share = t / wb / ((1 - t) / wa + t / wb);
            at[i] = a + (b - a) * share;
            near.emplace_back(d, i);
        }
        std::sort(near.begin(), near.end());
        for (std::size_t k = 0; k < std::min<std::size_t>(near.size(), 12); ++k) {
            if (!modelSees(at[near[k].second])) continue;
            out.edges = {modelParts_.edges[near[k].second].first};
            return true;
        }
        return false;
    }
    const float x = (mouse.x - origin.x) / size.x * 2 - 1, y = 1 - (mouse.y - origin.y) / size.y * 2;
    const float t = std::tan(radians(view.fov) * 0.5f);
    const Mat4 inv = inverse(w);
    float distance = FLT_MAX;
    const int f = rayFace(s->mesh, modelParts_.triangles, transformPoint(inv, view.position), transformDirection(inv, rotate(view.rotation, Vec3{x * t * size.x / size.y, y * t, -1})), distance);
    if (f >= 0) out.faces = {f};
    return f >= 0;
}

PolySelection Editor::modelBox(const ImVec2& origin, const ImVec2& size, const ImVec2& from, const ImVec2& to) {
    Entity e = kNoEntity;
    const ShapeAsset* s = editedShape(&e);
    PolySelection out;
    out.mode = picked_.mode;
    if (s == nullptr) return out;
    modelCache();
    const Lens lens(editorView(), origin, size, world_.scene.transform(e).world);
    const ImRect box(std::min(from.x, to.x), std::min(from.y, to.y), std::max(from.x, to.x), std::max(from.y, to.y));
    std::vector<bool> in(s->mesh.points.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        ImVec2 p;
        in[i] = lens.at(s->mesh.points[i], p) && box.Contains(p);
    }
    const auto has = [&](int p) { return in[static_cast<std::size_t>(p)]; };
    if (picked_.mode == PolySelection::Points) {
        for (std::size_t i = 0; i < in.size(); ++i) {
            if (in[i] && modelSees(s->mesh.points[i])) out.points.push_back(static_cast<int>(i));
        }
    } else if (picked_.mode == PolySelection::Edges) {
        for (const auto& [edge, faces] : modelParts_.edges) {
            if (has(edge.first) && has(edge.second) && modelSees((s->mesh.points[static_cast<std::size_t>(edge.first)] + s->mesh.points[static_cast<std::size_t>(edge.second)]) * 0.5f)) out.edges.push_back(edge);
        }
    } else {
        const Vec3 eye = transformPoint(inverse(world_.scene.transform(e).world), editorView().position);
        for (std::size_t f = 0; f < s->mesh.faces.size(); ++f) {
            const std::vector<int>& p = s->mesh.faces[f].points;
            if (!std::all_of(p.begin(), p.end(), has)) continue;
            const Vec3 c = s->mesh.center(static_cast<int>(f));
            if (modelXray_ || (dot(modelParts_.normals[f], eye - c) > 0 && modelSees(c))) out.faces.push_back(static_cast<int>(f));
        }
    }
    return out;
}

// ---- The mouse ------------------------------------------------------------------------------------------

bool Editor::modelView(const ImVec2& origin, const ImVec2& size, bool hovered) {
    panelVisible_["Viewport"] = hovered;
    const ImGuiIO& io = ImGui::GetIO();
    if (!sculptShape_.empty() && !(modelTool_ == 3 && modelActive() && editedShape()->name == sculptShape_)) leaveSculpture();
    if (fieldBase_ != nullptr && !ImGui::IsAnyItemActive()) {
        pushShape(fieldLabel_, fieldShape_, fieldBase_);
        fieldBase_.reset();
    }
    if (!coarse_.empty() && !modelLive_ && !modelDrag_ && !ImGui::IsAnyItemActive()) settleModel();
    if (modelTool_ == 2 && !playing()) {
        // Corners on the ground, or on whatever the first one is set on.
        Vec3 from, way;
        mouseRay(origin, size, from, way);
        float distance = 0;
        Vec3 at;
        bool valid = false;
        const float height = modelLine_.empty() ? 0 : modelLine_[0].y;
        if (modelLine_.empty() && pick(from, way, &distance) != kNoEntity) {
            at = from + way * distance;
            valid = true;
        } else if (std::fabs(way.y) > 1e-4f && (height - from.y) / way.y > 0) {
            at = from + way * ((height - from.y) / way.y);
            valid = length(at - from) < 2000;
        }
        if (!io.KeyCtrl) {
            at.x = std::round(at.x / snapMove_) * snapMove_;
            at.z = std::round(at.z / snapMove_) * snapMove_;
        }
        if (!modelLine_.empty()) at.y = height;
        const bool closes = modelLine_.size() >= 4 && length(at - modelLine_[0]) < snapMove_ * 0.6f;  // The last one is the mouse.
        if (!modelLine_.empty()) modelLine_.back() = at;
        const bool done = ImGui::IsKeyPressed(ImGuiKey_Enter, false) || (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left));
        if (hovered && valid && !done && !closes && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.KeyAlt) {
            if (modelLine_.empty()) modelLine_.push_back(at);
            modelLine_.push_back(at);
        } else if (modelLine_.size() >= 4 && (done || (closes && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && hovered))) {
            modelLine_.pop_back();
            // Clicks on the same place, and a middle for the shape to turn around.
            std::vector<Vec3> outline;
            for (const Vec3& p : modelLine_) {
                if (outline.empty() || length(p - outline.back()) > 1e-3f) outline.push_back(p);
            }
            if (outline.size() > 1 && length(outline.front() - outline.back()) < 1e-3f) outline.pop_back();
            modelTool_ = 0;
            modelLine_.clear();
            if (outline.size() >= 3) {
                Vec3 lo = outline[0], hi = outline[0];
                for (const Vec3& p : outline) {
                    lo = minVec(lo, p);
                    hi = maxVec(hi, p);
                }
                const Vec3 middle{(lo.x + hi.x) * 0.5f, lo.y, (lo.z + hi.z) * 0.5f};
                for (Vec3& p : outline) p -= middle;
                ModelStep step;
                step.kind = ModelStep::Prism;
                step.amount = drawHeight_;
                step.outline = std::move(outline);
                const Entity made = createShape("Block", std::move(step));
                if (made != kNoEntity) {
                    world_.scene.transform(made).position = middle;
                    world_.scene.markDirty(made);
                    for (Change::Item& item : undo_.back().items) item.after = savedEntity(made);
                }
            }
        }
        return true;
    }
    if (!modelActive()) {
        if (modelLive_ || modelDrag_) settleModel();
        return false;
    }
    if (modelTool_ == 3) return sculptView(origin, size, hovered);
    Entity e = kNoEntity;
    ShapeAsset* s = editedShape(&e);
    modelCache();
    modelHover_.clear();

    if (modelLive_) {
        if (s->name != liveShape_) {
            endLive(false);
            return false;
        }
        const ImVec2 mouse = io.MousePos;
        // So that a pixel of the mouse is a pixel at the place where it happens.
        const Mat4& w = world_.scene.transform(e).world;
        Vec3 c{}, n{};
        const std::vector<int> points = liveBase_->mesh.pointsOf(liveBase_->picked);
        for (const int p : points) c += liveBase_->mesh.points[static_cast<std::size_t>(p)] * (1.0f / static_cast<float>(points.size()));
        for (const int f : liveBase_->mesh.as(liveBase_->picked, PolySelection::Faces).faces) n += liveBase_->mesh.normal(f);
        const Lens lens(editorView(), origin, size, w);
        const float unit = std::max(lens.clip(c).w, 0.05f) / lens.scale / std::max(worldScale(w), 1e-6f);
        const ImVec2 moved(mouse.x - liveFrom_.x, mouse.y - liveFrom_.y);
        float amount = (moved.x - moved.y) * unit;
        ImVec2 a, b;
        if (modelStep_.kind == ModelStep::Extrude && lengthSquared(n) > 0.01f && lens.at(c, a) && lens.at(c + normalizedOrZero(n) * unit * 100, b) && std::hypot(b.x - a.x, b.y - a.y) > 25) {
            const float l = std::hypot(b.x - a.x, b.y - a.y);
            amount = (moved.x * (b.x - a.x) + moved.y * (b.y - a.y)) / l * unit * 100 / l;
        }
        if (modelStep_.kind == ModelStep::LoopCut) amount = std::clamp(moved.x / 200, -1.0f, 1.0f);
        if (snap_ != io.KeyCtrl && modelStep_.kind != ModelStep::LoopCut) amount = std::round(amount / snapMove_) * snapMove_;
        if (modelStep_.kind == ModelStep::Inset || modelStep_.kind == ModelStep::Bevel) amount = std::max(amount, 0.0f);
        int count = modelStep_.count;
        if (io.MouseWheel != 0 && (modelStep_.kind == ModelStep::Bevel || modelStep_.kind == ModelStep::LoopCut)) count = std::clamp(count + (io.MouseWheel > 0 ? 1 : -1), 1, 32);
        if (amount != modelStep_.amount || count != modelStep_.count || coarse_ != liveShape_) {
            modelStep_.amount = amount;
            modelStep_.count = count;
            ShapeState now = *liveBase_;
            if (!runStep(modelStep_, now)) now = *liveBase_;
            picked_ = now.picked;
            showShape(liveShape_, now, false);
        }
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) endLive(false);
        else if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsKeyPressed(ImGuiKey_Enter, false)) endLive(true);
        return true;
    }
    if (flying_) return false;

    if (modelTool_ == 1) {
        // Along a line on the picture, away from the eye. It sticks to points and to the middle of edges.
        Vec3 from, way;
        mouseRay(origin, size, from, way);
        Vec3 at = from + way;
        const Mat4& w = world_.scene.transform(e).world;
        const Lens lens(editorView(), origin, size, w);
        float best = 12;
        const auto stick = [&](const Vec3& p) {
            ImVec2 x;
            if (!lens.at(p, x)) return;
            const float d = std::hypot(x.x - io.MousePos.x, x.y - io.MousePos.y);
            if (d >= best || !modelSees(p)) return;
            best = d;
            at = from + normalizedOrZero(transformPoint(w, p) - from);
        };
        if (!io.KeyCtrl) {
            for (const Vec3& p : s->mesh.points) stick(p);
            for (const auto& [edge, faces] : modelParts_.edges) stick((s->mesh.points[static_cast<std::size_t>(edge.first)] + s->mesh.points[static_cast<std::size_t>(edge.second)]) * 0.5f);
        }
        if (modelLine_.size() == 2) modelLine_[1] = at;
        if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.KeyAlt) {
            if (modelLine_.empty()) {
                modelLine_ = {at, at};
            } else {
                const Mat4 inv = inverse(w);
                const Vec3 eye = transformPoint(inv, from), p = transformPoint(inv, modelLine_[0]), q = transformPoint(inv, modelLine_[1]);
                modelTool_ = 0;
                modelLine_.clear();
                const Vec3 n = cross(p - eye, q - eye);
                changeShape("Cut", [&](ShapeState& state) { return state.mesh.cut(state.picked, eye, n, 0, state.picked.mode == PolySelection::Faces && !state.picked.empty()); });
            }
        }
        return true;
    }

    const bool free = hovered && !io.KeyAlt && !(gizmo_ != 0 && !picked_.empty() && (ImGuizmo::IsOver() || ImGuizmo::IsUsing())) && !ImGuizmo::IsViewManipulateHovered() && !ImGuizmo::IsUsingViewManipulate();
    if (free && !boxing_) modelPick(origin, size, io.MousePos, modelHover_);
    if (free && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        boxing_ = true;
        boxFrom_ = io.MousePos;
        boxTwice_ = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
    }
    if (!boxing_ || ImGui::IsMouseDown(ImGuiMouseButton_Left)) return boxing_;
    boxing_ = false;
    const bool more = io.KeyShift || io.KeyCtrl;
    const bool box = std::hypot(io.MousePos.x - boxFrom_.x, io.MousePos.y - boxFrom_.y) > 5;
    PolySelection got;
    if (box) got = modelBox(origin, size, boxFrom_, io.MousePos);
    else modelPick(origin, size, boxFrom_, got);
    if (boxTwice_ && !box && !got.empty()) {
        // All that belongs together: an edge goes on, a face lies flat with its neighbors.
        if (got.mode == PolySelection::Edges) got.edges = s->mesh.loop(got.edges[0]);
        if (got.mode == PolySelection::Faces) got.faces = s->mesh.coplanar(got.faces[0]);
        if (got.mode == PolySelection::Points) got.points = s->mesh.grow(got).points;
    }
    if (!more) picked_.clear();
    toggle(picked_.points, got.points, box || boxTwice_);
    toggle(picked_.edges, got.edges, box || boxTwice_);
    toggle(picked_.faces, got.faces, box || boxTwice_);
    return true;
}

void Editor::modelGizmo(const ImVec2& origin, const ImVec2& size) {
    const bool wasUsed = modelDrag_;
    gizmoUsed_ = false;
    Entity e = kNoEntity;
    ShapeAsset* s = modelActive() ? editedShape(&e) : nullptr;
    if (s == nullptr || gizmo_ == 0 || picked_.empty() || modelLive_ || modelTool_ != 0 || boxing_) return;
    const Mat4 w = world_.scene.transform(e).world;
    if (!modelDrag_) {
        Vec3 c{}, n{};
        const std::vector<int> points = s->mesh.pointsOf(picked_);
        for (const int p : points) c += s->mesh.points[static_cast<std::size_t>(p)] * (1.0f / static_cast<float>(points.size()));
        Quat q;
        if (localSpace_ || gizmo_ == 3) {
            Vec3 t, k;
            decomposeTransform(w, t, q, k);
            if (picked_.mode == PolySelection::Faces) {
                for (const int f : picked_.faces) n += s->mesh.normal(f);
                // Up is out of the face, if it is not so already for some axis.
                n = normalizedOrZero(n);
                if (std::max({std::fabs(n.x), std::fabs(n.y), std::fabs(n.z)}) < 0.9999f && lengthSquared(n) > 0.5f) q = q * fromTo({0, 1, 0}, n);
            }
        }
        dragStart_ = dragNow_ = composeTransform(transformPoint(w, c), q, {1, 1, 1});
    }
    ImGuizmo::SetOrthographic(false);
    ImGuizmo::SetDrawlist();
    ImGuizmo::SetRect(origin.x, origin.y, size.x, size.y);
    const Mat4 view = SceneRenderer::viewMatrix(editorView());
    const Mat4 projection = gizmoProjection(60, size.x / size.y);
    const ImGuizmo::OPERATION op = gizmo_ == 1 ? ImGuizmo::TRANSLATE : (gizmo_ == 2 ? ImGuizmo::ROTATE : ImGuizmo::SCALE);
    const float step = gizmo_ == 1 ? snapMove_ : (gizmo_ == 2 ? snapAngle_ : snapScale_);
    const float steps[3] = {step, step, step};
    const bool snapping = snap_ != ImGui::GetIO().KeyCtrl;
    const bool changed = ImGuizmo::Manipulate(&view.m[0][0], &projection.m[0][0], op, localSpace_ || gizmo_ == 3 ? ImGuizmo::LOCAL : ImGuizmo::WORLD, &dragNow_.m[0][0], nullptr, snapping ? steps : nullptr);
    gizmoUsed_ = ImGuizmo::IsUsing();
    if (gizmoUsed_ && !wasUsed) {
        ShapeState base = shapeState(*s);
        liveBase_ = std::make_shared<const ShapeState>(base);
        liveShape_ = s->name;
        modelDrag_ = true;
        // With Shift something new grows out of it.
        if (ImGui::GetIO().KeyShift && base.mesh.extrude(base.picked, 0)) {
            picked_ = base.picked;
            showShape(s->name, base, false);
        }
    }
    if (modelDrag_ && !gizmoUsed_) {
        modelDrag_ = false;
        if (s->mesh.points.size() == liveBase_->mesh.points.size() && std::memcmp(s->mesh.points.data(), liveBase_->mesh.points.data(), s->mesh.points.size() * sizeof(Vec3)) == 0) {
            liveBase_.reset();
            return;
        }
        world_.assets.shapeChanged(*s);
        coarse_.clear();
        static const char* const labels[] = {"", "Move parts", "Rotate parts", "Scale parts"};
        pushShape(labels[gizmo_], liveShape_, liveBase_);
        liveBase_.reset();
        return;
    }
    if (!changed) return;
    // From the start each time, so that nothing adds up.
    ShapeState now = *liveBase_;
    if (s->mesh.points.size() != now.mesh.points.size()) now.mesh.extrude(now.picked, 0);
    now.mesh.move(now.picked, inverse(w) * (dragNow_ * inverse(dragStart_)) * w);
    picked_ = now.picked;
    showShape(liveShape_, now, false);
}

// ---- What is seen of it ---------------------------------------------------------------------------------

void Editor::modelOverlay(const ImVec2& origin, const ImVec2& size) {
    ImDrawList* list = ImGui::GetWindowDrawList();
    list->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
    const ImU32 orange = IM_COL32(255, 138, 30, 255), pale = IM_COL32(255, 200, 140, 255);
    const auto hint = [&](const std::string& text, float y) {
        const ImVec2 ts = ImGui::CalcTextSize(text.c_str());
        const ImVec2 p(origin.x + (size.x - ts.x) * 0.5f, origin.y + y);
        list->AddRectFilled(ImVec2(p.x - 10, p.y - 5), ImVec2(p.x + ts.x + 10, p.y + ts.y + 5), IM_COL32(16, 17, 20, 205), 6);
        list->AddText(p, IM_COL32(230, 230, 235, 255), text.c_str());
    };
    if (modelTool_ == 2) {
        const Lens lens(editorView(), origin, size, composeTransform({}, {}, {1, 1, 1}));
        for (std::size_t i = 0; i < modelLine_.size(); ++i) {
            const Vec3 &a = modelLine_[i], &b = modelLine_[(i + 1) % modelLine_.size()];
            ImVec2 p, q;
            if (lens.line(a, b, p, q)) list->AddLine(p, q, i + 1 == modelLine_.size() ? IM_COL32(255, 138, 30, 110) : orange, 2);
            if (lens.at(a, p)) list->AddCircleFilled(p, 4, i == 0 ? pale : orange);
            if (i + 2 == modelLine_.size() && length(b - a) > 0.01f && lens.at((a + b) * 0.5f, p)) {
                char text[32];
                std::snprintf(text, sizeof text, "%.2f m", static_cast<double>(length(b - a)));
                list->AddText(ImVec2(p.x + 8, p.y - 18), IM_COL32(255, 255, 255, 255), text);
            }
        }
        hint(modelLine_.empty() ? "Click the corners of the footprint, one after the other. Ctrl: off the grid. Esc: stop" : "Click the first corner again, or press Enter, when it is complete", 14);
        list->PopClipRect();
        return;
    }
    Entity e = kNoEntity;
    const ShapeAsset* s = modelActive() ? editedShape(&e) : nullptr;
    if (s == nullptr) {
        if (ImGui::GetTime() < modelHintUntil_) hint(modelHint_, 14);
        list->PopClipRect();
        return;
    }
    if (modelTool_ == 3) {
        sculptOverlay(origin, size);
        list->PopClipRect();
        return;
    }
    modelCache();
    const Mat4& w = world_.scene.transform(e).world;
    const CameraView view = editorView();
    const Lens lens(view, origin, size, w);
    const Vec3 eye = transformPoint(inverse(w), view.position);
    const std::vector<Vec3>& points = s->mesh.points;
    const auto at = [&](int i) -> const Vec3& { return points[static_cast<std::size_t>(i)]; };
    std::vector<bool> front(s->mesh.faces.size());
    for (std::size_t f = 0; f < front.size(); ++f) front[f] = dot(modelParts_.normals[f], eye - at(s->mesh.faces[f].points[0])) > 0;
    const auto faceFill = [&](int f, ImU32 color) {
        if (!front[static_cast<std::size_t>(f)] && !modelXray_) return;
        const std::vector<int>& p = s->mesh.faces[static_cast<std::size_t>(f)].points;
        const std::vector<int>& t = modelParts_.triangles[static_cast<std::size_t>(f)];
        const ImDrawListFlags flags = list->Flags;
        list->Flags &= ~ImDrawListFlags_AntiAliasedFill;  // Or the seams between the triangles show.
        for (std::size_t i = 0; i + 2 < t.size(); i += 3) {
            ImVec2 a, b, c;
            if (lens.at(at(p[static_cast<std::size_t>(t[i])]), a) && lens.at(at(p[static_cast<std::size_t>(t[i + 1])]), b) && lens.at(at(p[static_cast<std::size_t>(t[i + 2])]), c)) list->AddTriangleFilled(a, b, c, color);
        }
        list->Flags = flags;
    };
    const auto line = [&](const PolyEdge& x, ImU32 color, float thick) {
        ImVec2 a, b;
        if (lens.line(at(x.first), at(x.second), a, b)) list->AddLine(a, b, color, thick);
    };
    if (picked_.mode == PolySelection::Faces) {
        for (const int f : picked_.faces) faceFill(f, IM_COL32(255, 138, 30, 90));
        for (const int f : modelHover_.faces) faceFill(f, IM_COL32(255, 255, 255, 38));
    }
    // Every edge that some visible side has. In a huge shape only what is picked.
    if (modelParts_.edges.size() < 20000) {
        for (const auto& [x, faces] : modelParts_.edges) {
            const bool seen = std::any_of(faces.begin(), faces.end(), [&](int f) { return front[static_cast<std::size_t>(f)]; });
            if (seen) line(x, faces.size() == 1 ? IM_COL32(255, 96, 96, 200) : IM_COL32(20, 22, 28, 190), 1.2f);
            else if (modelXray_) line(x, IM_COL32(20, 22, 28, 70), 1);
        }
    }
    if (picked_.mode == PolySelection::Edges) {
        for (const PolyEdge& x : picked_.edges) line(x, orange, 3);
        for (const PolyEdge& x : modelHover_.edges) line(x, IM_COL32(255, 255, 255, 200), 3);
    }
    if (picked_.mode == PolySelection::Points) {
        std::vector<bool> seen(points.size(), modelXray_);
        for (std::size_t f = 0; f < front.size(); ++f) {
            for (const int p : s->mesh.faces[f].points) seen[static_cast<std::size_t>(p)] = seen[static_cast<std::size_t>(p)] || front[f];
        }
        ImVec2 p;
        for (std::size_t i = 0; i < points.size() && points.size() < 20000; ++i) {
            if (seen[i] && lens.at(points[i], p)) list->AddRectFilled(ImVec2(p.x - 2.5f, p.y - 2.5f), ImVec2(p.x + 2.5f, p.y + 2.5f), IM_COL32(20, 22, 28, 230));
        }
        for (const int i : picked_.points) {
            if (lens.at(at(i), p)) list->AddCircleFilled(p, 5, orange);
        }
        for (const int i : modelHover_.points) {
            if (lens.at(at(i), p)) list->AddCircle(p, 7, IM_COL32(255, 255, 255, 230), 0, 2);
        }
    }
    if (boxing_) {
        const ImVec2 m = ImGui::GetMousePos();
        if (std::hypot(m.x - boxFrom_.x, m.y - boxFrom_.y) > 5) {
            const ImVec2 a(std::min(m.x, boxFrom_.x), std::min(m.y, boxFrom_.y)), b(std::max(m.x, boxFrom_.x), std::max(m.y, boxFrom_.y));
            list->AddRectFilled(a, b, IM_COL32(255, 138, 30, 30));
            list->AddRect(a, b, orange);
        }
    }
    char text[200];
    if (modelTool_ == 1) {
        if (modelLine_.size() == 2) {
            const Lens free(view, origin, size, composeTransform({}, {}, {1, 1, 1}));
            ImVec2 a, b;
            if (free.at(modelLine_[0], a) && free.at(modelLine_[1], b)) list->AddLine(a, b, orange, 2);
        }
        hint(modelLine_.empty() ? "Click where the cut begins. It sticks to points and to the middle of edges, Ctrl: anywhere" : "Click where the cut ends. Esc: stop", 14);
    } else if (modelLive_) {
        const char* unit = modelStep_.kind == ModelStep::LoopCut ? "" : " m";
        const bool steps = modelStep_.kind == ModelStep::Bevel || modelStep_.kind == ModelStep::LoopCut;
        std::snprintf(text, sizeof text, "%s %.3f%s%s   Click: done   Right click: cancel%s", stepLabel(modelStep_.kind), static_cast<double>(modelStep_.amount), unit, steps ? (", " + std::to_string(modelStep_.count) + (modelStep_.count == 1 ? " step" : " steps")).c_str() : "", steps ? "   Wheel: more steps" : "");
        hint(text, 14);
    } else if (ImGui::GetTime() < modelHintUntil_) {
        hint(modelHint_, 14);
    }
    list->PopClipRect();
}

}  // namespace orange
