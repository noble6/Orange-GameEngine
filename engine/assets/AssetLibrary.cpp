#include "engine/assets/AssetLibrary.h"
#include "engine/assets/ImportCache.h"
#include "engine/core/Jobs.h"
#include "engine/geometry/Sculpt.h"

#include <cgltf.h>
#include <meshoptimizer.h>
#include <stb_image.h>

#include <cstring>
#include <fstream>
#include <functional>
#include <condition_variable>
#include <mutex>
#include <span>
#include <memory>
#include <sstream>
#include <unordered_set>

#include "engine/assets/GltfCompression.h"
#include "engine/assets/Primitives.h"
#include "engine/core/Log.h"
#include "engine/scene/Scene.h"
#include "engine/core/Calc.h"

namespace fs = std::filesystem;

namespace orange {
namespace {

fs::file_time_type modifiedTime(const fs::path& path) {
    std::error_code ec;
    const auto t = fs::last_write_time(path, ec);
    return ec ? fs::file_time_type{} : t;
}

bool isBuiltin(const std::string& name) {
    return name.rfind("builtin:", 0) == 0;
}

std::string extensionOf(const std::string& name) {
    std::string e = fs::path(name).extension().string();
    std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return e;
}

PackedVertex pack(const SourceVertex& v) {
    PackedVertex p{};
    p.position = v.position;
    const Vec3 n = lengthSquared(v.normal) > 0 ? v.normal : Vec3{0, 1, 0};
    const float sum = std::fabs(n.x) + std::fabs(n.y) + std::fabs(n.z);
    float ox = n.x / sum;
    float oy = n.y / sum;
    if (n.z < 0) {
        const float fx = (1 - std::fabs(oy)) * (ox >= 0 ? 1.0f : -1.0f);
        oy = (1 - std::fabs(ox)) * (oy >= 0 ? 1.0f : -1.0f);
        ox = fx;
    }
    p.normal[0] = static_cast<std::int16_t>(meshopt_quantizeSnorm(ox, 16));
    p.normal[1] = static_cast<std::int16_t>(meshopt_quantizeSnorm(oy, 16));
    p.uv[0] = meshopt_quantizeHalf(v.uv.x);
    p.uv[1] = meshopt_quantizeHalf(v.uv.y);
    return p;
}

void computeNormals(std::vector<SourceVertex>& v, const std::vector<std::uint32_t>& idx) {
    for (std::size_t i = 0; i + 2 < idx.size(); i += 3) {
        const Vec3 n = cross(v[idx[i + 1]].position - v[idx[i]].position, v[idx[i + 2]].position - v[idx[i]].position);
        for (std::size_t k = 0; k < 3; ++k) v[idx[i + k]].normal += n;
    }
    for (SourceVertex& p : v) p.normal = normalizedOrZero(p.normal);
}

bool parseObj(const fs::path& path, std::vector<SourceVertex>& vertices, std::vector<std::uint32_t>& indices) {
    std::ifstream in(path);
    if (!in) return false;
    std::vector<Vec3> positions;
    std::vector<Vec3> normals;
    std::vector<Vec2> uvs;
    std::unordered_map<std::string, std::uint32_t> unique;
    bool missingNormals = false;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream s(line);
        std::string tag;
        s >> tag;
        if (tag == "v") {
            Vec3 p;
            s >> p.x >> p.y >> p.z;
            positions.push_back(p);
        } else if (tag == "vn") {
            Vec3 n;
            s >> n.x >> n.y >> n.z;
            normals.push_back(n);
        } else if (tag == "vt") {
            Vec2 t;
            s >> t.x >> t.y;
            uvs.push_back(t);
        } else if (tag == "f") {
            std::vector<std::uint32_t> face;
            std::string corner;
            while (s >> corner) {
                const auto found = unique.find(corner);
                if (found != unique.end()) {
                    face.push_back(found->second);
                    continue;
                }
                long part[3] = {0, 0, 0};
                const char* c = corner.c_str();
                for (int k = 0; k < 3 && *c != '\0'; ++k) {
                    char* end = nullptr;
                    part[k] = std::strtol(c, &end, 10);
                    c = *end == '/' ? end + 1 : end;
                    if (*end != '/') break;
                }
                const auto pick = [](const auto& list, long i, auto& out) {
                    const long n = static_cast<long>(list.size());
                    const long at = i > 0 ? i - 1 : n + i;
                    if (i == 0 || at < 0 || at >= n) return false;
                    out = list[static_cast<std::size_t>(at)];
                    return true;
                };
                SourceVertex v{};
                if (!pick(positions, part[0], v.position)) return false;
                if (pick(uvs, part[1], v.uv)) v.uv.y = 1 - v.uv.y;
                missingNormals |= !pick(normals, part[2], v.normal);
                const std::uint32_t id = static_cast<std::uint32_t>(vertices.size());
                vertices.push_back(v);
                unique.emplace(corner, id);
                face.push_back(id);
            }
            for (std::size_t i = 2; i < face.size(); ++i) {
                indices.insert(indices.end(), {face[0], face[i - 1], face[i]});
            }
        }
    }
    if (missingNormals) {
        for (SourceVertex& v : vertices) v.normal = Vec3{};
        computeNormals(vertices, indices);
    }
    return !indices.empty();
}

// Every place that a joint gets to in some clip.
std::vector<Vec3> jointReach(const Rig& rig) {
    std::vector<Vec3> out;
    if (rig.joints.empty()) return out;
    std::vector<Mat4> nodes;
    for (int c = -1; c < static_cast<int>(rig.clips.size()); ++c) {
        const float length = c < 0 ? 0.0f : rig.clips[static_cast<std::size_t>(c)].duration;
        for (int k = 0; k <= (c < 0 ? 0 : 12); ++k) {
            rig.pose(c, length * static_cast<float>(k) / 12.0f, -1, 0, 1, nodes);
            for (const Rig::Joint& j : rig.joints) out.push_back(translationOf(nodes[static_cast<std::size_t>(j.node)]));
        }
    }
    return out;
}

// A culling sphere that holds in every pose: joints at their farthest, plus how far skin reaches from its joint.
void fitSkinnedBounds(MeshAsset& mesh, const Rig& rig, const std::vector<Vec3>& reach) {
    std::vector<Mat4> rest;
    rig.pose(-1, 0, -1, 0, 1, rest);
    float skin = 0;
    Vec3 lo{1e30f, 1e30f, 1e30f};
    Vec3 hi = -lo;
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        const SkinVertex& s = mesh.skin[i];
        for (int k = 0; k < 4; ++k) {
            if (s.weights[k] == 0) continue;
            const Rig::Joint& j = rig.joints[s.joints[k]];
            const Mat4& node = rest[static_cast<std::size_t>(j.node)];
            const Vec3 p = transformPoint(node * j.inverseBind, mesh.vertices[i].position);
            skin = std::max(skin, length(p - Vec3{node.m[3][0], node.m[3][1], node.m[3][2]}));
        }
    }
    for (const Vec3& p : reach) {
        lo = minVec(lo, p);
        hi = maxVec(hi, p);
    }
    mesh.center = (lo + hi) * 0.5f;
    mesh.radius = 0;
    for (const Vec3& p : reach) mesh.radius = std::max(mesh.radius, length(p - mesh.center));
    const std::size_t count = mesh.vertices.size();
    float moved = 0;
    for (std::size_t i = 0; i < count && !mesh.shapes.deltas.empty(); ++i) {
        float sum = 0;
        for (std::size_t k = i; k < mesh.shapes.deltas.size(); k += count) sum += length(mesh.shapes.deltas[k].position);
        moved = std::max(moved, sum);
    }
    mesh.radius += skin + moved;
}

}  // namespace

AssetLibrary::AssetLibrary() {
    // Slot 0 of every table is the fallback.
    mesh("builtin:cube");
    texture("builtin:white", false);
    texture("builtin:flat", false);
    MaterialAsset fallback;
    fallback.name = "builtin:default";
    addMaterial(std::move(fallback));
    MaterialAsset grid;
    grid.name = "builtin:grid";
    grid.albedoMap = "builtin:grid";
    grid.worldUv = true;
    grid.uvScale = 0.25f;
    grid.roughness = 0.85f;
    grid.baseColor = Vec4{0.62f, 0.62f, 0.64f, 1};
    addMaterial(std::move(grid));
}

void AssetLibrary::setRoot(const fs::path& root) {
    if (root == root_) return;
    root_ = root;
    // Files of another project can have the same names. Numbers stay taken, as the GPU has copies, but nothing finds
    // them any more, and pictures shrink to a point to free their memory.
    const auto builtin = [](const std::string& name) { return name.rfind("builtin:", 0) == 0; };
    for (const auto& [name, id] : textureIds_) {
        if (builtin(name)) continue;
        TextureAsset& t = textures_[static_cast<std::size_t>(id)];
        t = TextureAsset{};
        t.name = "builtin:gone";
        t.version = ++textureVersion_;
        t.data = {255, 255, 255, 255};
        changedTextures_.push_back(id);
    }
    for (const auto& [name, id] : materialIds_) {
        if (builtin(name)) continue;
        materials_[static_cast<std::size_t>(id)] = MaterialAsset{};
        materials_[static_cast<std::size_t>(id)].name = "builtin:gone";
    }
    for (const auto& [name, id] : meshIds_) {
        if (!builtin(name)) replaceMesh(id, MeshAsset{});
    }
    for (auto* ids : {&textureIds_, &materialIds_, &meshIds_}) std::erase_if(*ids, [&](const auto& item) { return !builtin(item.first); });
    models_.clear();
    modelFiles_.clear();
    modelBlobs_.clear();
    rigs_.clear();
    graphs_.clear();
    terrains_.clear();
    shapes_.clear();
    ++shapeVersion;
}

const std::vector<const char*>& AssetLibrary::builtinMeshes() {
    static const std::vector<const char*> names{"builtin:cube",     "builtin:sphere", "builtin:capsule", "builtin:cylinder",
                                                "builtin:cone",     "builtin:plane",  "builtin:torus",   "builtin:rock",
                                                "builtin:trunk",    "builtin:crown",  "builtin:pine"};
    return names;
}

const std::vector<const char*>& AssetLibrary::builtinTextures() {
    static const std::vector<const char*> names{"builtin:white", "builtin:checker", "builtin:grid",          "builtin:noise",
                                                "builtin:flat",  "builtin:bumps",   "builtin:bricks",        "builtin:bricks_normal",
                                                "builtin:splat", "builtin:hole",    "builtin:scorch"};
    return names;
}

namespace {

// The place on a triangle that is nearest to p, as the shares of its corners.
Vec3 nearestShares(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c) {
    const Vec3 ab = b - a, ac = c - a, ap = p - a;
    const float d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0 && d2 <= 0) return {1, 0, 0};
    const Vec3 bp = p - b;
    const float d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3) return {0, 1, 0};
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) return {1 - d1 / (d1 - d3), d1 / (d1 - d3), 0};
    const Vec3 cp = p - c;
    const float d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6) return {0, 0, 1};
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) return {1 - d2 / (d2 - d6), 0, d2 / (d2 - d6)};
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0) {
        const float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return {0, 1 - w, w};
    }
    const float sum = va + vb + vc;
    return sum > 0 ? Vec3{va / sum, vb / sum, vc / sum} : Vec3{1, 0, 0};
}

