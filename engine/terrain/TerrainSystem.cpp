#include "engine/terrain/TerrainSystem.h"

#include <cmath>

#include "engine/assets/AssetLibrary.h"
#include "engine/scene/Prefab.h"

namespace orange {

void TerrainSystem::sync(Scene& scene, AssetLibrary& assets) {
    Pool<Terrain>& pool = scene.pool<Terrain>();
    if (pool.size() == 0 && spawned_.empty()) return;
    std::erase_if(spawned_, [&](const auto& item) {
        if (!scene.valid(item.first)) return true;  // Its chunks went with it.
        if (scene.get<Terrain>(item.first) != nullptr) return false;
        for (const Entity c : item.second.chunks) {
            if (scene.valid(c)) scene.destroy(c);
        }
        return true;
    });
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Entity e = pool.entities()[i];
        const Terrain t = pool.data()[i];
        const TerrainAsset* asset = assets.terrain(t.file);
        const std::string surface = "terrain:" + uuidToString(scene.info(e).uuid);
        Spawned& s = spawned_[e];
        const std::size_t count = asset != nullptr ? asset->meshes.size() : 0;
        const bool lost = !s.chunks.empty() && !scene.valid(s.chunks.front());
        if (lost || s.file != t.file || s.chunks.size() != count) {
            for (const Entity c : s.chunks) {
                if (scene.valid(c)) scene.destroy(c);
            }
            s.chunks.clear();
            s.file = t.file;
            for (std::size_t c = 0; c < count; ++c) {
                const Entity chunk = scene.create("Chunk " + std::to_string(c), e, prefabId(scene.info(e).uuid, 0x7e44a0000001ull + c));
                scene.info(chunk).transient = true;
                scene.transform(chunk).position = asset->chunkOrigin(static_cast<int>(c));
                scene.markDirty(chunk);
                MeshRenderer& r = scene.add<MeshRenderer>(chunk);
                r.mesh = t.file + "#" + std::to_string(c);
                r.material = surface;
                r.castShadows = t.castShadows;
                s.chunks.push_back(chunk);
            }
        }
        if (asset == nullptr) continue;
        if (const MeshRenderer* first = scene.get<MeshRenderer>(s.chunks.front()); first != nullptr && first->castShadows != t.castShadows) {
            for (const Entity c : s.chunks) {
                scene.get<MeshRenderer>(c)->castShadows = t.castShadows;
                scene.pool<MeshRenderer>().touch(c);
            }
        }
        // Where the weights lie in the world, and what to mix by them.
        MaterialAsset m;
        m.name = surface;
        m.terrain = true;
        const Mat4& w = scene.transform(e).world;
        const float sx = asset->size() * w.m[0][0];
        const float sz = asset->size() * w.m[2][2];
        const float points = static_cast<float>(asset->side());
        const float inner = static_cast<float>(asset->cells) / points;  // Points are in the middle of texels.
        if (std::fabs(sx) < 1e-6f || std::fabs(sz) < 1e-6f) continue;
        m.baseColor = Vec4{w.m[3][0] - sx * 0.5f - 0.5f / points / (inner / sx), w.m[3][2] - sz * 0.5f - 0.5f / points / (inner / sz), inner / sx, inner / sz};
        m.weights = asset->weightTexture;
        const std::string* layers[4] = {&t.ground, &t.soil, &t.rock, &t.top};
        for (int l = 0; l < 4; ++l) m.layers[l] = assets.material(layers[l]->empty() ? "builtin:default" : *layers[l]);
        assets.setMaterial(std::move(m));
    }
}

bool TerrainSystem::ground(Scene& scene, AssetLibrary& assets, float x, float z, Vec3& point, Vec3& normal, int* layer, Entity* terrain) {
    Pool<Terrain>& pool = scene.pool<Terrain>();
    bool found = false;
    for (std::size_t i = 0; i < pool.size(); ++i) {
        const Entity e = pool.entities()[i];
        const TerrainAsset* asset = assets.terrain(pool.data()[i].file);
        if (asset == nullptr || !scene.activeInHierarchy(e)) continue;
        const Mat4& w = scene.transform(e).world;
        const Vec3 p = transformPoint(inverse(w), Vec3{x, w.m[3][1], z});
        const float half = asset->size() * 0.5f;
        if (std::fabs(p.x) > half || std::fabs(p.z) > half) continue;
        Vec3 n;
        const float h = asset->height(p.x, p.z, &n);
        const Vec3 at = transformPoint(w, Vec3{p.x, h, p.z});
        if (found && at.y <= point.y) continue;
        found = true;
        point = at;
        normal = normalizedOrZero(Vec3{n.x / w.m[0][0], n.y / w.m[1][1], n.z / w.m[2][2]});
        if (layer != nullptr) *layer = asset->layerAt(p.x, p.z);
        if (terrain != nullptr) *terrain = e;
    }
    return found;
}

}  // namespace orange
