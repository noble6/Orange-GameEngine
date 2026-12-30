#include "engine/assets/AssetLibrary.h"

#include <cgltf.h>
#include <meshoptimizer.h>
#include <stb_image.h>

#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>

#include "engine/assets/Primitives.h"
#include "engine/core/Log.h"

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
    mesh.radius += skin;
}

struct OgtHeader {
    char magic[4];
    std::uint32_t width, height, mipCount, format;
};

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
        t.data = {255, 255, 255, 255};
        changedTextures_.push_back(id);
    }
    for (const auto& [name, id] : materialIds_) {
        if (builtin(name)) continue;
        materials_[static_cast<std::size_t>(id)].name = "builtin:gone";
        materials_[static_cast<std::size_t>(id)].modified = {};
    }
    for (auto* ids : {&textureIds_, &materialIds_, &meshIds_}) std::erase_if(*ids, [&](const auto& item) { return !builtin(item.first); });
    models_.clear();
    rigs_.clear();
    graphs_.clear();
    terrains_.clear();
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

MeshAsset AssetLibrary::buildMesh(std::string name, std::vector<SourceVertex> source, std::vector<std::uint32_t> indices, bool skinned) {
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
    const meshopt_Stream streams[] = {{packed.data(), sizeof(PackedVertex), sizeof(PackedVertex)}, {skin.data(), sizeof(SkinVertex), sizeof(SkinVertex)}};
    std::size_t unique = meshopt_generateVertexRemapMulti(remap.data(), indices.data(), indices.size(), packed.size(), streams, skinned ? 2 : 1);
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

    mesh.lods.push_back(MeshLod{0, static_cast<std::uint32_t>(indices.size()), 0.0f});
    mesh.indices = indices;
    const float* positions = &mesh.vertices[0].position.x;
    const float scale = meshopt_simplifyScale(positions, unique, sizeof(PackedVertex));
    std::vector<unsigned int> lod(indices.size());
    float error = 0;
    while (mesh.lods.size() < kMaxLods && mesh.lods.back().indexCount > 96) {
        const std::size_t target = mesh.lods.back().indexCount * 45 / 100 / 3 * 3;
        float stepError = 0;
        const std::size_t count = meshopt_simplify(lod.data(), indices.data(), indices.size(), positions, unique,
                                                   sizeof(PackedVertex), target, 0.25f, 0, &stepError);
        if (count < 12 || count * 100 > static_cast<std::size_t>(mesh.lods.back().indexCount) * 85) break;
        meshopt_optimizeVertexCache(lod.data(), lod.data(), count, unique);
        error = std::max(error, stepError * scale);
        mesh.lods.push_back(MeshLod{static_cast<std::uint32_t>(mesh.indices.size()), static_cast<std::uint32_t>(count), error});
        mesh.indices.insert(mesh.indices.end(), lod.begin(), lod.begin() + static_cast<std::ptrdiff_t>(count));
    }

    mesh.boundsMin = mesh.boundsMax = mesh.vertices[0].position;
    for (const PackedVertex& v : mesh.vertices) {
        mesh.boundsMin = minVec(mesh.boundsMin, v.position);
        mesh.boundsMax = maxVec(mesh.boundsMax, v.position);
    }
    mesh.center = (mesh.boundsMin + mesh.boundsMax) * 0.5f;
    for (const PackedVertex& v : mesh.vertices) {
        mesh.radius = std::max(mesh.radius, length(v.position - mesh.center));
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

int AssetLibrary::addMesh(MeshAsset&& m) {
    const int id = static_cast<int>(meshes_.size());
    meshIds_[m.name] = id;
    meshes_.push_back(std::move(m));
    return id;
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

bool AssetLibrary::loadTerrainFile(TerrainAsset& t) {
    t.modified = modifiedTime(resolve(t.name));
    if (!t.read(resolve(t.name))) {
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

int AssetLibrary::texture(const std::string& name, bool srgb) {
    const std::string key = name + (srgb ? "|s" : "|l");
    if (const auto it = textureIds_.find(key); it != textureIds_.end()) return it->second;
    TextureAsset t;
    t.name = name;
    t.srgb = srgb;
    if (generateTexture(name, t)) return addTexture(std::move(t));
    if (name.find('#') == std::string::npos && loadTextureFile(t)) return addTexture(std::move(t));
    ORANGE_ERROR("Texture not found: %s", name.c_str());
    textureIds_[key] = 0;
    return 0;
}

const CollisionMesh* AssetLibrary::collision(const std::string& name) {
    const int id = mesh(name);
    if (id < 0 || meshes_[static_cast<std::size_t>(id)].lods.empty()) return nullptr;
    std::unique_ptr<CollisionMesh>& cached = collision_[id];
    if (cached == nullptr) {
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
    if (const auto it = rigs_.find(name); it != rigs_.end()) return it->second.get();
    if (models_.count(name) == 0) loadModelFile(name);
    return rigs_.try_emplace(name).first->second.get();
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
    const auto [it, fresh] = graphs_.try_emplace(name);
    if (fresh) loadGraphFile(name, it->second);
    return it->second.graph.get();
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
        m.modified = modifiedTime(path);
        return true;
    } catch (const std::exception& e) {
        ORANGE_ERROR("Material %s: %s", m.name.c_str(), e.what());
        return false;
    }
}

bool AssetLibrary::saveMaterial(const std::string& name) {
    const auto it = materialIds_.find(name);
    if (it == materialIds_.end() || isBuiltin(name) || name.find('#') != std::string::npos) return false;
    MaterialAsset& m = materials_[static_cast<std::size_t>(it->second)];
    Json json;
    JsonWriter w{json};
    m.reflect(w);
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
    if (extensionOf(t.name) == ".ogt") {
        std::ifstream in(path, std::ios::binary);
        OgtHeader h{};
        if (!in.read(reinterpret_cast<char*>(&h), sizeof(h)) || std::memcmp(h.magic, "OGT1", 4) != 0 || h.width == 0 ||
            h.height == 0 || h.width > 16384 || h.height > 16384 || h.mipCount == 0 || h.mipCount > 15 ||
            (h.format != 4 && h.format != 5 && h.format != 7)) {
            return false;
        }
        std::size_t size = 0;
        for (std::uint32_t i = 0; i < h.mipCount; ++i) {
            const std::size_t bx = (std::max(1u, h.width >> i) + 3) / 4;
            const std::size_t by = (std::max(1u, h.height >> i) + 3) / 4;
            size += bx * by * (h.format == 4 ? 8 : 16);
        }
        t.width = h.width;
        t.height = h.height;
        t.mips = h.mipCount;
        t.blockFormat = h.format;
        t.data.resize(size);
        return static_cast<bool>(in.read(reinterpret_cast<char*>(t.data.data()), static_cast<std::streamsize>(size)));
    }
    int w = 0;
    int h = 0;
    int channels = 0;
    stbi_uc* pixels = stbi_load(path.string().c_str(), &w, &h, &channels, 4);
    if (pixels == nullptr) return false;
    t.width = static_cast<std::uint32_t>(w);
    t.height = static_cast<std::uint32_t>(h);
    t.mips = 1;
    t.blockFormat = 0;
    t.data.assign(pixels, pixels + static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
    stbi_image_free(pixels);
    return true;
}

bool AssetLibrary::loadModelFile(const std::string& path) {
    Json& prefab = models_[path];
    prefab = Json{{"version", 1}, {"entities", Json::array()}};
    Json& entities = prefab["entities"];
    const fs::path file = resolve(path);
    const std::string stem = fs::path(path).stem().string();
    const auto entity = [&](int id, const std::string& name, int parent) -> Json& {
        Json e{{"id", std::to_string(id)}, {"name", name}, {"components", Json::object()}};
        if (parent >= 0) e["parent"] = std::to_string(parent);
        entities.push_back(std::move(e));
        return entities.back();
    };

    if (extensionOf(path) == ".obj") {
        std::vector<SourceVertex> v;
        std::vector<std::uint32_t> idx;
        if (!parseObj(file, v, idx)) {
            ORANGE_ERROR("Cannot load model %s", path.c_str());
            return false;
        }
        addMesh(buildMesh(path, std::move(v), std::move(idx)));
        entity(0, stem, -1)["components"]["MeshRenderer"] = {{"mesh", path}, {"material", "builtin:default"}};
        return true;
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

    const auto textureName = [&](const cgltf_texture_view& view, bool srgb) -> std::string {
        if (view.texture == nullptr || view.texture->image == nullptr) return {};
        const cgltf_image& image = *view.texture->image;
        if (image.uri != nullptr && std::strncmp(image.uri, "data:", 5) != 0) {
            std::string uri = image.uri;
            uri.resize(cgltf_decode_uri(uri.data()));
            return (fs::path(path).parent_path() / uri).generic_string();
        }
        if (image.buffer_view == nullptr) return {};
        const std::string name = path + "#image" + std::to_string(&image - raw->images);
        if (textureIds_.count(name + (srgb ? "|s" : "|l")) != 0) return name;
        int w = 0;
        int h = 0;
        int n = 0;
        stbi_uc* pixels = stbi_load_from_memory(cgltf_buffer_view_data(image.buffer_view),
                                                static_cast<int>(image.buffer_view->size), &w, &h, &n, 4);
        if (pixels == nullptr) return {};
        TextureAsset t;
        t.name = name;
        t.srgb = srgb;
        t.width = static_cast<std::uint32_t>(w);
        t.height = static_cast<std::uint32_t>(h);
        t.data.assign(pixels, pixels + static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
        stbi_image_free(pixels);
        addTexture(std::move(t));
        return name;
    };

    for (std::size_t i = 0; i < raw->materials_count; ++i) {
        const cgltf_material& src = raw->materials[i];
        MaterialAsset m;
        m.name = path + "#material" + std::to_string(i);
        const cgltf_pbr_metallic_roughness& pbr = src.pbr_metallic_roughness;
        m.baseColor = Vec4{pbr.base_color_factor[0], pbr.base_color_factor[1], pbr.base_color_factor[2], pbr.base_color_factor[3]};
        m.metallic = pbr.metallic_factor;
        m.roughness = pbr.roughness_factor;
        m.emissive = Vec3{src.emissive_factor[0], src.emissive_factor[1], src.emissive_factor[2]};
        m.emissiveStrength = lengthSquared(m.emissive) > 0
                                 ? (src.has_emissive_strength ? src.emissive_strength.emissive_strength : 1.0f)
                                 : 0.0f;
        m.albedoMap = textureName(pbr.base_color_texture, true);
        m.ormMap = textureName(pbr.metallic_roughness_texture, false);
        m.normalMap = textureName(src.normal_texture, false);
        m.transparent = src.alpha_mode == cgltf_alpha_mode_blend;
        addMaterial(std::move(m));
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
    std::vector<Vec3> reach;
    if (rig != nullptr && !rig->joints.empty()) {
        std::vector<Mat4> nodes;
        for (int c = -1; c < static_cast<int>(rig->clips.size()); ++c) {
            const float length = c < 0 ? 0.0f : rig->clips[static_cast<std::size_t>(c)].duration;
            for (int k = 0; k <= (c < 0 ? 0 : 12); ++k) {
                rig->pose(c, length * static_cast<float>(k) / 12.0f, -1, 0, 1, nodes);
                for (const Rig::Joint& j : rig->joints) {
                    const Mat4& m = nodes[static_cast<std::size_t>(j.node)];
                    reach.push_back(Vec3{m.m[3][0], m.m[3][1], m.m[3][2]});
                }
            }
        }
    }

    std::vector<std::vector<int>> primitives(raw->meshes_count);
    for (std::size_t i = 0; i < raw->meshes_count; ++i) {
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
            MeshAsset built = buildMesh(path + "#mesh" + std::to_string(i) + "." + std::to_string(p), std::move(v), std::move(idx), skin != nullptr);
            if (skin != nullptr) fitSkinnedBounds(built, *rig, reach);
            addMesh(std::move(built));
            primitives[i].push_back(static_cast<int>(p));
        }
    }

    int nextId = 0;
    Json& rootEntity = entity(nextId++, stem, -1);
    if (rig != nullptr) rootEntity["components"]["Animator"] = {{"rig", path}, {"clip", rig->clips.empty() ? std::string() : rig->clips[0].name}};
    const auto rendererJson = [&](std::size_t meshIndex, int p) {
        const cgltf_primitive& prim = raw->meshes[meshIndex].primitives[p];
        return Json{{"mesh", path + "#mesh" + std::to_string(meshIndex) + "." + std::to_string(p)},
                    {"material", prim.material != nullptr
                                     ? path + "#material" + std::to_string(prim.material - raw->materials)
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
        const int id = nextId++;
        Json& e = entity(id, node.name != nullptr ? node.name : "Node", parent);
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
                    entity(nextId++, "Part " + std::to_string(p), id)["components"]["MeshRenderer"] = rendererJson(mi, p);
                }
            }
        }
        for (std::size_t c = 0; c < node.children_count; ++c) self(self, *node.children[c], rides ? 0 : id);
    };
    const cgltf_scene* scene = raw->scene != nullptr ? raw->scene : (raw->scenes_count > 0 ? &raw->scenes[0] : nullptr);
    for (std::size_t i = 0; scene != nullptr && i < scene->nodes_count; ++i) visit(visit, *scene->nodes[i], 0);
    if (rig != nullptr) rigs_[path] = std::move(rig);
    return true;
}

Json AssetLibrary::importModel(const std::string& path) {
    if (models_.count(path) == 0 && !loadModelFile(path)) {
        models_.erase(path);
        return Json();
    }
    return models_[path];
}

bool AssetLibrary::pollChanges() {
    bool changed = false;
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