// How far a simplified skin strays from the full one when joints turn by about one radian. Where the two do not agree
// on the joints, a place is off by that share of its way around the joint.
float bendError(const MeshAsset& mesh, const unsigned int* lod, std::size_t count, const std::vector<Vec3>& pivots) {
    std::vector<Vec4> spheres(count / 3);
    const auto at = [&](std::size_t i) -> const Vec3& { return mesh.vertices[lod[i]].position; };
    for (std::size_t t = 0; t < spheres.size(); ++t) {
        const Vec3 m = (at(t * 3) + at(t * 3 + 1) + at(t * 3 + 2)) * (1.0f / 3);
        spheres[t] = {m.x, m.y, m.z, std::max({length(at(t * 3) - m), length(at(t * 3 + 1) - m), length(at(t * 3 + 2) - m)})};
    }
    float worst = 0;
    // An odd step, so that regular meshes are not only looked at in one column.
    const std::size_t step = std::max<std::size_t>(mesh.vertices.size() / 500, 1) | 1;
    for (std::size_t i = 0; i < mesh.vertices.size(); i += step) {
        const Vec3 p = mesh.vertices[i].position;
        float best = 1e30f;
        std::size_t nearest = 0;
        Vec3 shares{1, 0, 0};
        for (std::size_t t = 0; t < spheres.size(); ++t) {
            const float away = std::max(length(p - Vec3{spheres[t].x, spheres[t].y, spheres[t].z}) - spheres[t].w, 0.0f);
            if (away * away >= best) continue;
            const Vec3 s = nearestShares(p, at(t * 3), at(t * 3 + 1), at(t * 3 + 2));
            const float d = lengthSquared(at(t * 3) * s.x + at(t * 3 + 1) * s.y + at(t * 3 + 2) * s.z - p);
            if (d >= best) continue;
            best = d;
            nearest = t;
            shares = s;
        }
        std::array<std::pair<std::size_t, float>, 16> mix{};
        std::size_t used = 0;
        const auto add = [&](const SkinVertex& s, float share) {
            for (int k = 0; k < 4; ++k) {
                if (s.weights[k] == 0) continue;
                std::size_t n = 0;
                while (n < used && mix[n].first != s.joints[k]) ++n;
                if (n == used) mix[used++] = {s.joints[k], 0.0f};
                mix[n].second += share * static_cast<float>(s.weights[k]) / 255.0f;
            }
        };
        add(mesh.skin[i], 1);
        add(mesh.skin[lod[nearest * 3]], -shares.x);
        add(mesh.skin[lod[nearest * 3 + 1]], -shares.y);
        add(mesh.skin[lod[nearest * 3 + 2]], -shares.z);
        float wrong = 0;
        float lever = 1e30f;
        for (std::size_t n = 0; n < used; ++n) {
            wrong += std::fabs(mix[n].second) * 0.5f;
            if (std::fabs(mix[n].second) > 0.01f && mix[n].first < pivots.size()) lever = std::min(lever, length(p - pivots[mix[n].first]));
        }
        if (lever < 1e29f) worst = std::max(worst, wrong * lever);
    }
    return worst;
}

}  // namespace

ShapeDelta ShapeDelta::of(const Vec3& position, const Vec3& normal) {
    const auto bits = [](float v) { return static_cast<std::uint32_t>(std::lround(std::clamp(v, -2.0f, 2.0f) * 255.5f)) & 0x3FFu; };
    return {position, bits(normal.x) | bits(normal.y) << 10 | bits(normal.z) << 20};
}

ShapeKeys AssetLibrary::shapeKeys(Scene& scene, Entity e) {
    ShapeKeys out;
    std::vector<Entity> places{e};
    const std::vector<Entity>& parts = scene.transform(e).children;
    places.insert(places.end(), parts.begin(), parts.end());
    for (const Entity p : places) {
        const MeshRenderer* r = scene.get<MeshRenderer>(p);
        if (r == nullptr) continue;
        const MeshShapes& s = meshes_[static_cast<std::size_t>(mesh(r->mesh))].shapes;
        for (std::size_t i = 0; i < s.names.size(); ++i) {
            const auto same = [&](const auto& v) { return v.first == s.names[i]; };
            if (std::none_of(out.values.begin(), out.values.end(), same)) out.values.emplace_back(s.names[i], s.rest[i]);
        }
    }
    std::sort(out.values.begin(), out.values.end());
    return out;
}

MeshAsset AssetLibrary::buildMesh(std::string name, std::vector<SourceVertex> source, std::vector<std::uint32_t> indices, const std::vector<Vec3>* pivots, const std::vector<ShapeDelta>& shapes, bool detail) {
    const bool skinned = pivots != nullptr;
    MeshAsset mesh;
    mesh.name = std::move(name);
    if (source.empty() || indices.size() < 3) return mesh;

    std::vector<PackedVertex> packed;
    packed.reserve(source.size());
    for (const SourceVertex& v : source) packed.push_back(pack(v));

    // Weld, then order for the vertex cache and for fetch locality.
    std::vector<unsigned int> remap(packed.size());
    std::vector<SkinVertex> skin;
    if (skinned) {
        for (const SourceVertex& v : source) {
            SkinVertex s{};
            const float sum = std::max(v.weights[0] + v.weights[1] + v.weights[2] + v.weights[3], 1e-6f);
            int total = 0;
            int heaviest = 0;
            for (int i = 0; i < 4; ++i) {
                s.joints[i] = v.joints[i];
                s.weights[i] = static_cast<std::uint8_t>(std::lround(std::clamp(v.weights[i] / sum, 0.0f, 1.0f) * 255.0f));
                total += s.weights[i];
                if (s.weights[i] > s.weights[heaviest]) heaviest = i;
            }
            // Rounding must not make the weights add up to anything but one, or vertices shrink towards the origin.
            s.weights[heaviest] = static_cast<std::uint8_t>(s.weights[heaviest] + 255 - total);
            skin.push_back(s);
        }
    }
    // Vertices that a shape key pulls apart are not the same, wherever they are now.
    const std::size_t shapeCount = shapes.size() / source.size();
    std::vector<std::uint64_t> moves(shapeCount > 0 ? source.size() : 0);
    for (std::size_t k = 0; k < shapeCount; ++k) {
        for (std::size_t i = 0; i < source.size(); ++i) moves[i] = ImportCache::hash(&shapes[k * source.size() + i], sizeof(ShapeDelta), moves[i]);
    }
    std::vector<meshopt_Stream> streams{{packed.data(), sizeof(PackedVertex), sizeof(PackedVertex)}};
    if (skinned) streams.push_back({skin.data(), sizeof(SkinVertex), sizeof(SkinVertex)});
    if (shapeCount > 0) streams.push_back({moves.data(), sizeof(std::uint64_t), sizeof(std::uint64_t)});
    std::size_t unique = meshopt_generateVertexRemapMulti(remap.data(), indices.data(), indices.size(), packed.size(), streams.data(), streams.size());
    meshopt_remapIndexBuffer(indices.data(), indices.data(), indices.size(), remap.data());
    meshopt_optimizeVertexCache(indices.data(), indices.data(), indices.size(), unique);
    std::vector<unsigned int> fetch(unique);
    unique = meshopt_optimizeVertexFetchRemap(fetch.data(), indices.data(), indices.size(), unique);
    for (unsigned int& r : remap) r = r == ~0u ? ~0u : fetch[r];
    meshopt_remapIndexBuffer(indices.data(), indices.data(), indices.size(), fetch.data());
    mesh.vertices.resize(unique);
    meshopt_remapVertexBuffer(mesh.vertices.data(), packed.data(), packed.size(), sizeof(PackedVertex), remap.data());
    if (skinned) {
        mesh.skin.resize(unique);
        meshopt_remapVertexBuffer(mesh.skin.data(), skin.data(), skin.size(), sizeof(SkinVertex), remap.data());
    }
    mesh.shapes.deltas.resize(shapeCount * unique);
    for (std::size_t k = 0; k < shapeCount; ++k) meshopt_remapVertexBuffer(&mesh.shapes.deltas[k * unique], &shapes[k * source.size()], source.size(), sizeof(ShapeDelta), remap.data());

    mesh.lods.push_back(MeshLod{0, static_cast<std::uint32_t>(indices.size()), 0.0f});
    mesh.indices = indices;
    const float* positions = &mesh.vertices[0].position.x;
    const float scale = meshopt_simplifyScale(positions, unique, sizeof(PackedVertex));
    std::vector<unsigned int> lod(indices.size());
    float error = 0;
    // A straight arm can lose the rings at its elbow without looking any different, until it bends. So the weights
    // count as part of the shape. Each joint gets a direction of its own in a small space, and a vertex is the mix.
    // The same goes for what shape keys move.
    constexpr std::size_t kSkinSpace = 8;
    const std::size_t space = (skinned ? kSkinSpace : 0) + (shapeCount > 0 ? 3 : 0);
    std::vector<float> bends(unique * space);
    std::vector<float> bendWeights(space, 0.3f);
    if (shapeCount > 0) {
        std::fill(bendWeights.end() - 3, bendWeights.end(), 1.0f);
        for (std::size_t k = 0; k < shapeCount; ++k) {
            // Each on its own axis mix, so that two keys do not cancel out.
            const float turn = static_cast<float>(k) * 2.4f;
            for (std::size_t i = 0; i < unique; ++i) {
                const Vec3 d = mesh.shapes.deltas[k * unique + i].position * (1.0f / std::max(scale, 1e-9f));
                float* to = &bends[i * space + space - 3];
                to[0] += d.x * calc::cos(turn) - d.y * calc::sin(turn);
                to[1] += d.x * calc::sin(turn) + d.y * calc::cos(turn);
                to[2] += k % 2 == 0 ? d.z : -d.z;
            }
        }
    }
    if (skinned) {
        for (std::size_t i = 0; i < unique; ++i) {
            for (int k = 0; k < 4; ++k) {
                std::uint32_t r = (mesh.skin[i].joints[k] + 1u) * 2654435769u;
                for (std::size_t d = 0; d < kSkinSpace; ++d) {
                    r ^= r << 13;
                    r ^= r >> 17;
                    r ^= r << 5;
                    bends[i * space + d] += static_cast<float>(mesh.skin[i].weights[k]) / 255.0f * ((r & 0x8000u) != 0 ? 0.35f : -0.35f);
                }
            }
        }
    }
    while (detail && mesh.lods.size() < kMaxLods && mesh.lods.back().indexCount > 96) {
        const std::size_t target = mesh.lods.back().indexCount * 45 / 100 / 3 * 3;
        float stepError = 0;
        const std::size_t count = space > 0 ? meshopt_simplifyWithAttributes(lod.data(), indices.data(), indices.size(), positions, unique, sizeof(PackedVertex), bends.data(), space * sizeof(float),
                                                                           bendWeights.data(), space, nullptr, target, 0.25f, 0, &stepError)
                                          : meshopt_simplify(lod.data(), indices.data(), indices.size(), positions, unique, sizeof(PackedVertex), target, 0.25f, 0, &stepError);
        if (count < 12 || count * 100 > static_cast<std::size_t>(mesh.lods.back().indexCount) * 85) break;
        meshopt_optimizeVertexCache(lod.data(), lod.data(), count, unique);
        error = std::max(error, stepError * scale);
        if (skinned) error = std::max(error, bendError(mesh, lod.data(), count, *pivots));
        mesh.lods.push_back(MeshLod{static_cast<std::uint32_t>(mesh.indices.size()), static_cast<std::uint32_t>(count), error});
        mesh.indices.insert(mesh.indices.end(), lod.begin(), lod.begin() + static_cast<std::ptrdiff_t>(count));
    }

    mesh.boundsMin = mesh.boundsMax = mesh.vertices[0].position;
    for (const PackedVertex& v : mesh.vertices) {
        mesh.boundsMin = minVec(mesh.boundsMin, v.position);
        mesh.boundsMax = maxVec(mesh.boundsMax, v.position);
    }
    mesh.center = (mesh.boundsMin + mesh.boundsMax) * 0.5f;
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        float reach = length(mesh.vertices[i].position - mesh.center);
        for (std::size_t k = 0; k < shapeCount; ++k) reach += length(mesh.shapes.deltas[k * unique + i].position);
        mesh.radius = std::max(mesh.radius, reach);
    }
    return mesh;
}

