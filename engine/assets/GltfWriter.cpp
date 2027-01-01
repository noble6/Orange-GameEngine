#include "engine/assets/GltfWriter.h"

#include <meshoptimizer.h>
#include <stb_image.h>
#include <stb_image_write.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <set>

#include "engine/assets/AssetLibrary.h"

namespace orange {
namespace {

constexpr int kFloat = 5126;
constexpr int kUint = 5125;

Vec3 unpack(const std::int16_t n[2]) {
    Vec3 v{static_cast<float>(n[0]) / 32767.0f, static_cast<float>(n[1]) / 32767.0f, 0};
    v.z = 1 - std::fabs(v.x) - std::fabs(v.y);
    const float t = std::max(-v.z, 0.0f);
    v.x += v.x >= 0 ? -t : t;
    v.y += v.y >= 0 ? -t : t;
    return normalizedOrZero(v);
}

struct Writer {
    Scene& scene;
    AssetLibrary& assets;
    GltfReport& report;
    Json doc = Json::object();
    std::vector<std::uint8_t> bytes;
    std::map<std::pair<int, int>, int> meshes;  // By mesh and material.
    std::map<int, Json> geometry;               // The attributes and indices of a mesh.
    std::map<int, int> materials;
    std::map<std::string, int> textures;
    std::set<std::string> notes;

    int view(const void* data, std::size_t size, int target) {
        bytes.resize((bytes.size() + 3) / 4 * 4);
        Json v = {{"buffer", 0}, {"byteOffset", bytes.size()}, {"byteLength", size}};
        if (target != 0) v["target"] = target;
        const auto* raw = static_cast<const std::uint8_t*>(data);
        bytes.insert(bytes.end(), raw, raw + size);
        doc["bufferViews"].push_back(std::move(v));
        return static_cast<int>(doc["bufferViews"].size()) - 1;
    }

    int accessor(int in, int type, std::size_t count, const char* shape) {
        doc["accessors"].push_back({{"bufferView", in}, {"componentType", type}, {"count", count}, {"type", shape}});
        return static_cast<int>(doc["accessors"].size()) - 1;
    }

    // -1 if the picture cannot be read.
    int texture(const std::string& name) {
        if (name.empty()) return -1;
        if (const auto it = textures.find(name); it != textures.end()) return it->second;
        int& id = textures[name] = -1;
        std::vector<std::uint8_t> data;
        const char* type = "image/png";
        const auto save = [&](const std::uint8_t* pixels, int w, int h, int channels) {
            data.clear();
            stbi_write_png_to_func([](void* to, void* part, int size) {
                auto& out = *static_cast<std::vector<std::uint8_t>*>(to);
                const auto* raw = static_cast<const std::uint8_t*>(part);
                out.insert(out.end(), raw, raw + size);
            }, &data, w, h, channels, pixels, w * channels);
        };
        if (!assets.picture(name, data)) {
            // One that is computed, and is there as plain colors.
            const TextureAsset& t = assets.textures()[static_cast<std::size_t>(assets.texture(name, true))];
            if (t.name != name || t.blockFormat != 0 || t.top != 0 || t.data.size() < std::size_t{t.width} * t.height * 4) {
                notes.insert("the picture " + name + " cannot be taken along");
                return -1;
            }
            save(t.data.data(), static_cast<int>(t.width), static_cast<int>(t.height), 4);
        }
        const bool png = data.size() > 8 && std::memcmp(data.data(), "\x89PNG", 4) == 0;
        if (data.size() > 3 && data[0] == 0xFF && data[1] == 0xD8) {
            type = "image/jpeg";
        } else if (!png) {
            int w = 0, h = 0, n = 0;
            stbi_uc* pixels = stbi_load_from_memory(data.data(), static_cast<int>(data.size()), &w, &h, &n, 0);
            if (pixels == nullptr) {
                notes.insert("the picture " + name + " cannot be taken along");
                return -1;
            }
            save(pixels, w, h, n);
            stbi_image_free(pixels);
        }
        std::string plain = std::filesystem::path(name).stem().string();
        plain = plain.substr(plain.find_last_of(':') + 1);
        doc["images"].push_back({{"bufferView", view(data.data(), data.size(), 0)}, {"mimeType", type}, {"name", plain}});
        doc["textures"].push_back({{"source", doc["images"].size() - 1}, {"sampler", 0}});
        ++report.pictures;
        return id = static_cast<int>(doc["textures"].size()) - 1;
    }

