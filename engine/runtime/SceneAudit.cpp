#include "engine/runtime/SceneAudit.h"
#include "engine/terrain/PathSystem.h"
#include "engine/core/Calc.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace orange {
namespace {

std::string number(double v, const char* format = "%.0f") {
    char text[64];
    std::snprintf(text, sizeof(text), format, v);
    return text;
}

bool missing(AssetLibrary& assets, const std::string& name) {
    if (name.empty() || name.rfind("builtin:", 0) == 0 || name.rfind("terrain:", 0) == 0 || name.rfind("path:", 0) == 0) return false;
    std::error_code ec;
    return !std::filesystem::exists(assets.resolve(name.substr(0, name.find('#'))), ec);
}

float largest(const Vec3& v) { return std::max({v.x, v.y, v.z}); }

// Where a light drops below one percent of the brightness of white paper in full view.
float usefulRange(const Light& l) { return std::sqrt(l.intensity * largest(l.color) / 0.03f); }

}  // namespace

int SceneAudit::errors() const {
    return static_cast<int>(std::count_if(findings.begin(), findings.end(), [](const Finding& f) { return f.level == Finding::Error; }));
}

SceneAudit auditScene(Scene& scene, AssetLibrary& assets, bool wait) {
    SceneAudit out;
    scene.updateTransforms();
    const auto add = [&](Finding::Level level, const char* code, std::string title, std::string detail) -> Finding& {
        Finding& f = out.findings.emplace_back();
        f.level = level;
        f.code = code;
        f.title = std::move(title);
        f.detail = std::move(detail);
        return f;
    };

    // References to files that do not exist.
    std::map<std::pair<std::string, std::string>, std::vector<Entity>> lost;
    const auto require = [&](const char* kind, const std::string& name, Entity e) {
        if (missing(assets, name)) lost[{kind, name}].push_back(e);
    };
    Pool<MeshRenderer>& renderers = scene.pool<MeshRenderer>();
    for (std::size_t i = 0; i < renderers.size(); ++i) {
        require("mesh", renderers.data()[i].mesh, renderers.entities()[i]);
        require("material", renderers.data()[i].material, renderers.entities()[i]);
    }
    for (std::size_t i = 0; i < scene.pool<Script>().size(); ++i) require("script", scene.pool<Script>().data()[i].file, scene.pool<Script>().entities()[i]);
    for (std::size_t i = 0; i < scene.pool<AudioSource>().size(); ++i) require("sound", scene.pool<AudioSource>().data()[i].clip, scene.pool<AudioSource>().entities()[i]);
    for (std::size_t i = 0; i < scene.pool<Animator>().size(); ++i) {
        require("rig", scene.pool<Animator>().data()[i].rig, scene.pool<Animator>().entities()[i]);
        if (const std::string& graph = scene.pool<Animator>().data()[i].graph; !graph.empty()) require("animation graph", graph, scene.pool<Animator>().entities()[i]);
    }
    for (std::size_t i = 0; i < scene.pool<Info>().size(); ++i) {
        const Info& info = scene.pool<Info>().data()[i];
        const std::string file = info.packed && info.packed->contains("prefab") && (*info.packed)["prefab"].is_string() ? (*info.packed)["prefab"].get<std::string>() : info.prefab;
        if (!file.empty()) require("prefab", file, scene.pool<Info>().entities()[i]);
    }
    for (std::size_t i = 0; i < scene.pool<Terrain>().size(); ++i) {
        const Terrain& t = scene.pool<Terrain>().data()[i];
        const Entity e = scene.pool<Terrain>().entities()[i];
        require("terrain", t.file, e);
        for (const std::string* m : {&t.ground, &t.soil, &t.rock, &t.top}) {
            if (!m->empty()) require("material", *m, e);
        }
    }
    for (std::size_t i = 0; i < scene.pool<Scatter>().size(); ++i) {
        const Scatter& s = scene.pool<Scatter>().data()[i];
        const Entity e = scene.pool<Scatter>().entities()[i];
        if (s.thing.empty()) add(Finding::Warning, "empty-scatter", scene.info(e).name + " plants nothing", "Pick a prefab, a model or a mesh as its Thing.").entities = {e};
        else require("thing to plant", s.thing, e);
        if (!s.material.empty()) require("material", s.material, e);
    }
    for (std::size_t i = 0; i < scene.pool<Path>().size(); ++i) {
        const Path& p = scene.pool<Path>().data()[i];
        const Entity e = scene.pool<Path>().entities()[i];
        if (PathSystem::points(scene, e).size() < 2) add(Finding::Warning, "short-path", scene.info(e).name + " leads nowhere", "A Path goes through its children. Give it at least two.").entities = {e};
        if (!p.thing.empty()) require("thing along a path", p.thing, e);
        for (const std::string* m : {&p.material, &p.surface}) {
            if (!m->empty()) require("material", *m, e);
        }
    }
    for (auto& [key, users] : lost) {
        Finding& f = add(Finding::Error, "missing-file", "Missing " + key.first + ": " + key.second, "Used by " + number(static_cast<double>(users.size())) + " entities. Restore the file or pick another one.");
        f.entities = std::move(users);
    }
    if (scene.pool<Camera>().size() == 0) add(Finding::Warning, "no-camera", "The scene has no camera", "The game would show the default view. Add one with Create, Camera at view.");
    for (std::size_t i = 0; i < scene.pool<Animator>().size(); ++i) {
        const Animator& a = scene.pool<Animator>().data()[i];
        const Rig* rig = missing(assets, a.rig) ? nullptr : assets.rig(a.rig);
        if (rig == nullptr || a.clip.empty() || !a.graph.empty() || rig->findClip(a.clip) >= 0) continue;
        add(Finding::Warning, "missing-clip", "No clip named " + a.clip, a.rig + " plays its first clip instead.").entities = {scene.pool<Animator>().entities()[i]};
    }

    // Geometry.
    // What terrain and scatter make themselves is reported as theirs.
    const auto owner = [&](Entity e) { return scene.info(e).transient ? scene.transform(e).parent : e; };
    std::map<std::string, MeshCost> meshes;
    std::vector<Entity> tiny;
    for (std::size_t i = 0; i < renderers.size(); ++i) {
        const MeshRenderer& r = renderers.data()[i];
        const Entity e = renderers.entities()[i];
        if (missing(assets, r.mesh)) continue;
        MeshCost& c = meshes[r.mesh];
        ++c.instances;
        c.entities.push_back(owner(e));
        const MeshAsset& m = assets.meshes()[static_cast<std::size_t>(assets.mesh(r.mesh))];
        if (c.instances == 1) {
            c.mesh = r.mesh;
            c.triangles = m.lods.empty() ? 0 : m.lods[0].indexCount / 3;
            c.lods = static_cast<int>(m.lods.size());
            c.bytes = m.vertices.size() * sizeof(PackedVertex) + m.indices.size() * sizeof(std::uint32_t) + m.skin.size() * sizeof(SkinVertex);
            out.meshBytes += c.bytes;
        }
        if (!r.castShadows || !r.visible) continue;
        const Mat4& w = scene.transform(e).world;
        const float scale = largest(Vec3{length(Vec3{w.m[0][0], w.m[0][1], w.m[0][2]}), length(Vec3{w.m[1][0], w.m[1][1], w.m[1][2]}), length(Vec3{w.m[2][0], w.m[2][1], w.m[2][2]})});
        if (m.radius * scale < 0.12f && !scene.info(e).transient) tiny.push_back(e);
    }
    for (auto& [name, c] : meshes) {
        if (c.lods <= 1 && c.triangles > 4000 && c.instances >= 4) {
            Finding& f = add(Finding::Warning, "no-detail-levels", name + " cannot be simplified", number(static_cast<double>(c.triangles)) + " triangles times " + number(c.instances) + " instances, at every distance. Usually split edges are the cause: weld the vertices or smooth the normals.");
            f.entities = c.entities;
        }
        out.meshes.push_back(std::move(c));
    }
    std::sort(out.meshes.begin(), out.meshes.end(), [](const MeshCost& a, const MeshCost& b) { return a.triangles * a.instances != b.triangles * b.instances ? a.triangles * a.instances > b.triangles * b.instances : a.mesh < b.mesh; });
    if (tiny.size() >= 8) {
        Finding& f = add(Finding::Hint, "tiny-shadows", number(static_cast<double>(tiny.size())) + " tiny objects cast shadows", "Each is under 25 cm across, about the size of one shadow texel at a distance. Turning their shadows off is hard to see and saves work in every shadow view.");
        f.entities = std::move(tiny);
        f.fixLabel = "Turn their shadows off";
        f.fix = [list = f.entities](Scene& s) {
            for (const Entity e : list) {
                if (MeshRenderer* r = s.get<MeshRenderer>(e)) r->castShadows = false;
            }
            s.pool<MeshRenderer>().touch();
        };
    }

    // Lights.
    Pool<Light>& lights = scene.pool<Light>();
    std::vector<Entity> wide;
    std::vector<Entity> shadowed;
    int views = 0;
    int suns = 0;
    double volume = 0;
    double needed = 0;
    for (std::size_t i = 0; i < lights.size(); ++i) {
        const Light& l = lights.data()[i];
        const Entity e = lights.entities()[i];
        if (l.type == Light::Directional) {
            suns += scene.activeInHierarchy(e);
            continue;
        }
        if (l.castShadows) {
            views += l.type == Light::Point ? 6 : 1;
            shadowed.push_back(e);
        }
        const float useful = usefulRange(l);
        if (l.range > useful * 1.25f && useful > 0.1f) {
            wide.push_back(e);
            volume += calc::pow(static_cast<double>(l.range), 3);
            needed += calc::pow(static_cast<double>(useful), 3);
        }
    }
    if (scene.pool<NavAgent>().size() > 0 && scene.pool<NavArea>().size() == 0) add(Finding::Warning, "no-navigation", "Agents without a navigation area", "They walk straight ahead, through walls. Add one with Create, Navigation area.").entities = scene.pool<NavAgent>().entities();
    if (scene.pool<NavArea>().size() > 1) add(Finding::Warning, "many-areas", number(static_cast<double>(scene.pool<NavArea>().size())) + " navigation areas", "Only the first one is used.").entities = scene.pool<NavArea>().entities();
    if (suns > 1) add(Finding::Warning, "many-suns", number(suns) + " directional lights", "Only the first one lights the scene.");
    if (!wide.empty()) {
        Finding& f = add(Finding::Hint, "light-range", number(static_cast<double>(wide.size())) + (wide.size() == 1 ? " light reaches" : " lights reach") + " farther than they shine", "Past a certain distance their light is too faint to see, but every pixel in range still pays for it. Fitting the range removes " + number(100 * (1 - needed / volume)) + "% of the lit volume.");
        f.entities = std::move(wide);
        f.fixLabel = "Fit the ranges";
        f.fix = [list = f.entities](Scene& s) {
            for (const Entity e : list) {
                if (Light* l = s.get<Light>(e)) l->range = std::max(0.1f, std::round(usefulRange(*l) * 10) / 10);
            }
        };
    }
    if (views > 64) {
        add(Finding::Warning, "shadow-views", number(views) + " local shadow views, room for 64", "The lights that matter least from the camera go without shadows, and they swap as it moves. Turn Cast shadows off where it does not show.").entities = std::move(shadowed);
    }

    // Materials that are equal in everything but the file name.
    std::map<std::string, std::vector<std::string>> same;
    std::map<std::string, std::vector<Entity>> users;
    for (std::size_t i = 0; i < renderers.size(); ++i) {
        const std::string& name = renderers.data()[i].material;
        if (name.rfind("builtin:", 0) == 0 || name.find('#') != std::string::npos || missing(assets, name)) continue;
        std::vector<Entity>& list = users[name];
        if (list.empty()) {
            Json j;
            JsonWriter w{j};
            MaterialAsset& m = assets.materials()[static_cast<std::size_t>(assets.material(name))];
            m.reflect(w);
            if (!m.graph.empty()) j["graph"] = m.graph.save();
            same[j.dump()].push_back(name);
        }
        list.push_back(renderers.entities()[i]);
    }
    for (const auto& [content, names] : same) {
        if (names.size() < 2) continue;
        Finding& f = add(Finding::Hint, "same-material", number(static_cast<double>(names.size())) + " identical materials", names[0] + " and " + names[1] + (names.size() > 2 ? " and others" : "") + " have the same settings. Using one keeps later changes in one place.");
        for (std::size_t i = 1; i < names.size(); ++i) f.entities.insert(f.entities.end(), users[names[i]].begin(), users[names[i]].end());
        f.fixLabel = "Use " + names[0];
        f.fix = [list = f.entities, keep = names[0]](Scene& s) {
            for (const Entity e : list) {
                if (MeshRenderer* r = s.get<MeshRenderer>(e)) r->material = keep;
            }
            s.pool<MeshRenderer>().touch();
        };
    }

    // Textures the scene's materials pull in.
    std::map<std::string, int> textures;  // 0 color, 1 normal, 2 other data.
    for (const auto& [name, list] : users) {
        const MaterialAsset m = assets.materials()[static_cast<std::size_t>(assets.material(name))];
        std::vector<std::pair<std::string, int>> maps{{m.albedoMap, 0}, {m.normalMap, 1}, {m.ormMap, 2}, {m.emissiveMap, 0}};
        if (m.program != nullptr) {  // Then the others do not count.
            maps.clear();
            for (const MaterialProgram::Picture& p : m.program->pictures) maps.emplace_back(p.name, p.normal ? 1 : 0);
            if (!m.program->trouble.empty()) add(Finding::Error, "material-graph", "Nodes do not work: " + name, m.program->trouble + ". The material is shown in plain colors.").entities = list;
            else if (m.program->weight > 120) add(Finding::Hint, "material-graph", name + " takes " + number(m.program->weight) + " steps per pixel", "Noise with much detail and cells cost the most. A picture of the same pattern would be faster.").entities = list;
        }
        for (const auto& [map, use] : maps) {
            if (missing(assets, map)) add(Finding::Error, "missing-file", "Missing texture: " + map, "Used by " + name + ".").entities = list;
            else if (!map.empty()) textures[map] = use;
        }
    }
    for (const auto& [name, use] : textures) assets.texture(name, use == 0, use == 1);
    if (wait) assets.finish();
    for (const auto& [name, use] : textures) {
        out.textureBytes += assets.textureBytes(assets.texture(name, use == 0, use == 1));
    }

    // Physics.
    std::vector<Entity> boxed;
    for (std::size_t i = 0; i < scene.pool<Collider>().size(); ++i) {
        const Entity e = scene.pool<Collider>().entities()[i];
        if (scene.pool<Collider>().data()[i].shape != Collider::Mesh) continue;
        const RigidBody* rb = scene.get<RigidBody>(e);
        const MeshRenderer* r = scene.get<MeshRenderer>(e);
        if (rb != nullptr && rb->type == RigidBody::Dynamic) boxed.push_back(e);
        if (r == nullptr) add(Finding::Warning, "mesh-collider", "Mesh collider without a mesh", "It falls back to its box size. Add a MeshRenderer, which may be invisible.").entities = {e};
        else if (const auto it = std::find_if(out.meshes.begin(), out.meshes.end(), [&](const MeshCost& c) { return c.mesh == r->mesh; }); it != out.meshes.end() && it->triangles > 50000) {
            add(Finding::Hint, "mesh-collider", "Collision uses " + number(static_cast<double>(it->triangles)) + " triangles", r->mesh + " collides at full detail. A simpler mesh on an invisible entity would load faster.").entities = {e};
        }
    }
    if (!boxed.empty()) {
        add(Finding::Warning, "dynamic-mesh", number(static_cast<double>(boxed.size())) + " dynamic bodies have mesh colliders", "Moving bodies cannot use triangles, so they collide as boxes. Choose Box, Sphere or Capsule to make that explicit.").entities = std::move(boxed);
    }
    std::stable_sort(out.findings.begin(), out.findings.end(), [](const Finding& a, const Finding& b) { return a.level < b.level; });
    return out;
}

}  // namespace orange