bool AssetLibrary::rayMesh(const MeshAsset& mesh, const Vec3& o, const Vec3& d, float& distance, Vec3* normal) {
    bool hit = false;
    if (mesh.lods.empty()) return false;
    for (std::uint32_t i = 0; i < mesh.lods[0].indexCount; i += 3) {
        const Vec3& a = mesh.vertices[mesh.indices[i]].position;
        const Vec3 e1 = mesh.vertices[mesh.indices[i + 1]].position - a;
        const Vec3 e2 = mesh.vertices[mesh.indices[i + 2]].position - a;
        const Vec3 p = cross(d, e2);
        const float det = dot(e1, p);
        if (std::fabs(det) < 1e-12f) continue;
        const Vec3 s = o - a;
        const float u = dot(s, p) / det;
        const Vec3 q = cross(s, e1);
        const float v = dot(d, q) / det;
        const float t = dot(e2, q) / det;
        if (u >= 0 && v >= 0 && u + v <= 1 && t > 0 && t < distance) {
            distance = t;
            hit = true;
            if (normal != nullptr) *normal = cross(e1, e2);
        }
    }
    return hit;
}

// Decides how sharp textures have to be. Where they are stretched most they are needed at their finest, except for
// the odd bad triangle: a tenth of the surface may be worse.
float measureUv(const MeshAsset& m) {
    if (m.lods.empty() || m.indices.empty()) return 0;  // Terrain shares its indices, and is textured by the meter.
    std::vector<std::pair<float, float>> parts;  // Density and area.
    const std::size_t triangles = m.lods[0].indexCount / 3;
    const std::size_t step = std::max<std::size_t>(triangles / 4096, 1);
    float total = 0;
    for (std::size_t i = 0; i < triangles; i += step) {
        const PackedVertex* v[3];
        Vec2 uv[3];
        for (std::size_t k = 0; k < 3; ++k) {
            v[k] = &m.vertices[m.indices[m.lods[0].firstIndex + i * 3 + k]];
            uv[k] = Vec2{meshopt_dequantizeHalf(v[k]->uv[0]), meshopt_dequantizeHalf(v[k]->uv[1])};
        }
        const float area = length(cross(v[1]->position - v[0]->position, v[2]->position - v[0]->position));
        const float in = std::fabs((uv[1].x - uv[0].x) * (uv[2].y - uv[0].y) - (uv[2].x - uv[0].x) * (uv[1].y - uv[0].y));
        if (area <= 1e-12f || in <= 1e-12f) continue;
        parts.emplace_back(std::sqrt(in / area), area);
        total += area;
    }
    std::sort(parts.begin(), parts.end());
    float sum = 0;
    for (const auto& [density, area] : parts) {
        sum += area;
        if (sum >= total * 0.1f) return density;
    }
    return 0;
}

void AssetLibrary::keepMesh(const std::string& name, std::vector<SourceVertex> vertices, std::vector<std::uint32_t> indices) {
    if (meshIds_.count(name) == 0) addMesh(buildMesh(name, std::move(vertices), std::move(indices)));
}

int AssetLibrary::addMesh(MeshAsset&& m) {
    if (m.uvDensity == 0) m.uvDensity = measureUv(m);
    const int id = static_cast<int>(meshes_.size());
    meshIds_[m.name] = id;
    meshes_.push_back(std::move(m));
    return id;
}

void AssetLibrary::replaceMesh(int id, MeshAsset m) {
    if (id <= 0 || static_cast<std::size_t>(id) >= meshes_.size()) return;
    if (m.uvDensity == 0) m.uvDensity = measureUv(m);
    meshes_[static_cast<std::size_t>(id)] = std::move(m);
    meshEdited(id);
}

void AssetLibrary::meshEdited(int id) {
    if (const auto it = collision_.find(id); it != collision_.end()) {
        oldCollision_.push_back(std::move(it->second));
        collision_.erase(it);
    }
    if (std::find(changedMeshes_.begin(), changedMeshes_.end(), id) == changedMeshes_.end()) changedMeshes_.push_back(id);
    ++meshVersion;
}

int AssetLibrary::putMesh(MeshAsset&& m) {
    const auto it = meshIds_.find(m.name);
    if (it == meshIds_.end() || it->second == 0) return addMesh(std::move(m));
    const int id = it->second;
    replaceMesh(id, std::move(m));
    return id;
}

int AssetLibrary::putMaterial(MaterialAsset&& m) {
    const auto it = materialIds_.find(m.name);
    if (it == materialIds_.end() || it->second == 0) return addMaterial(std::move(m));
    materials_[static_cast<std::size_t>(it->second)] = std::move(m);
    ++materialVersion;
    return it->second;
}

int AssetLibrary::addMaterial(MaterialAsset&& m) {
    const int id = static_cast<int>(materials_.size());
    materialIds_[m.name] = id;
    materials_.push_back(std::move(m));
    ++materialVersion;
    return id;
}

int AssetLibrary::addTexture(TextureAsset&& t) {
    const int id = static_cast<int>(textures_.size());
    textureIds_[t.name + (t.srgb ? "|s" : "|l")] = id;
    textures_.push_back(std::move(t));
    return id;
}

PackedVertex AssetLibrary::pack(const SourceVertex& v) { return orange::pack(v); }

bool AssetLibrary::loadTerrainFile(TerrainAsset& t, const std::filesystem::path& from) {
    t.modified = modifiedTime(resolve(t.name));
    if (!t.read(from.empty() ? resolve(t.name) : from)) {
        ORANGE_ERROR("Cannot load terrain %s", t.name.c_str());
        return false;
    }
    const std::size_t count = static_cast<std::size_t>(t.chunkSide() * t.chunkSide());
    for (std::size_t i = t.meshes.size(); i < count; ++i) {
        MeshAsset m;
        m.name = t.name + "#" + std::to_string(i);
        t.buildChunk(static_cast<int>(i), m);
        if (i > 0) m.indicesOf = t.meshes[0];
        t.meshes.push_back(addMesh(std::move(m)));
    }
    t.meshes.resize(count);
    if (t.weightTexture == 0) {
        TextureAsset w;
        w.name = t.name + "#weights";
        w.srgb = false;
        w.width = w.height = static_cast<std::uint32_t>(t.side());
        w.data.assign(static_cast<std::size_t>(t.side()) * static_cast<std::size_t>(t.side()) * 4, 0);
        t.weightTexture = addTexture(std::move(w));
    }
    if (t.collision == nullptr) t.collision = std::make_unique<CollisionMesh>(&t);
    terrainChanged(t, {0, 0, t.cells, t.cells}, true, true);
    return true;
}

TerrainAsset* AssetLibrary::terrain(const std::string& name) {
    if (name.empty()) return nullptr;
    std::unique_ptr<TerrainAsset>& t = terrains_[name];
    if (t == nullptr) {
        t = std::make_unique<TerrainAsset>();
        t->name = name;
        loadTerrainFile(*t);
    }
    return t->cells > 0 ? t.get() : nullptr;
}

void AssetLibrary::terrainChanged(TerrainAsset& t, const TerrainRect& r, bool heights, bool weights) {
    if (r.empty()) return;
    ++t.version;
    if (heights) {
        t.updateBlocks(r.x0, r.z0, r.x1, r.z1);
        const int side = t.chunkSide();
        const auto chunkOf = [&](int point) { return std::clamp(point / TerrainAsset::kChunk, 0, side - 1); };
        // Normals look one point further, and chunks share their borders.
        for (int z = chunkOf(r.z0 - 2); z <= chunkOf(r.z1 + 1); ++z) {
            for (int x = chunkOf(r.x0 - 2); x <= chunkOf(r.x1 + 1); ++x) {
                const int id = t.meshes[static_cast<std::size_t>(z * side + x)];
                t.buildChunk(z * side + x, meshes_[static_cast<std::size_t>(id)]);
                if (std::find(changedMeshes_.begin(), changedMeshes_.end(), id) == changedMeshes_.end()) changedMeshes_.push_back(id);
            }
        }
        ++meshVersion;
    }
    if (weights) {
        TextureAsset& w = textures_[static_cast<std::size_t>(t.weightTexture)];
        w.width = w.height = static_cast<std::uint32_t>(t.side());
        w.data.resize(t.weights.size() * 4);
        std::memcpy(w.data.data(), t.weights.data(), w.data.size());
        if (std::find(changedTextures_.begin(), changedTextures_.end(), t.weightTexture) == changedTextures_.end()) changedTextures_.push_back(t.weightTexture);
    }
}

bool AssetLibrary::saveTerrain(const std::string& name) {
    TerrainAsset* t = terrain(name);
    if (t == nullptr || !t->write(resolve(name))) return false;
    t->modified = modifiedTime(resolve(name));
    return true;
}

void AssetLibrary::reloadTerrain(const std::string& name) {
    if (const auto it = terrains_.find(name); it != terrains_.end()) loadTerrainFile(*it->second);
}

bool AssetLibrary::restoreTerrain(const std::string& name, const std::filesystem::path& from) {
    std::error_code ec;
    if (!std::filesystem::exists(from, ec)) return false;
    std::unique_ptr<TerrainAsset>& t = terrains_[name];
    if (t == nullptr) {
        t = std::make_unique<TerrainAsset>();
        t->name = name;
    }
    return loadTerrainFile(*t, from);
}

bool AssetLibrary::isShape(const std::string& name) { return name.ends_with(".shape"); }

ShapeAsset* AssetLibrary::shape(const std::string& name) {
    if (const auto it = shapes_.find(name); it != shapes_.end()) return it->second.get();
    std::error_code ec;
    if (!isShape(name) || !fs::is_regular_file(resolve(name), ec)) return nullptr;
    auto s = std::make_unique<ShapeAsset>();
    s->name = name;
    s->modified = modifiedTime(resolve(name));
    if (!s->read(resolve(name))) {
        ORANGE_ERROR("Cannot read the shape %s", name.c_str());
        return (shapes_[name] = nullptr).get();
    }
    ShapeAsset& kept = *(shapes_[name] = std::move(s));
    shapeChanged(kept);
    return &kept;
}

// How far a shape can get with its bones, in clips and out of them.
std::vector<Vec3> AssetLibrary::reachOf(const ShapeAsset& s, const Rig& rig) {
    std::vector<Vec3> out = jointReach(rig);
    std::vector<float> far(s.bones.bones.size(), 0);  // From the first bone of each chain, with all of it stretched.
    for (std::size_t i = 0; i < far.size(); ++i) {
        const ShapeBones::Bone& b = s.bones.bones[i];
        int top = static_cast<int>(i);
        while (s.bones.bones[static_cast<std::size_t>(top)].parent >= 0) top = s.bones.bones[static_cast<std::size_t>(top)].parent;
        if (b.parent >= 0) far[i] = far[static_cast<std::size_t>(b.parent)] + length(b.from - s.bones.bones[static_cast<std::size_t>(b.parent)].from);
        const Vec3& c = s.bones.bones[static_cast<std::size_t>(top)].from;
        for (const Vec3& d : {Vec3{1, 0, 0}, Vec3{0, 1, 0}, Vec3{0, 0, 1}}) {
            out.push_back(c + d * far[i]);
            out.push_back(c - d * far[i]);
        }
    }
    return out;
}