    void extension(const char* name) {
        Json& used = doc["extensionsUsed"];
        if (std::find(used.begin(), used.end(), Json(name)) == used.end()) used.push_back(name);
    }

    int material(int id) {
        if (const auto it = materials.find(id); it != materials.end()) return it->second;
        const MaterialAsset m = assets.materials()[static_cast<std::size_t>(id)];
        const std::string plain = m.name.substr(m.name.find_last_of("/:") + 1);
        Json out = {{"name", plain.substr(0, plain.rfind(".mat"))}};
        const auto place = [&](Json& parent, const char* key, const std::string& name) -> Json* {
            const int t = texture(name);
            if (t < 0) return nullptr;
            Json info = {{"index", t}};
            if (m.uvScale != 1 && !m.worldUv) {
                info["extensions"]["KHR_texture_transform"] = {{"scale", {m.uvScale, m.uvScale}}};
                extension("KHR_texture_transform");
            }
            parent[key] = std::move(info);
            return &parent[key];
        };
        Json& pbr = out["pbrMetallicRoughness"];
        pbr = {{"baseColorFactor", {std::clamp(m.baseColor.x, 0.0f, 1.0f), std::clamp(m.baseColor.y, 0.0f, 1.0f), std::clamp(m.baseColor.z, 0.0f, 1.0f), std::clamp(m.baseColor.w, 0.0f, 1.0f)}},
               {"metallicFactor", std::clamp(m.metallic, 0.0f, 1.0f)},
               {"roughnessFactor", std::clamp(m.roughness, 0.0f, 1.0f)}};
        place(pbr, "baseColorTexture", m.albedoMap);
        place(pbr, "metallicRoughnessTexture", m.ormMap);
        if (place(out, "occlusionTexture", m.ormMap) == nullptr) out.erase("occlusionTexture");
        if (Json* n = place(out, "normalTexture", m.normalMap)) (*n)["scale"] = m.normalStrength;
        if (m.emissiveStrength > 0) {
            // A factor of a color is at most 1. The rest goes into the strength.
            const float top = std::max({m.emissive.x, m.emissive.y, m.emissive.z, 1e-6f});
            const float over = std::max(top, 1.0f);
            out["emissiveFactor"] = {m.emissive.x / over, m.emissive.y / over, m.emissive.z / over};
            if (m.emissiveStrength * over != 1) {
                out["extensions"]["KHR_materials_emissive_strength"] = {{"emissiveStrength", m.emissiveStrength * over}};
                extension("KHR_materials_emissive_strength");
            }
            place(out, "emissiveTexture", m.emissiveMap);
        }
        if (m.transparent) out["alphaMode"] = "BLEND";
        else if (m.alphaCut > 0) out.update({{"alphaMode", "MASK"}, {"alphaCutoff", m.alphaCut}});
        if (m.twoSided) out["doubleSided"] = true;
        if (m.program != nullptr) notes.insert("the nodes of the material " + plain + " stay behind, only its plain values are there");
        if (m.worldUv) notes.insert("the material " + plain + " lies in world space, its pictures will lie by the corners of the mesh instead");
        if (m.terrain) notes.insert("painted ground gets one plain material");
        doc["materials"].push_back(std::move(out));
        ++report.materials;
        return materials[id] = static_cast<int>(doc["materials"].size()) - 1;
    }

