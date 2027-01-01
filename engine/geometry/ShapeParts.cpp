#include "engine/geometry/ShapeParts.h"

#include "engine/assets/AssetLibrary.h"
#include "engine/scene/Prefab.h"

namespace orange {

void ShapeParts::sync(Scene& scene, AssetLibrary& assets) {
    Pool<MeshRenderer>& pool = scene.pool<MeshRenderer>();
    const bool other = version_ != assets.shapeVersion;
    if (!other && seen_ == pool.version()) return;
    std::erase_if(shapes_, [&](const auto& item) { return !scene.valid(item.first); });  // The children went with it.
    changed_.clear();
    if (seen_ == 0 || !pool.changes().since(seen_, changed_)) changed_ = pool.entities();
    for (const Entity e : changed_) {
        const MeshRenderer* r = scene.valid(e) ? scene.get<MeshRenderer>(e) : nullptr;
        if (shapes_.count(e) != 0 || (r != nullptr && AssetLibrary::isShape(r->mesh))) update(scene, assets, e);
    }
    if (other) {
        std::vector<Entity> all;
        for (const auto& [e, parts] : shapes_) all.push_back(e);
        for (const Entity e : all) update(scene, assets, e);
    }
    seen_ = pool.version();  // The children are in there, and need nothing.
    version_ = assets.shapeVersion;
}

void ShapeParts::update(Scene& scene, AssetLibrary& assets, Entity e) {
    const MeshRenderer* now = scene.get<MeshRenderer>(e);
    const ShapeAsset* shape = now != nullptr && AssetLibrary::isShape(now->mesh) ? assets.shape(now->mesh) : nullptr;
    std::vector<Entity>& parts = shapes_[e];
    std::size_t count = shape != nullptr ? static_cast<std::size_t>(shape->mesh.slots() - 1) : 0;
    while (parts.size() > count || (!parts.empty() && !scene.valid(parts.back()))) {
        if (scene.valid(parts.back())) scene.destroy(parts.back());
        parts.pop_back();
    }
    if (shape == nullptr) {
        shapes_.erase(e);
        return;
    }
    const MeshRenderer from = *now;  // Adding components can move it.
    for (std::size_t k = 0; k < count; ++k) {
        MeshRenderer want = from;
        want.mesh = from.mesh + "#" + std::to_string(k + 1);
        if (k < shape->materials.size() && !shape->materials[k].empty()) want.material = shape->materials[k];
        if (k >= parts.size()) {
            const Entity p = scene.create("Material " + std::to_string(k + 2), e, prefabId(scene.info(e).uuid, 0x5a9e0000001ull + k));
            scene.info(p).transient = true;
            scene.add<MeshRenderer>(p) = want;
            scene.markDirty(p);
            parts.push_back(p);
            continue;
        }
        MeshRenderer& r = *scene.get<MeshRenderer>(parts[k]);
        if (r.mesh == want.mesh && r.material == want.material && r.visible == want.visible && r.castShadows == want.castShadows && r.decals == want.decals && r.clearView == want.clearView) continue;
        r = want;
        scene.pool<MeshRenderer>().touch(parts[k]);
    }
}

}  // namespace orange