const Rig* AssetLibrary::bonesOf(ShapeAsset& s) {
    std::unique_ptr<Rig>& rig = rigs_[s.name];
    if (s.bones.empty()) {
        if (rig != nullptr && !rig->nodes.empty()) {
            const std::uint64_t version = rig->version + 1;
            *rig = Rig{};  // Others remember it by address.
            rig->version = version;
        }
        s.rigged = {};
        return nullptr;
    }
    if (rig == nullptr) rig = std::make_unique<Rig>();
    if (rig->nodes.empty() || !s.rigged.sameAs(s.bones)) {
        rig->name = s.name;
        s.bones.fill(*rig);
        ++rig->version;
        s.rigged = s.bones;
    }
    return rig.get();
}

void AssetLibrary::clipsChanged(ShapeAsset& s) {
    const Rig* rig = bonesOf(s);
    if (rig == nullptr) return;
    const std::vector<Vec3> reach = reachOf(s, *rig);
    for (int k = 0; k < s.built; ++k) {
        const auto it = meshIds_.find(k == 0 ? s.name : s.name + "#" + std::to_string(k));
        if (it == meshIds_.end()) continue;
        MeshAsset& m = meshes_[static_cast<std::size_t>(it->second)];
        if (!m.skin.empty()) fitSkinnedBounds(m, *rig, reach);
    }
    ++meshVersion;
}

void AssetLibrary::shapeChanged(ShapeAsset& s, bool detail) {
    const int count = s.mesh.slots();
    const Rig* rig = bonesOf(s);
    std::vector<Vec3> reach, pivots;
    if (rig != nullptr) {
        reach = reachOf(s, *rig);
        for (const ShapeBones::Bone& b : s.bones.bones) pivots.push_back(b.from);
    }
    for (int k = 0; k < std::max(count, s.built); ++k) {
        const std::string name = k == 0 ? s.name : s.name + "#" + std::to_string(k);
        std::vector<SourceVertex> vertices;
        std::vector<std::uint32_t> indices;
        if (k < count) s.mesh.build(k, vertices, indices);
        MeshAsset m = buildMesh(name, std::move(vertices), std::move(indices), rig != nullptr ? &pivots : nullptr, {}, detail);
        if (rig != nullptr && !m.vertices.empty()) fitSkinnedBounds(m, *rig, reach);
        m.name = name;
        putMesh(std::move(m));
    }
    ++meshVersion;
    s.built = std::max(count, s.built);
    ++s.revision;
    ++shapeVersion;
}

void AssetLibrary::showSculpture(ShapeAsset& s, Sculptor& sculptor) {
    std::vector<MeshAsset> meshes;
    sculptor.build(s.mesh, meshes);
    for (std::size_t k = 0; k < meshes.size(); ++k) {
        meshes[k].name = k == 0 ? s.name : s.name + "#" + std::to_string(k);
        putMesh(std::move(meshes[k]));
    }
    s.built = std::max(static_cast<int>(meshes.size()), s.built);
}

void AssetLibrary::sculpted(ShapeAsset& s, Sculptor& sculptor) {
    std::vector<int> ids;
    std::vector<MeshAsset*> meshes;
    for (int k = 0; k < s.mesh.slots(); ++k) {
        const auto it = meshIds_.find(k == 0 ? s.name : s.name + "#" + std::to_string(k));
        if (it == meshIds_.end()) return;
        ids.push_back(it->second);
        meshes.push_back(&meshes_[static_cast<std::size_t>(it->second)]);
    }
    const std::vector<bool> changed = sculptor.refresh(s.mesh, meshes);
    for (std::size_t k = 0; k < ids.size(); ++k) {
        if (changed[k]) meshEdited(ids[k]);
    }
}

ShapeAsset* AssetLibrary::putShape(const std::string& name, PolyMesh mesh, std::vector<std::string> materials, ShapeBones bones) {
    std::unique_ptr<ShapeAsset>& s = shapes_[name];
    if (s == nullptr) {
        s = std::make_unique<ShapeAsset>();
        s->name = name;
    }
    s->mesh = std::move(mesh);
    s->materials = std::move(materials);
    s->bones = std::move(bones);
    s->unsaved = true;
    shapeChanged(*s);
    return s.get();
}

bool AssetLibrary::saveShape(const std::string& name) {
    ShapeAsset* s = shape(name);
    std::error_code ec;
    fs::create_directories(resolve(name).parent_path(), ec);
    if (s == nullptr || !s->write(resolve(name))) return false;
    s->unsaved = false;
    s->modified = modifiedTime(resolve(name));
    return true;
}

void AssetLibrary::reloadShape(const std::string& name) {
    const auto it = shapes_.find(name);
    if (it == shapes_.end() || it->second == nullptr) return;
    it->second->modified = modifiedTime(resolve(name));
    it->second->unsaved = false;
    if (!it->second->read(resolve(name))) it->second->mesh = PolyMesh{}, it->second->bones = {};
    shapeChanged(*it->second);
}

bool AssetLibrary::restoreShape(const std::string& name, const fs::path& from) {
    ShapeAsset s;
    return isShape(name) && s.read(from) && putShape(name, std::move(s.mesh), std::move(s.materials), std::move(s.bones)) != nullptr;
}

void AssetLibrary::renameShapes(const std::function<std::string(const std::string&)>& rename) {
    std::vector<std::string> moved;
    for (auto& [name, s] : shapes_) {
        if (s == nullptr) continue;
        for (std::string& m : s->materials) m = rename(m);
        if (rename(name) != name) moved.push_back(name);
    }
    for (const std::string& name : moved) {
        std::unique_ptr<ShapeAsset> s = std::move(shapes_[name]);
        shapes_.erase(name);
        for (int k = 0; k < s->built; ++k) {
            const auto it = meshIds_.find(k == 0 ? name : name + "#" + std::to_string(k));
            if (it == meshIds_.end()) continue;
            replaceMesh(it->second, MeshAsset{});
            meshIds_.erase(it);
        }
        if (const auto it = rigs_.find(name); it != rigs_.end() && it->second != nullptr) {
            // Somebody may still know it by its address, so it stays, without anything in it.
            const std::uint64_t version = it->second->version + 1;
            *it->second = Rig{};
            it->second->version = version;
        }
        s->name = rename(name);
        s->built = 0;
        s->modified = modifiedTime(resolve(s->name));
        ShapeAsset& kept = *(shapes_[s->name] = std::move(s));
        shapeChanged(kept);
    }
    ++shapeVersion;
}

int AssetLibrary::setMaterial(MaterialAsset m) {
    const auto it = materialIds_.find(m.name);
    if (it == materialIds_.end()) return addMaterial(std::move(m));
    MaterialAsset& old = materials_[static_cast<std::size_t>(it->second)];
    const Vec4& a = old.baseColor;
    const Vec4& b = m.baseColor;
    const bool same = old.terrain == m.terrain && old.weights == m.weights && std::equal(old.layers, old.layers + 4, m.layers) && a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
    if (same) return it->second;
    old = std::move(m);
    ++materialVersion;
    return it->second;
}

int AssetLibrary::mesh(const std::string& name) {
    if (const auto it = meshIds_.find(name); it != meshIds_.end()) return it->second;
    if (const std::size_t end = name.find(".terrain#"); end != std::string::npos) {
        terrain(name.substr(0, end + 8));
        if (const auto it = meshIds_.find(name); it != meshIds_.end()) return it->second;
    }
    if (const std::size_t end = name.find(".shape"); end != std::string::npos && isShape(name.substr(0, end + 6)) && (name.size() == end + 6 || name[end + 6] == '#')) {
        shape(name.substr(0, end + 6));
        if (const auto it = meshIds_.find(name); it != meshIds_.end()) return it->second;
        ORANGE_ERROR("Shape not found: %s", name.c_str());
        return meshIds_[name] = 0;
    }
    if (MeshAsset plant; generateFoliage(name, plant)) return addMesh(std::move(plant));
    std::vector<SourceVertex> v;
    std::vector<std::uint32_t> idx;
    if (generatePrimitive(name, v, idx)) return addMesh(buildMesh(name, std::move(v), std::move(idx)));
    const std::string file = name.substr(0, name.find('#'));
    if (!isBuiltin(name) && !file.empty() && models_.count(file) == 0) {
        loadModelFile(file);
        if (const auto it = meshIds_.find(name); it != meshIds_.end()) return it->second;
    }
    ORANGE_ERROR("Mesh not found: %s", name.c_str());
    meshIds_[name] = 0;
    return 0;
}

int AssetLibrary::texture(const std::string& name, bool srgb, bool normal) {
    // Normal maps are compressed in their own way. Files that are compressed already say what they are.
    const std::string key = name + (srgb ? "|s" : (normal && !isBuiltin(name) && extensionOf(name) != ".ogt" ? "|n" : "|l"));
    if (const auto it = textureIds_.find(key); it != textureIds_.end()) return it->second;
    TextureAsset t;
    t.name = name;
    t.srgb = srgb;
    if (generateTexture(name, t)) return addTexture(std::move(t));
    if (extensionOf(name) == ".ogt") {
        if (loadTextureFile(t)) return addTexture(std::move(t));
    } else {
        std::error_code ec;
        const fs::path file = resolve(name.substr(0, name.find("#image")));
        if (!name.empty() && fs::is_regular_file(file, ec)) {
            t.modified = name.find('#') == std::string::npos ? modifiedTime(file) : fs::file_time_type{};
            t.pending = true;
            const int id = static_cast<int>(textures_.size());
            textureIds_[key] = id;
            textures_.push_back(std::move(t));
            importTexture(id, key.substr(key.size() - 1));
            return id;
        }
    }
    ORANGE_ERROR("Texture not found: %s", name.c_str());
    textureIds_[key] = 0;
    return 0;
}

int AssetLibrary::thumbnail(const std::string& name) {
    if (isBuiltin(name)) return texture(name, true);
    if (const auto it = textureIds_.find(name + "|t"); it != textureIds_.end()) return it->second;
    TextureAsset t;
    t.name = name;
    t.pending = true;
    const int id = static_cast<int>(textures_.size());
    textureIds_[name + "|t"] = id;
    textures_.push_back(std::move(t));
    importTexture(id, "t");
    return id;
}

bool TextureFile::read(std::uint32_t firstMip, std::uint32_t count, void* out) const {
    std::ifstream in(path, std::ios::binary);
    in.seekg(static_cast<std::streamoff>(sizeof(OgtHeader) + mipOffset(header, firstMip)));
    return static_cast<bool>(in.read(static_cast<char*>(out), static_cast<std::streamsize>(bytes(firstMip, count))));
}