    int mesh(int id, int look, bool& skinned) {
        const MeshAsset& m = assets.meshes()[static_cast<std::size_t>(id)];
        if (m.vertices.empty() || m.lods.empty() || m.lods[0].indexCount == 0) return -1;
        skinned = !m.skin.empty();
        const int dressed = material(look);
        const auto key = std::make_pair(id, dressed);
        if (const auto it = meshes.find(key); it != meshes.end()) return it->second;
        auto shape = geometry.find(id);
        if (shape == geometry.end()) {
            const std::vector<std::uint32_t>& all = m.indicesOf >= 0 ? assets.meshes()[static_cast<std::size_t>(m.indicesOf)].indices : m.indices;
            const std::size_t first = m.lods[0].firstIndex;
            // Only the points of the full detail.
            std::vector<std::uint32_t> indices(all.begin() + static_cast<std::ptrdiff_t>(first), all.begin() + static_cast<std::ptrdiff_t>(first + m.lods[0].indexCount));
            std::vector<unsigned> remap(m.vertices.size());
            const std::size_t count = meshopt_optimizeVertexFetchRemap(remap.data(), indices.data(), indices.size(), m.vertices.size());
            for (std::uint32_t& i : indices) i = remap[i];
            std::vector<Vec3> positions(count), normals(count);
            std::vector<Vec2> uvs(count);
            Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
            for (std::size_t i = 0; i < m.vertices.size(); ++i) {
                if (remap[i] == ~0u) continue;
                const PackedVertex& v = m.vertices[i];
                positions[remap[i]] = v.position;
                normals[remap[i]] = unpack(v.normal);
                uvs[remap[i]] = Vec2{meshopt_dequantizeHalf(v.uv[0]), meshopt_dequantizeHalf(v.uv[1])};
                lo = minVec(lo, v.position);
                hi = maxVec(hi, v.position);
            }
            Json attributes;
            const int p = accessor(view(positions.data(), count * sizeof(Vec3), 34962), kFloat, count, "VEC3");
            doc["accessors"][static_cast<std::size_t>(p)]["min"] = {lo.x, lo.y, lo.z};
            doc["accessors"][static_cast<std::size_t>(p)]["max"] = {hi.x, hi.y, hi.z};
            attributes["POSITION"] = p;
            attributes["NORMAL"] = accessor(view(normals.data(), count * sizeof(Vec3), 34962), kFloat, count, "VEC3");
            attributes["TEXCOORD_0"] = accessor(view(uvs.data(), count * sizeof(Vec2), 34962), kFloat, count, "VEC2");
            const int i = accessor(view(indices.data(), indices.size() * 4, 34963), kUint, indices.size(), "SCALAR");
            shape = geometry.emplace(id, Json{{"attributes", std::move(attributes)}, {"indices", i}}).first;
        }
        Json primitive = shape->second;
        primitive["material"] = dressed;
        std::string name = m.name.substr(m.name.find_last_of("/:") + 1);
        doc["meshes"].push_back({{"name", name}, {"primitives", Json::array({std::move(primitive)})}});
        ++report.meshes;
        return meshes[key] = static_cast<int>(doc["meshes"].size()) - 1;
    }

    // -1 if there is nothing to see in it.
    int node(Entity e, bool top) {
        if (!scene.info(e).active) return -1;
        const Transform& t = scene.transform(e);
        Json out = {{"name", scene.info(e).name}};
        int shown = -1;
        if (const MeshRenderer* r = scene.get<MeshRenderer>(e); r != nullptr && r->visible) {
            const int id = assets.mesh(r->mesh);
            bool skinned = false;
            shown = mesh(id, assets.material(r->material), skinned);
            if (skinned) notes.insert("bones and animations stay behind, characters stand as they were modeled");
            if (shown >= 0) {
                out["mesh"] = shown;
                ++report.objects;
                report.triangles += assets.meshes()[static_cast<std::size_t>(id)].lods[0].indexCount / 3;
            }
        }
        Json children = Json::array();
        const std::vector<Entity> below = t.children;
        for (const Entity c : below) {
            if (const int n = node(c, false); n >= 0) children.push_back(n);
        }
        if (shown < 0 && children.empty()) return -1;
        if (!children.empty()) out["children"] = std::move(children);
        Vec3 p = t.position, s = t.scale;
        Quat q = t.rotation;
        if (top) decomposeTransform(t.world, p, q, s);
        q = normalized(q);
        out["translation"] = {p.x, p.y, p.z};
        out["rotation"] = {q.x, q.y, q.z, q.w};
        out["scale"] = {s.x, s.y, s.z};
        doc["nodes"].push_back(std::move(out));
        return static_cast<int>(doc["nodes"].size()) - 1;
    }
};

}  // namespace

std::string writeGltf(Scene& scene, AssetLibrary& assets, const std::vector<Entity>& roots, const std::filesystem::path& file, GltfReport* report) {
    GltfReport own;
    GltfReport& out = report != nullptr ? *report : own;
    out = {};
    Writer w{scene, assets, out};
    w.doc = {{"asset", {{"version", "2.0"}, {"generator", "Orange Engine"}}}, {"scene", 0}, {"samplers", Json::array({{{"magFilter", 9729}, {"minFilter", 9987}, {"wrapS", 10497}, {"wrapT", 10497}}})}};
    for (const char* list : {"nodes", "meshes", "materials", "textures", "images", "accessors", "bufferViews", "extensionsUsed"}) w.doc[list] = Json::array();
    scene.updateTransforms();
    Json top = Json::array();
    for (const Entity e : roots) {
        bool inside = false;  // In another one that is written as well.
        for (Entity p = scene.transform(e).parent; p != kNoEntity && !inside; p = scene.transform(p).parent) inside = std::find(roots.begin(), roots.end(), p) != roots.end();
        if (inside) continue;
        if (const int n = w.node(e, true); n >= 0) top.push_back(n);
    }
    if (top.empty()) return "there is no mesh in it";
    w.doc["scenes"] = Json::array({{{"nodes", std::move(top)}}});
    for (const char* list : {"textures", "images", "extensionsUsed"}) {
        if (w.doc[list].empty()) w.doc.erase(list);
    }
    if (!w.doc.contains("textures")) w.doc.erase("samplers");
    w.bytes.resize((w.bytes.size() + 3) / 4 * 4);
    w.doc["buffers"] = Json::array({{{"byteLength", w.bytes.size()}}});
    std::string text = w.doc.dump(-1, ' ', false, Json::error_handler_t::replace);
    text.resize((text.size() + 3) / 4 * 4, ' ');
    const std::size_t size = 12 + 8 + text.size() + 8 + w.bytes.size();
    if (size > 0xFFFFFFFFu) return "it would be larger than 4 GB, which such a file cannot be";
    std::error_code ec;
    if (file.has_parent_path()) std::filesystem::create_directories(file.parent_path(), ec);
    const std::filesystem::path fresh = file.string() + ".new";
    {
        std::ofstream to(fresh, std::ios::binary);
        const auto number = [&](std::size_t v) {
            const std::uint32_t n = static_cast<std::uint32_t>(v);
            to.write(reinterpret_cast<const char*>(&n), 4);
        };
        to.write("glTF", 4);
        number(2);
        number(size);
        number(text.size());
        to.write("JSON", 4);
        to.write(text.data(), static_cast<std::streamsize>(text.size()));
        number(w.bytes.size());
        to.write("BIN\0", 4);
        to.write(reinterpret_cast<const char*>(w.bytes.data()), static_cast<std::streamsize>(w.bytes.size()));
        to.close();
        if (!to) {
            std::filesystem::remove(fresh, ec);
            return "cannot write " + file.string();
        }
    }
    std::filesystem::rename(fresh, file, ec);
    if (ec) return "cannot write " + file.string();
    out.bytes = size;
    out.notes.assign(w.notes.begin(), w.notes.end());
    return {};
}

}  // namespace orange