namespace {

constexpr std::uint32_t kImportVersion = 1;  // Raise it when the same input gives another result.
constexpr std::uint32_t kTail = 64;          // Mips up to this size are always loaded.
constexpr std::uint32_t kThumbnail = 160;

// Opens an .ogt file and reads its small mips.
bool openTexture(const fs::path& path, TextureAsset& t) {
    if (path.empty()) return false;
    auto file = std::make_shared<TextureFile>();
    file->path = path;
    std::ifstream in(path, std::ios::binary);
    OgtHeader& h = file->header;
    if (!in.read(reinterpret_cast<char*>(&h), sizeof h) || !validHeader(h)) return false;
    std::error_code ec;
    if (fs::file_size(path, ec) < sizeof h + mipOffset(h, h.mipCount)) return false;
    std::uint32_t top = 0;
    while (top + 1 < h.mipCount && std::max(h.width, h.height) >> top > kTail) ++top;
    t.width = h.width;
    t.height = h.height;
    t.mips = h.mipCount;
    t.blockFormat = h.format;
    t.top = top;
    t.pending = false;
    if (!file->read(top, h.mipCount - top, t.data)) return false;
    t.file = top > 0 ? file : nullptr;
    return true;
}

bool readFile(const fs::path& path, std::vector<std::uint8_t>& out) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    out.resize(static_cast<std::size_t>(in.tellg()));
    in.seekg(0);
    return static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size())));
}

// The bytes of a picture file, or of a picture inside a model.
bool readPicture(const fs::path& path, int inside, std::vector<std::uint8_t>& out) {
    if (inside < 0) return readFile(path, out);
    cgltf_options options{};
    cgltf_data* raw = nullptr;
    const std::string native = path.string();
    if (cgltf_parse_file(&options, native.c_str(), &raw) != cgltf_result_success) return false;
    const std::unique_ptr<cgltf_data, void (*)(cgltf_data*)> data(raw, cgltf_free);
    if (cgltf_load_buffers(&options, raw, native.c_str()) != cgltf_result_success || cgltf_validate(raw) != cgltf_result_success) return false;
    if (static_cast<std::size_t>(inside) >= raw->images_count || raw->images[inside].buffer_view == nullptr) return false;
    const cgltf_buffer_view* view = raw->images[inside].buffer_view;
    const std::uint8_t* bytes = cgltf_buffer_view_data(view);
    if (bytes == nullptr) return false;
    out.assign(bytes, bytes + view->size);
    return true;
}

}  // namespace

bool AssetLibrary::picture(const std::string& name, std::vector<std::uint8_t>& bytes) const {
    if (isBuiltin(name)) return false;
    const std::size_t mark = name.find("#image");
    if (mark != std::string::npos) return readPicture(resolve(name.substr(0, mark)), std::atoi(name.c_str() + mark + 6), bytes);
    return readFile(resolve(name), bytes);
}

// Where jobs leave what they loaded. It outlives the library if a job is still busy.
struct AssetLibrary::Inbox {
    struct Item {
        int id = 0;
        std::uint64_t version = 0;
        TextureAsset asset;
        bool failed = false;
    };
    std::mutex mutex;
    std::condition_variable arrived;
    std::vector<Item> items;
    int working = 0;
};

void AssetLibrary::importTexture(int id, const std::string& use) {
    TextureAsset& t = textures_[static_cast<std::size_t>(id)];
    t.version = ++textureVersion_;
    const std::size_t mark = t.name.find("#image");
    const int inside = mark == std::string::npos ? -1 : std::atoi(t.name.c_str() + mark + 6);
    const fs::path file = resolve(t.name.substr(0, mark));
    const bool small = use == "t";
    const std::string how = use + (compress ? "c" : "r") + (inside < 0 ? std::string() : std::to_string(inside));

    // The usual case: imported before. Reading a few kilobytes needs no thread.
    TextureAsset ready = t;
    const auto known = ImportCache::known(file, how);
    if (openTexture(ImportCache::shipped(root_, t.name + "|" + use, ".ogt"), ready) || (known && openTexture(ImportCache::place(*known, ".ogt"), ready))) {
        const bool changed = !t.pending;
        t = std::move(ready);
        if (known) ImportCache::use(ImportCache::place(*known, ".ogt"));
        if (changed) changedTextures_.push_back(id);
        return;
    }

    if (inbox_ == nullptr) inbox_ = std::make_shared<Inbox>();
    {
        const std::lock_guard lock(inbox_->mutex);
        ++inbox_->working;
    }
    TextureAsset frame;  // Everything but the picture.
    frame.name = t.name;
    frame.srgb = t.srgb;
    frame.modified = t.modified;
    frame.version = t.version;
    const TextureKind kind = use == "n" ? TextureKind::Normal : (use == "l" ? TextureKind::Linear : TextureKind::Color);
    Jobs::run([inbox = inbox_, frame, id, file, inside, small, how, kind, pack = compress] {
        const auto deliver = [&](TextureAsset&& a, bool failed, bool last) {
            {
                const std::lock_guard lock(inbox->mutex);
                inbox->items.push_back({id, frame.version, std::move(a), failed});
                if (last) --inbox->working;
            }
            inbox->arrived.notify_all();
        };
        std::vector<std::uint8_t> bytes;
        if (!readPicture(file, inside, bytes)) {
            deliver(TextureAsset(frame), true, true);
            return;
        }
        const std::uint64_t key = ImportCache::hash(bytes.data(), bytes.size(), (static_cast<std::uint64_t>(kImportVersion) << 16 | static_cast<std::uint64_t>(kind) << 8 | (small ? 2u : 0u) | (pack ? 1u : 0u)));
        const fs::path place = ImportCache::place(key, ".ogt");
        TextureAsset done = frame;
        if (openTexture(place, done)) {
            ImportCache::remember(file, how, key);
            ImportCache::use(place);
            deliver(std::move(done), false, true);
            return;
        }
        int w = 0;
        int h = 0;
        int channels = 0;
        const std::unique_ptr<stbi_uc, void (*)(void*)> pixels(stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w, &h, &channels, 4), stbi_image_free);
        if (pixels == nullptr || w > 16384 || h > 16384) {
            deliver(TextureAsset(frame), true, true);
            return;
        }
        const auto width = static_cast<std::uint32_t>(w);
        const auto height = static_cast<std::uint32_t>(h);
        const auto fill = [&](TextureAsset& a, EncodedTexture&& e) {
            a.width = e.header.width;
            a.height = e.header.height;
            a.mips = e.header.mipCount;
            a.blockFormat = e.header.format;
            a.top = 0;
            a.data = std::move(e.data);
        };
        // Something to look at while the real thing is made.
        if (!small && std::max(width, height) > 512) {
            TextureAsset preview = frame;
            fill(preview, shrinkTexture(pixels.get(), width, height, kind, 256));
            deliver(std::move(preview), false, false);
        }
        // Tiny pictures are often drawn texel by texel, where compression shows and saves nothing.
        EncodedTexture e = small ? shrinkTexture(pixels.get(), width, height, kind, kThumbnail)
                                 : encodeTexture(pixels.get(), width, height, kind, 0, pack && std::max(width, height) > 64);
        if (ImportCache::write(place, {std::as_bytes(std::span(&e.header, 1)), std::as_bytes(std::span(e.data))}) && openTexture(place, done)) {
            ImportCache::remember(file, how, key);
        } else {
            fill(done, std::move(e));  // No place to keep it, so it stays in memory.
        }
        deliver(std::move(done), false, true);
    });
}

bool AssetLibrary::collect() {
    if (inbox_ == nullptr) return false;
    std::vector<Inbox::Item> items;
    {
        const std::lock_guard lock(inbox_->mutex);
        items.swap(inbox_->items);
    }
    bool any = false;
    for (Inbox::Item& i : items) {
        TextureAsset& t = textures_[static_cast<std::size_t>(i.id)];
        if (t.version != i.version) continue;  // Changed again since then.
        any = true;
        if (i.failed) {
            ORANGE_ERROR("Cannot read the picture %s", t.name.c_str());
            if (t.pending) {
                for (auto& [key, id] : textureIds_) {
                    if (id == i.id) id = 0;
                }
                t.pending = false;
                t.data = {255, 255, 255, 255};
                changedTextures_.push_back(i.id);
                ++materialVersion;
                ++textureArrivals;
            }
            continue;
        }
        const bool first = t.pending;
        t = std::move(i.asset);
        changedTextures_.push_back(i.id);
        if (first) {  // Materials showed a stand-in.
            ++materialVersion;
            ++textureArrivals;
        }
    }
    return any;
}

int AssetLibrary::loading() const {
    if (inbox_ == nullptr) return 0;
    const std::lock_guard lock(inbox_->mutex);
    return inbox_->working;
}

void AssetLibrary::finish() {
    if (inbox_ == nullptr) return;
    {
        std::unique_lock lock(inbox_->mutex);
        inbox_->arrived.wait(lock, [&] { return inbox_->working == 0; });
    }
    collect();
}

std::uint64_t AssetLibrary::textureBytes(int id) const {
    const TextureAsset& t = textures_[static_cast<std::size_t>(id)];
    if (t.pending) return 0;
    OgtHeader h;
    h.width = t.width;
    h.height = t.height;
    h.format = t.blockFormat;
    std::uint32_t count = 0;
    for (std::uint32_t s = std::max(t.width, t.height); s > 0; s /= 2) ++count;
    return mipOffset(h, t.blockFormat == 0 ? count : t.mips);
}

int AssetLibrary::shipCache(const fs::path& project) {
    finish();
    int count = 0;
    std::error_code ec;
    fs::create_directories(project / "cache", ec);
    for (const auto& [key, id] : textureIds_) {
        const TextureAsset& t = textures_[static_cast<std::size_t>(id)];
        if (id == 0 || t.file == nullptr || key.back() == 't' || extensionOf(t.name) == ".ogt") continue;
        count += fs::copy_file(t.file->path, ImportCache::shipped(project, key, ".ogt"), fs::copy_options::overwrite_existing, ec) ? 1 : 0;
    }
    for (const auto& [name, blob] : modelBlobs_) count += fs::copy_file(blob, ImportCache::shipped(project, name, ".mesh"), fs::copy_options::overwrite_existing, ec) ? 1 : 0;
    return count;
}

const CollisionMesh* AssetLibrary::collision(const std::string& name) {
    const int id = mesh(name);
    ShapeAsset* s = isShape(name) ? shape(name) : nullptr;  // All of it, whatever material is on it.
    if (id < 0 || (s != nullptr ? s->mesh.faces.empty() : meshes_[static_cast<std::size_t>(id)].lods.empty())) return nullptr;
    std::unique_ptr<CollisionMesh>& cached = collision_[id];
    if (cached == nullptr && s != nullptr) {
        std::vector<std::uint32_t> indices;
        for (std::size_t f = 0; f < s->mesh.faces.size(); ++f) {
            for (const int c : s->mesh.triangles(static_cast<int>(f))) indices.push_back(static_cast<std::uint32_t>(s->mesh.faces[f].points[static_cast<std::size_t>(c)]));
        }
        cached = std::make_unique<CollisionMesh>(s->mesh.points, indices);
    } else if (cached == nullptr) {
        const MeshAsset& m = meshes_[static_cast<std::size_t>(id)];
        std::vector<Vec3> positions;
        positions.reserve(m.vertices.size());
        for (const PackedVertex& v : m.vertices) positions.push_back(v.position);
        const auto begin = m.indices.begin() + static_cast<std::ptrdiff_t>(m.lods[0].firstIndex);
        cached = std::make_unique<CollisionMesh>(positions, std::vector<std::uint32_t>(begin, begin + static_cast<std::ptrdiff_t>(m.lods[0].indexCount)));
    }
    return cached.get();
}

const Rig* AssetLibrary::rig(const std::string& name) {
    if (name.empty()) return nullptr;
    if (const auto it = rigs_.find(name); it != rigs_.end()) return it->second != nullptr && !it->second->nodes.empty() ? it->second.get() : nullptr;
    if (isShape(name)) shape(name);
    else if (models_.count(name) == 0) loadModelFile(name);
    const Rig* found = rigs_.try_emplace(name).first->second.get();
    return found != nullptr && !found->nodes.empty() ? found : nullptr;
}

bool AssetLibrary::loadGraphFile(const std::string& name, GraphFile& file) {
    file.modified = modifiedTime(resolve(name));
    std::ifstream in(resolve(name));
    const Json json = in ? Json::parse(in, nullptr, false) : Json();
    if (!json.is_object()) {
        ORANGE_ERROR("Cannot load animation graph %s", name.c_str());
        return false;
    }
    AnimGraph graph;
    graph.read(json);
    for (const std::string& problem : graph.link()) ORANGE_WARN("%s: %s", name.c_str(), problem.c_str());
    setAnimGraph(name, std::move(graph));
    return true;
}

const AnimGraph* AssetLibrary::animGraph(const std::string& name) {
    if (name.empty()) return nullptr;
    if (const auto it = graphs_.find(name); it != graphs_.end()) return it->second.graph.get();
    GraphFile& file = graphs_[name];
    loadGraphFile(name, file);
    return file.graph.get();
}

AnimGraph* AssetLibrary::setAnimGraph(const std::string& name, AnimGraph graph) {
    graph.link();
    graph.version = ++graphVersion_;
    std::unique_ptr<AnimGraph>& kept = graphs_[name].graph;
    if (kept == nullptr) kept = std::make_unique<AnimGraph>();
    *kept = std::move(graph);
    return kept.get();
}

int AssetLibrary::material(const std::string& name) {
    if (const auto it = materialIds_.find(name); it != materialIds_.end()) return it->second;
    const std::string file = name.substr(0, name.find('#'));
    if (file.size() != name.size()) {
        if (models_.count(file) == 0) loadModelFile(file);
        if (const auto it = materialIds_.find(name); it != materialIds_.end()) return it->second;
    } else {
        MaterialAsset m;
        m.name = name;
        if (loadMaterialFile(m)) return addMaterial(std::move(m));
    }
    ORANGE_ERROR("Material not found: %s", name.c_str());
    materialIds_[name] = 0;
    return 0;
}

bool AssetLibrary::loadMaterialFile(MaterialAsset& m) {
    const fs::path path = resolve(m.name);
    std::ifstream in(path);
    if (!in) return false;
    try {
        const Json json = Json::parse(in);
        if (!json.is_object()) throw std::runtime_error("expected a JSON object");
        JsonReader r{json};
        m.reflect(r);
        if (const auto it = json.find("graph"); it != json.end()) {
            MaterialGraph graph;
            std::string trouble;
            if (!graph.load(*it, &trouble)) ORANGE_WARN("Material %s: cannot read %s", m.name.c_str(), trouble.c_str());
            m.setGraph(std::move(graph));
            if (m.program != nullptr && !m.program->trouble.empty()) ORANGE_ERROR("Material %s: %s", m.name.c_str(), m.program->trouble.c_str());
        }
        m.modified = modifiedTime(path);
        return true;
    } catch (const std::exception& e) {
        ORANGE_ERROR("Material %s: %s", m.name.c_str(), e.what());
        return false;
    }
}

void MaterialAsset::setGraph(MaterialGraph g) {
    graph = std::move(g);
    program = graph.empty() ? nullptr : std::make_shared<const MaterialProgram>(compileGraph(graph));
}

void AssetLibrary::setMaterialGraph(int material, MaterialGraph graph) {
    materials_[static_cast<std::size_t>(material)].setGraph(std::move(graph));
    ++materialVersion;
}

bool AssetLibrary::saveMaterial(const std::string& name) {
    const auto it = materialIds_.find(name);
    if (it == materialIds_.end() || isBuiltin(name) || name.find('#') != std::string::npos) return false;
    MaterialAsset& m = materials_[static_cast<std::size_t>(it->second)];
    Json json;
    JsonWriter w{json};
    m.reflect(w);
    if (!m.graph.empty()) json["graph"] = m.graph.save();
    std::ofstream out(resolve(name));
    out << json.dump(2) << '\n';
    if (!out.flush()) {
        ORANGE_ERROR("Cannot write %s", name.c_str());
        return false;
    }
    m.modified = modifiedTime(resolve(name));
    return true;
}

bool AssetLibrary::loadTextureFile(TextureAsset& t) {
    const fs::path path = resolve(t.name);
    t.modified = modifiedTime(path);
    if (!openTexture(path, t)) return false;
    t.version = ++textureVersion_;
    return true;
}

namespace {

constexpr std::uint64_t kMeshVersion = 3;  // Raise it when buildMesh gives another result.

struct MeshHeader {
    std::uint32_t magic = 0x48534D4F;  // OMSH
    std::uint32_t layout = sizeof(PackedVertex) * 1000000 + sizeof(SkinVertex) * 1000 + sizeof(MeshLod);
    std::uint64_t key = 0;
    std::uint64_t count = 0;
};
struct MeshShape {
    std::uint64_t name = 0, vertices = 0, skin = 0, indices = 0, lods = 0, deltas = 0;
    Vec3 boundsMin{}, boundsMax{}, center{};
    float radius = 0, uvDensity = 0;
};

}  // namespace

bool AssetLibrary::readMeshes(const std::string& path, std::uint64_t key, std::vector<MeshAsset>& out) {
    // Shipped games were exported with matching files. Everything else has to match the key.
    for (const fs::path& file : {ImportCache::place(key, ".mesh"), ImportCache::shipped(root_, path, ".mesh")}) {
        std::vector<std::uint8_t> bytes;
        if (file.empty() || !readFile(file, bytes)) continue;
        std::size_t at = 0;
        const auto take = [&](void* to, std::size_t size) {
            if (size > bytes.size() - at) return false;
            if (size > 0) std::memcpy(to, bytes.data() + at, size);
            at += size;
            return true;
        };
        const auto takeAll = [&](auto& list, std::uint64_t n) {
            const std::size_t each = sizeof(list[0]);
            if (n > (bytes.size() - at) / each) return false;
            list.resize(static_cast<std::size_t>(n));
            return take(list.data(), static_cast<std::size_t>(n) * each);
        };
        MeshHeader h;
        const MeshHeader expected;
        if (!take(&h, sizeof h) || h.magic != expected.magic || h.layout != expected.layout || h.key != key) continue;
        out.clear();
        bool good = true;
        for (std::uint64_t i = 0; good && i < h.count; ++i) {
            MeshShape s;
            MeshAsset m;
            good = take(&s, sizeof s) && takeAll(m.name, s.name) && takeAll(m.vertices, s.vertices) && takeAll(m.skin, s.skin) && takeAll(m.indices, s.indices) && takeAll(m.lods, s.lods) && takeAll(m.shapes.deltas, s.deltas);
            good = good && (s.vertices == 0 ? s.deltas == 0 : s.deltas % s.vertices == 0) && (s.skin == 0 || s.skin == s.vertices);
            // The numbers come from a file, and the GPU does not check them.
            for (const MeshLod& l : m.lods) good = good && l.firstIndex <= m.indices.size() && l.indexCount <= m.indices.size() - l.firstIndex;
            for (const std::uint32_t v : m.indices) good = good && v < m.vertices.size();
            m.boundsMin = s.boundsMin;
            m.boundsMax = s.boundsMax;
            m.center = s.center;
            m.radius = s.radius;
            m.uvDensity = s.uvDensity;
            out.push_back(std::move(m));
        }
        if (good) {
            // Names hold the path, and the same model may lie elsewhere now.
            for (MeshAsset& m : out) m.name = path + (m.name.rfind("#mesh") == std::string::npos ? std::string() : m.name.substr(m.name.rfind("#mesh")));
            modelBlobs_[path] = file;
            if (file == ImportCache::place(key, ".mesh")) ImportCache::use(file);
            return true;
        }
    }
    out.clear();
    return false;
}

void AssetLibrary::writeMeshes(const std::string& path, std::uint64_t key, const std::vector<MeshAsset>& meshes) {
    const fs::path file = ImportCache::place(key, ".mesh");
    if (file.empty()) return;
    std::vector<std::byte> bytes;
    const auto put = [&](const void* from, std::size_t size) {
        const auto* p = static_cast<const std::byte*>(from);
        bytes.insert(bytes.end(), p, p + size);
    };
    MeshHeader h;
    h.key = key;
    h.count = meshes.size();
    put(&h, sizeof h);
    for (const MeshAsset& m : meshes) {
        const MeshShape s{m.name.size(), m.vertices.size(), m.skin.size(), m.indices.size(), m.lods.size(), m.shapes.deltas.size(), m.boundsMin, m.boundsMax, m.center, m.radius, m.uvDensity};
        put(&s, sizeof s);
        put(m.name.data(), m.name.size());
        put(m.vertices.data(), m.vertices.size() * sizeof(PackedVertex));
        put(m.skin.data(), m.skin.size() * sizeof(SkinVertex));
        put(m.indices.data(), m.indices.size() * 4);
        put(m.lods.data(), m.lods.size() * sizeof(MeshLod));
        put(m.shapes.deltas.data(), m.shapes.deltas.size() * sizeof(ShapeDelta));
    }
    if (ImportCache::write(file, {std::span<const std::byte>(bytes)})) modelBlobs_[path] = file;
}

bool AssetLibrary::loadModelFile(const std::string& path) {
    Json prefab{{"version", 1}, {"entities", Json::array()}};
    Json& entities = prefab["entities"];
    const fs::path file = resolve(path);
    std::string stem = fs::path(path).stem().string();
    if (stem.ends_with(".blend")) stem.resize(stem.size() - 6);
    // Ids come from the names on the way down, so an object is known again after the file was changed.
    std::vector<std::uint64_t> ids;
    std::unordered_set<std::uint64_t> taken;
    const auto entity = [&](const std::string& name, int parent) -> Json& {
        std::uint64_t id = ImportCache::hash(name.data(), name.size(), parent >= 0 ? ids[static_cast<std::size_t>(parent)] : 1);
        while (id == 0 || !taken.insert(id).second) ++id;
        ids.push_back(id);
        Json e{{"id", uuidToString(id)}, {"name", parent >= 0 ? name : stem}, {"components", Json::object()}};
        if (parent >= 0) e["parent"] = uuidToString(ids[static_cast<std::size_t>(parent)]);
        entities.push_back(std::move(e));
        return entities.back();
    };
    const auto finished = [&](std::vector<std::string> meshes) {
        ModelFile& known = modelFiles_[path];
        // What is gone from the file disappears, but keeps its place.
        for (const std::string& old : known.meshes) {
            if (std::find(meshes.begin(), meshes.end(), old) != meshes.end()) continue;
            MeshAsset nothing;
            nothing.name = old;
            if (const auto it = meshIds_.find(old); it != meshIds_.end()) replaceMesh(it->second, std::move(nothing));
        }
        known.meshes = std::move(meshes);
        known.modified = modifiedTime(file);
        models_[path] = std::move(prefab);
        return true;
    };

    if (extensionOf(path) == ".obj") {
        std::vector<std::uint8_t> bytes;
        readFile(file, bytes);
        const std::uint64_t key = ImportCache::hash(bytes.data(), bytes.size(), kMeshVersion);
        std::vector<MeshAsset> meshes;
        if (!readMeshes(path, key, meshes) || meshes.size() != 1) {
            std::vector<SourceVertex> v;
            std::vector<std::uint32_t> idx;
            if (!parseObj(file, v, idx)) {
                ORANGE_ERROR("Cannot load model %s", path.c_str());
                return false;
            }
            meshes.clear();
            meshes.push_back(buildMesh(path, std::move(v), std::move(idx)));
            meshes[0].uvDensity = measureUv(meshes[0]);
            writeMeshes(path, key, meshes);
        }
        putMesh(std::move(meshes[0]));
        entity("", -1)["components"]["MeshRenderer"] = {{"mesh", path}, {"material", "builtin:default"}};
        return finished({path});
    }

    cgltf_options options{};
    cgltf_data* raw = nullptr;
    const std::string native = file.string();
    if (cgltf_parse_file(&options, native.c_str(), &raw) != cgltf_result_success) {
        ORANGE_ERROR("Cannot load model %s", path.c_str());
        return false;
    }
    const std::unique_ptr<cgltf_data, void (*)(cgltf_data*)> data(raw, cgltf_free);
    if (cgltf_load_buffers(&options, raw, native.c_str()) != cgltf_result_success ||
        cgltf_validate(raw) != cgltf_result_success) {
        ORANGE_ERROR("Model %s is damaged or its buffers are missing", path.c_str());
        return false;
    }
    for (std::size_t i = 0; i < raw->extensions_required_count; ++i) {
        const std::string needs = raw->extensions_required[i];
        const auto known = {"KHR_draco_mesh_compression", "EXT_meshopt_compression", "KHR_mesh_quantization", "KHR_texture_transform", "KHR_lights_punctual", "KHR_materials_unlit"};
        if (std::find(known.begin(), known.end(), needs) == known.end()) ORANGE_WARN("Model %s needs %s, which is not supported. Parts of it may be missing", path.c_str(), needs.c_str());
    }
    GltfUnpacked unpacked;
    if (const std::string trouble = unpackGltf(*raw, unpacked); !trouble.empty()) {
        ORANGE_ERROR("Model %s: %s", path.c_str(), trouble.c_str());
        return false;
    }

    // Parts are called by their names in the file, as their numbers change when something is added. Files without
    // good names use the numbers, which also work everywhere else.
    const auto names = [&](const auto* list, std::size_t count, const char* kind, const char* reserved) {
        std::vector<std::string> out;
        std::unordered_map<std::string, int> uses;
        for (std::size_t i = 0; i < count; ++i) ++uses[list[i].name != nullptr ? list[i].name : ""];
        for (std::size_t i = 0; i < count; ++i) {
            const std::string name = list[i].name != nullptr ? list[i].name : "";
            const bool good = !name.empty() && uses[name] == 1 && name.find('#') == std::string::npos && (*kind != 0 || name.rfind(reserved, 0) != 0);
            out.push_back(path + "#" + (good ? kind + name : reserved + std::to_string(i)));
        }
        return out;
    };
    const std::vector<std::string> meshNames = names(raw->meshes, raw->meshes_count, "", "mesh");
    const std::vector<std::string> materialNames = names(raw->materials, raw->materials_count, "mat:", "material");

    const auto textureName = [&](const cgltf_texture_view& view) -> std::string {
        if (view.texture == nullptr || view.texture->image == nullptr) return {};
        const cgltf_image& image = *view.texture->image;
        if (image.uri != nullptr && std::strncmp(image.uri, "data:", 5) != 0) {
            std::string uri = image.uri;
            uri.resize(cgltf_decode_uri(uri.data()));
            return (fs::path(path).parent_path() / uri).generic_string();
        }
        if (image.buffer_view == nullptr) return {};
        const std::string name = path + "#image" + std::to_string(&image - raw->images);
        return name;  // Read when it is needed.
    };

    for (std::size_t i = 0; i < raw->materials_count; ++i) {
        const cgltf_material& src = raw->materials[i];
        MaterialAsset m;
        m.name = materialNames[i];
        const cgltf_pbr_metallic_roughness& pbr = src.pbr_metallic_roughness;
        m.baseColor = Vec4{pbr.base_color_factor[0], pbr.base_color_factor[1], pbr.base_color_factor[2], pbr.base_color_factor[3]};
        m.metallic = pbr.metallic_factor;
        m.roughness = pbr.roughness_factor;
        m.emissive = Vec3{src.emissive_factor[0], src.emissive_factor[1], src.emissive_factor[2]};
        m.emissiveStrength = lengthSquared(m.emissive) > 0
                                 ? (src.has_emissive_strength ? src.emissive_strength.emissive_strength : 1.0f)
                                 : 0.0f;
        m.albedoMap = textureName(pbr.base_color_texture);
        m.ormMap = textureName(pbr.metallic_roughness_texture);
        m.normalMap = textureName(src.normal_texture);
        m.emissiveMap = m.emissiveStrength > 0 ? textureName(src.emissive_texture) : std::string();
        m.transparent = src.alpha_mode == cgltf_alpha_mode_blend;
        m.alphaCut = src.alpha_mode == cgltf_alpha_mode_mask ? std::clamp(src.alpha_cutoff, 0.01f, 1.0f) : 0.0f;
        m.twoSided = src.double_sided != 0;
        m.normalStrength = src.normal_texture.texture != nullptr ? src.normal_texture.scale : 1.0f;
        if (const cgltf_texture_view& t = pbr.base_color_texture; t.has_transform && t.transform.scale[0] == t.transform.scale[1] && t.transform.scale[0] != 0) m.uvScale = t.transform.scale[0];
        materialIds_[path + "#material" + std::to_string(i)] = putMaterial(std::move(m));
    }

    // Models with bones or moving parts get a rig. Everything else stays plain entities.
    std::vector<int> nodeIndex;
    std::vector<int> jointBase;
    std::unique_ptr<Rig> rig;
    if (raw->skins_count > 0 || raw->animations_count > 0) {
        rig = std::make_unique<Rig>(readRig(*raw, nodeIndex, jointBase));
        rig->name = path;
    }
    std::vector<const cgltf_skin*> meshSkin(raw->meshes_count, nullptr);
    for (std::size_t i = 0; i < raw->nodes_count; ++i) {
        if (raw->nodes[i].mesh != nullptr && raw->nodes[i].skin != nullptr) meshSkin[static_cast<std::size_t>(raw->nodes[i].mesh - raw->meshes)] = raw->nodes[i].skin;
    }
    // Where every joint goes in any clip, to know how far a skinned mesh can reach.
    const std::vector<Vec3> reach = rig != nullptr ? jointReach(*rig) : std::vector<Vec3>{};

    std::vector<Vec3> pivots;
    for (std::size_t i = 0; rig != nullptr && i < rig->joints.size(); ++i) {
        const Mat4 m = inverse(rig->joints[i].inverseBind);
        pivots.push_back({m.m[3][0], m.m[3][1], m.m[3][2]});
    }

    // Simplifying takes most of the time, so finished meshes are kept.
    std::uint64_t key = ImportCache::hash(raw->json, raw->json_size, kMeshVersion);
    for (std::size_t i = 0; i < raw->buffers_count; ++i) {
        if (raw->buffers[i].data == nullptr) continue;  // Stands for data that is only there compressed, or is missing.
        key = ImportCache::hash(raw->buffers[i].data, raw->buffers[i].size, key);
    }
    std::vector<MeshAsset> kept;
    const bool cached = readMeshes(path, key, kept);
    std::vector<std::function<void()>> work;
    std::vector<MeshAsset> built;

    std::vector<std::vector<int>> primitives(raw->meshes_count);
    std::vector<std::string> parts;
    const auto keep = [&](MeshAsset& m) {
        std::size_t i = 0;
        int p = 0;
        const std::string number = m.name;
        if (std::sscanf(number.c_str() + number.rfind("#mesh"), "#mesh%zu.%d", &i, &p) != 2 || i >= meshNames.size()) return;
        m.name = meshNames[i] + "." + std::to_string(p);
        const cgltf_mesh& from = raw->meshes[i];
        const std::size_t count = m.vertices.empty() ? 0 : m.shapes.deltas.size() / m.vertices.size();
        m.shapes.source = static_cast<int>(i);
        for (std::size_t k = 0; k < count; ++k) {
            m.shapes.names.push_back(k < from.target_names_count && from.target_names[k] != nullptr ? from.target_names[k] : "Key " + std::to_string(k + 1));
            m.shapes.rest.push_back(k < from.weights_count ? std::clamp(from.weights[k], 0.0f, 1.0f) : 0.0f);
        }
        parts.push_back(m.name);
        meshIds_[number] = putMesh(std::move(m));
    };
    if (cached) {
        for (MeshAsset& m : kept) {
            std::size_t i = 0;
            int p = 0;
            const std::string name = m.name;
            if (std::sscanf(name.c_str() + name.rfind("#mesh"), "#mesh%zu.%d", &i, &p) != 2 || i >= primitives.size()) continue;
            primitives[i].push_back(p);
            keep(m);
        }
    }
    for (std::size_t i = 0; !cached && i < raw->meshes_count; ++i) {
        for (std::size_t p = 0; p < raw->meshes[i].primitives_count; ++p) {
            const cgltf_primitive& prim = raw->meshes[i].primitives[p];
            const cgltf_accessor* position = cgltf_find_accessor(&prim, cgltf_attribute_type_position, 0);
            if (prim.type != cgltf_primitive_type_triangles || position == nullptr) continue;
            const cgltf_accessor* normal = cgltf_find_accessor(&prim, cgltf_attribute_type_normal, 0);
            const cgltf_accessor* uv = cgltf_find_accessor(&prim, cgltf_attribute_type_texcoord, 0);
            const cgltf_accessor* joints = cgltf_find_accessor(&prim, cgltf_attribute_type_joints, 0);
            const cgltf_accessor* weights = cgltf_find_accessor(&prim, cgltf_attribute_type_weights, 0);
            const cgltf_skin* skin = joints != nullptr && weights != nullptr ? meshSkin[i] : nullptr;
            const int base = skin != nullptr ? jointBase[static_cast<std::size_t>(skin - raw->skins)] : 0;
            std::vector<SourceVertex> v(position->count);
            for (std::size_t k = 0; k < v.size(); ++k) {
                cgltf_accessor_read_float(position, k, &v[k].position.x, 3);
                if (normal != nullptr) cgltf_accessor_read_float(normal, k, &v[k].normal.x, 3);
                if (uv != nullptr) cgltf_accessor_read_float(uv, k, &v[k].uv.x, 2);
                if (skin == nullptr) continue;
                cgltf_uint id[4] = {};
                cgltf_accessor_read_uint(joints, k, id, 4);
                cgltf_accessor_read_float(weights, k, v[k].weights, 4);
                for (int c = 0; c < 4; ++c) v[k].joints[c] = static_cast<std::uint16_t>(base + static_cast<int>(id[c] < skin->joints_count ? id[c] : 0));
            }
            std::vector<std::uint32_t> idx(prim.indices != nullptr ? prim.indices->count : v.size());
            bool inRange = true;
            for (std::size_t k = 0; k < idx.size(); ++k) {
                idx[k] = static_cast<std::uint32_t>(prim.indices != nullptr ? cgltf_accessor_read_index(prim.indices, k) : k);
                inRange &= idx[k] < v.size();
            }
            idx.resize(idx.size() / 3 * 3);
            if (!inRange || idx.empty()) continue;
            if (normal == nullptr) computeNormals(v, idx);
            // Most of the numbers are often left out, and only said to be zero.
            std::vector<ShapeDelta> shapes;
            for (std::size_t t = 0; t < prim.targets_count; ++t) {
                std::vector<float> moved[2];
                for (std::size_t a = 0; a < prim.targets[t].attributes_count; ++a) {
                    const cgltf_attribute& from = prim.targets[t].attributes[a];
                    const int which = from.type == cgltf_attribute_type_position ? 0 : (from.type == cgltf_attribute_type_normal ? 1 : -1);
                    if (which < 0 || from.data->count != v.size() || from.data->type != cgltf_type_vec3) continue;
                    moved[which].resize(v.size() * 3);
                    if (cgltf_accessor_unpack_floats(from.data, moved[which].data(), moved[which].size()) != moved[which].size()) moved[which].clear();
                }
                const auto at = [&](int which, std::size_t k) { return moved[which].empty() ? Vec3{} : Vec3{moved[which][k * 3], moved[which][k * 3 + 1], moved[which][k * 3 + 2]}; };
                for (std::size_t k = 0; k < v.size(); ++k) shapes.push_back(ShapeDelta::of(at(0, k), at(1, k)));
            }
            work.emplace_back([&built, &rig, &reach, at = work.size(), name = path + "#mesh" + std::to_string(i) + "." + std::to_string(p), v = std::move(v), idx = std::move(idx), shapes = std::move(shapes), &pivots, skinned = skin != nullptr]() mutable {
                built[at] = buildMesh(name, std::move(v), std::move(idx), skinned ? &pivots : nullptr, shapes);
                if (skinned) fitSkinnedBounds(built[at], *rig, reach);
                built[at].uvDensity = measureUv(built[at]);
            });
            primitives[i].push_back(static_cast<int>(p));
        }
    }
    if (!cached) {
        built.resize(work.size());
        Jobs::parallel(work.size(), [&](std::size_t i) { work[i](); });
        writeMeshes(path, key, built);
        for (MeshAsset& m : built) keep(m);
    }

    Json& rootEntity = entity("", -1);
    if (rig != nullptr) rootEntity["components"]["Animator"] = {{"rig", path}, {"clip", rig->clips.empty() ? std::string() : rig->clips[0].name}};
    const auto rendererJson = [&](std::size_t meshIndex, int p) {
        const cgltf_primitive& prim = raw->meshes[meshIndex].primitives[p];
        return Json{{"mesh", meshNames[meshIndex] + "." + std::to_string(p)},
                    {"material", prim.material != nullptr
                                     ? materialNames[static_cast<std::size_t>(prim.material - raw->materials)]
                                     : std::string("builtin:default")}};
    };
    const auto visit = [&](auto&& self, const cgltf_node& node, int parent) -> void {
        // Bones are not entities. Meshes that ride on one hang below the root and follow it.
        const Rig::Node* bone = rig != nullptr ? &rig->nodes[static_cast<std::size_t>(nodeIndex[static_cast<std::size_t>(&node - raw->nodes)])] : nullptr;
        const bool skinnedMesh = node.mesh != nullptr && node.skin != nullptr;
        const bool rides = bone != nullptr && bone->moves;
        if (rides && node.mesh == nullptr) {
            for (std::size_t c = 0; c < node.children_count; ++c) self(self, *node.children[c], 0);
            return;
        }
        if (skinnedMesh || rides) parent = 0;
        const int id = static_cast<int>(entities.size());
        Json& e = entity(node.name != nullptr ? node.name : "Node", parent);
        if (rides && !skinnedMesh) e["components"]["BoneAttachment"] = {{"bone", bone->name}};
        float local[16];
        cgltf_node_transform_local(&node, local);
        Mat4 m;
        std::memcpy(&m, local, sizeof(m));
        Vec3 t;
        Quat q;
        Vec3 s;
        decomposeTransform(m, t, q, s);
        if (!skinnedMesh) e["components"]["Transform"] = {{"position", {t.x, t.y, t.z}}, {"rotation", {q.x, q.y, q.z, q.w}}, {"scale", {s.x, s.y, s.z}}};
        if (node.mesh != nullptr) {
            const std::size_t mi = static_cast<std::size_t>(node.mesh - raw->meshes);
            if (primitives[mi].size() == 1) {
                e["components"]["MeshRenderer"] = rendererJson(mi, primitives[mi][0]);
            } else {
                for (const int p : primitives[mi]) {
                    entity("Part " + std::to_string(p), id)["components"]["MeshRenderer"] = rendererJson(mi, p);
                }
            }
        }
        Json& components = entities[static_cast<std::size_t>(id)]["components"];
        if (node.mesh != nullptr && node.mesh->primitives_count > 0 && node.mesh->primitives[0].targets_count > 0) {
            const std::size_t mi = static_cast<std::size_t>(node.mesh - raw->meshes);
            for (const int p : primitives[mi]) {
                const MeshShapes& keys = meshes_[static_cast<std::size_t>(meshIds_[meshNames[mi] + "." + std::to_string(p)])].shapes;
                for (std::size_t k = 0; k < keys.names.size(); ++k) components["ShapeKeys"][keys.names[k]] = keys.rest[k];
            }
        }
        if (node.light != nullptr) {
            // The file counts in lumens, we do in watts. This is also how Blender converts.
            const cgltf_light& l = *node.light;
            const float watts = l.intensity / 683.0f;
            const bool sun = l.type == cgltf_light_type_directional;
            components["Light"] = {{"type", sun ? Light::Directional : (l.type == cgltf_light_type_spot ? Light::Spot : Light::Point)},
                                   {"color", {l.color[0], l.color[1], l.color[2]}},
                                   {"intensity", watts},
                                   {"range", l.range > 0 ? l.range : std::clamp(std::sqrt(watts / 0.03f), 1.0f, 100.0f)}};
            if (l.type == cgltf_light_type_spot) {
                components["Light"]["innerAngle"] = l.spot_inner_cone_angle * 57.29578f;
                components["Light"]["outerAngle"] = l.spot_outer_cone_angle * 57.29578f;
            }
        }
        if (node.camera != nullptr && node.camera->type == cgltf_camera_type_perspective) {
            // It does not take over the view by itself.
            components["Camera"] = {{"fov", node.camera->data.perspective.yfov * 57.29578f}, {"nearPlane", std::clamp(node.camera->data.perspective.znear, 0.01f, 10.0f)}, {"primary", false}};
        }
        for (std::size_t c = 0; c < node.children_count; ++c) self(self, *node.children[c], rides ? 0 : id);
    };
    const cgltf_scene* scene = raw->scene != nullptr ? raw->scene : (raw->scenes_count > 0 ? &raw->scenes[0] : nullptr);
    for (std::size_t i = 0; scene != nullptr && i < scene->nodes_count; ++i) visit(visit, *scene->nodes[i], 0);
    if (std::unique_ptr<Rig>& place = rigs_[path]; place != nullptr) {
        // Others remember it by address.
        const std::uint64_t version = place->version + 1;
        *place = rig != nullptr ? std::move(*rig) : Rig{};
        place->version = version;
    } else {
        place = std::move(rig);
    }
    // Pictures inside of the file are read again, after it changed.
    if (modelFiles_.count(path) != 0) {
        const std::string inside = path + "#image";
        for (const auto& [use, id] : textureIds_) {
            if (id != 0 && use.rfind(inside, 0) == 0) importTexture(id, use.substr(use.size() - 1));
        }
    }
    return finished(std::move(parts));
}

bool AssetLibrary::isModel(const std::string& name) {
    const std::string kind = extensionOf(name);
    return name.find('#') == std::string::npos && (kind == ".gltf" || kind == ".glb" || kind == ".obj");
}

Json AssetLibrary::importModel(const std::string& path) {
    if (models_.count(path) == 0 && !loadModelFile(path)) {
        // Broken. It is looked at again when the file changes.
        modelFiles_[path].modified = modifiedTime(resolve(path));
        return models_[path] = Json();
    }
    return models_[path];
}

bool AssetLibrary::pollChanges(bool models) {
    bool changed = false;
    std::vector<std::string> outdated;
    for (auto& [name, file] : modelFiles_) {
        if (!models) break;
        const auto now = modifiedTime(resolve(name));
        if (now == fs::file_time_type{} || now == file.modified) continue;
        file.modified = now;  // Also if it cannot be read: a program may still be writing it, then it changes again.
        outdated.push_back(name);
    }
    for (const std::string& name : outdated) {
        if (!loadModelFile(name)) continue;
        changed = true;
        ++modelVersion;
        ORANGE_INFO("Reloaded %s", name.c_str());
    }
    for (auto& [name, s] : shapes_) {
        if (!models || s == nullptr || s->modified == fs::file_time_type{}) continue;
        const auto now = modifiedTime(resolve(name));
        if (now == fs::file_time_type{} || now == s->modified) continue;
        s->modified = now;
        if (s->unsaved) {
            ORANGE_WARN("%s changed on disk, but it has changes here that are not saved. Those stay", name.c_str());
            continue;
        }
        ShapeAsset fresh;
        if (!fresh.read(resolve(name))) continue;  // Half written, or broken. What is shown stays.
        s->mesh = std::move(fresh.mesh);
        s->bones = std::move(fresh.bones);
        s->materials = std::move(fresh.materials);
        shapeChanged(*s);
        changed = true;
        ORANGE_INFO("Reloaded %s", name.c_str());
    }
    for (MaterialAsset& m : materials_) {
        if (m.modified == fs::file_time_type{}) continue;
        const auto now = modifiedTime(resolve(m.name));
        if (now == fs::file_time_type{} || now == m.modified) continue;
        MaterialAsset fresh;
        fresh.name = m.name;
        if (loadMaterialFile(fresh)) {
            m = fresh;
            ++materialVersion;
            changed = true;
            ORANGE_INFO("Reloaded %s", m.name.c_str());
        }
        m.modified = now;
    }
    for (std::size_t i = 0; i < textures_.size(); ++i) {
        TextureAsset& t = textures_[i];
        if (t.modified == fs::file_time_type{}) continue;
        const auto now = modifiedTime(resolve(t.name));
        if (now == fs::file_time_type{} || now == t.modified) continue;
        if (extensionOf(t.name) != ".ogt") {
            for (const auto& [key, id] : textureIds_) {
                if (id != static_cast<int>(i)) continue;
                t.modified = now;
                importTexture(id, key.substr(key.size() - 1));
                changed = true;
                ORANGE_INFO("Reloading %s", t.name.c_str());
                break;
            }
            continue;
        }
        TextureAsset fresh;
        fresh.name = t.name;
        fresh.srgb = t.srgb;
        if (loadTextureFile(fresh)) {
            t = std::move(fresh);
            changedTextures_.push_back(static_cast<int>(i));
            changed = true;
            ORANGE_INFO("Reloaded %s", t.name.c_str());
        }
        t.modified = now;
    }
    for (auto& [name, t] : terrains_) {
        const auto now = modifiedTime(resolve(name));
        if (now == fs::file_time_type{} || now == t->modified) continue;
        if (loadTerrainFile(*t)) {
            changed = true;
            ORANGE_INFO("Reloaded %s", name.c_str());
        }
    }
    for (auto& [name, file] : graphs_) {
        const auto now = modifiedTime(resolve(name));
        if (now == fs::file_time_type{} || now == file.modified) continue;
        if (loadGraphFile(name, file)) {
            changed = true;
            ORANGE_INFO("Reloaded %s", name.c_str());
        }
    }
    return changed;
}

}  // namespace orange
