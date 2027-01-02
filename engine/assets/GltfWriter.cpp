#include "engine/assets/GltfWriter.h"

#include <meshoptimizer.h>
#include <stb_image.h>
#include <stb_image_write.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <tuple>

#include "engine/anim/Animation.h"
#include "engine/assets/AssetLibrary.h"
#include "engine/core/Files.h"

namespace orange {
namespace {

constexpr int kFloat = 5126;
constexpr int kUint = 5125;
constexpr int kUshort = 5123;
constexpr int kUbyte = 5121;

Vec3 unpack(const std::int16_t n[2]) {
    Vec3 v{static_cast<float>(n[0]) / 32767.0f, static_cast<float>(n[1]) / 32767.0f, 0};
    v.z = 1 - std::fabs(v.x) - std::fabs(v.y);
    const float t = std::max(-v.z, 0.0f);
    v.x += v.x >= 0 ? -t : t;
    v.y += v.y >= 0 ? -t : t;
    return normalizedOrZero(v);
}

// Which of these values are needed so that straight lines between them stay this close to all of the others.
std::vector<std::size_t> needed(const std::vector<float>& values, std::size_t width, float close) {
    const std::size_t count = values.size() / width;
    std::vector<std::uint8_t> keep(count, 0);
    keep.front() = keep.back() = 1;
    std::vector<std::pair<std::size_t, std::size_t>> spans{{0, count - 1}};
    while (!spans.empty()) {
        const auto [a, b] = spans.back();
        spans.pop_back();
        float worst = close;
        std::size_t at = 0;
        for (std::size_t i = a + 1; i < b; ++i) {
            const float t = static_cast<float>(i - a) / static_cast<float>(b - a);
            for (std::size_t c = 0; c < width; ++c) {
                const float off = std::fabs(mathLerp(values[a * width + c], values[b * width + c], t) - values[i * width + c]);
                if (off > worst) worst = off, at = i;
            }
        }
        if (at == 0) continue;
        keep[at] = 1;
        spans.emplace_back(a, at);
        spans.emplace_back(at, b);
    }
    std::vector<std::size_t> out;
    for (std::size_t i = 0; i < count; ++i) {
        if (keep[i] != 0) out.push_back(i);
    }
    // One is enough for what never moves.
    if (out.size() == 2 && std::equal(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(width), values.end() - static_cast<std::ptrdiff_t>(width), [&](float x, float y) { return std::fabs(x - y) <= close; })) out.pop_back();
    return out;
}

struct Writer {
    Scene& scene;
    AssetLibrary& assets;
    GltfReport& report;
    Json doc = Json::object();
    std::vector<std::uint8_t> bytes;
    std::map<std::tuple<int, int, Entity>, int> meshes;  // By mesh, material, and who moves its bones.
    std::map<int, Json> geometry;               // The attributes and indices of a mesh.
    std::map<int, int> materials;
    std::map<std::string, int> textures;
    std::map<int, std::vector<int>> jointsOf;             // Of a mesh: the joints of its rig that it uses, in the order of its file.
    std::map<Entity, std::vector<int>> bones;             // Of an Animator: the node in the file for each node of its rig.
    std::map<std::pair<Entity, std::vector<int>>, int> skins;
    std::map<std::pair<const Rig*, std::size_t>, int> animations;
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

    // The same mesh on two characters is written for each of them, around the same data: many programs, this one as
    // well, know only one set of bones for a mesh.
    int mesh(int id, int look, Entity owner, bool& skinned) {
        const MeshAsset& m = assets.meshes()[static_cast<std::size_t>(id)];
        if (m.vertices.empty() || m.lods.empty() || m.lods[0].indexCount == 0) return -1;
        skinned = !m.skin.empty();
        const int dressed = material(look);
        const auto key = std::make_tuple(id, dressed, skinned ? owner : kNoEntity);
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
            if (skinned) {
                std::vector<std::array<std::uint16_t, 4>> joints(count);
                std::vector<std::array<std::uint8_t, 4>> weights(count);
                std::map<int, int> places;
                for (std::size_t k = 0; k < m.vertices.size(); ++k) {
                    if (remap[k] == ~0u) continue;
                    for (std::size_t c = 0; c < 4; ++c) {
                        if (m.skin[k].weights[c] == 0) continue;
                        const auto place = places.emplace(m.skin[k].joints[c], static_cast<int>(places.size())).first;
                        joints[remap[k]][c] = static_cast<std::uint16_t>(place->second);
                        weights[remap[k]][c] = m.skin[k].weights[c];
                    }
                }
                std::vector<int>& used = jointsOf[id];
                used.resize(places.size());
                for (const auto& [joint, place] : places) used[static_cast<std::size_t>(place)] = joint;
                attributes["JOINTS_0"] = accessor(view(joints.data(), count * 8, 34962), kUshort, count, "VEC4");
                attributes["WEIGHTS_0"] = accessor(view(weights.data(), count * 4, 34962), kUbyte, count, "VEC4");
                doc["accessors"].back()["normalized"] = true;
            }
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

    const Rig* rigOf(Entity e) {
        const Animator* a = scene.get<Animator>(e);
        const Rig* rig = a != nullptr ? assets.rig(a->rig) : nullptr;
        return rig != nullptr && !rig->joints.empty() ? rig : nullptr;
    }

    bool holdsSkin(Entity e) {
        const MeshRenderer* r = scene.get<MeshRenderer>(e);
        if (r != nullptr && r->visible && !assets.meshes()[static_cast<std::size_t>(assets.mesh(r->mesh))].skin.empty()) return true;
        const std::vector<Entity> below = scene.transform(e).children;
        return std::any_of(below.begin(), below.end(), [&](Entity c) { return scene.info(c).active && scene.get<Animator>(c) == nullptr && holdsSkin(c); });
    }

    // The bones at rest. Returns those without a parent.
    Json skeleton(Entity e, const Rig& rig) {
        std::vector<int>& ids = bones[e];
        const int first = static_cast<int>(doc["nodes"].size());
        Json top = Json::array();
        for (const Rig::Node& n : rig.nodes) {
            if (n.shape) {
                ids.push_back(-1);
                continue;
            }
            const int id = static_cast<int>(doc["nodes"].size());
            ids.push_back(id);
            const BonePose& p = n.rest;
            doc["nodes"].push_back({{"name", n.name}, {"translation", {p.position.x, p.position.y, p.position.z}}, {"rotation", {p.rotation.x, p.rotation.y, p.rotation.z, p.rotation.w}}, {"scale", {p.scale.x, p.scale.y, p.scale.z}}});
            const int parent = n.parent >= 0 ? ids[static_cast<std::size_t>(n.parent)] : -1;
            if (parent < first) top.push_back(id);
            else doc["nodes"][static_cast<std::size_t>(parent)]["children"].push_back(id);
        }
        return top;
    }

    int skin(Entity owner, const Rig& rig, const std::vector<int>& used) {
        const auto key = std::make_pair(owner, used);
        if (const auto it = skins.find(key); it != skins.end()) return it->second;
        Json joints = Json::array();
        std::vector<Mat4> binds;
        for (const int j : used) {
            const Rig::Joint& joint = rig.joints[static_cast<std::size_t>(j)];
            joints.push_back(bones[owner][static_cast<std::size_t>(joint.node)]);
            binds.push_back(joint.inverseBind);
        }
        const int matrices = accessor(view(binds.data(), binds.size() * sizeof(Mat4), 0), kFloat, binds.size(), "MAT4");
        doc["skins"].push_back({{"joints", std::move(joints)}, {"inverseBindMatrices", matrices}});
        return skins[key] = static_cast<int>(doc["skins"].size()) - 1;
    }

    void clips(Entity owner, const Rig& rig) {
        const std::vector<int>& ids = bones[owner];
        static constexpr struct {
            const char* path;
            const char* shape;
            std::size_t from, width;
        } parts[] = {{"translation", "VEC3", 0, 3}, {"rotation", "VEC4", 3, 4}, {"scale", "VEC3", 7, 3}};
        // What moves in one clip gets a key in all of them. Blender leaves everything else as the clip before had it.
        std::vector<std::array<bool, 3>> moves(rig.nodes.size(), {false, false, false});
        for (const AnimationClip& clip : rig.clips) {
            for (const AnimationClip::Track& track : clip.tracks) {
                const float* rest = &rig.nodes[static_cast<std::size_t>(track.node)].rest.position.x;
                for (const BonePose& p : track.keys) {
                    const float* v = &p.position.x;
                    for (std::size_t x = 0; x < 3; ++x) {
                        for (std::size_t c = parts[x].from; c < parts[x].from + parts[x].width; ++c) {
                            if (std::fabs(v[c] - rest[c]) > 1e-5f) moves[static_cast<std::size_t>(track.node)][x] = true;
                        }
                    }
                }
            }
        }
        for (std::size_t k = 0; k < rig.clips.size(); ++k) {
            const AnimationClip& clip = rig.clips[k];
            std::vector<const AnimationClip::Track*> tracks(rig.nodes.size(), nullptr);
            for (const AnimationClip::Track& track : clip.tracks) {
                if (!track.keys.empty()) tracks[static_cast<std::size_t>(track.node)] = &track;
            }
            Json samplers = Json::array(), channels = Json::array();
            for (std::size_t bone = 0; bone < rig.nodes.size(); ++bone) {
                const int node = ids[bone];
                if (node < 0) continue;
                const std::vector<BonePose> keys = tracks[bone] != nullptr ? tracks[bone]->keys : std::vector<BonePose>{rig.nodes[bone].rest};
                for (std::size_t x = 0; x < 3; ++x) {
                    if (!moves[bone][x]) continue;
                    const auto& part = parts[x];
                    std::vector<float> values;
                    for (const BonePose& p : keys) {
                        const float* v = &p.position.x + part.from;
                        float sign = 1;
                        if (part.width == 4 && !values.empty()) {
                            float same = 0;  // The same turn can be written in two ways.
                            for (std::size_t c = 0; c < 4; ++c) same += v[c] * values[values.size() - 4 + c];
                            sign = same < 0 ? -1.0f : 1.0f;
                        }
                        for (std::size_t c = 0; c < part.width; ++c) values.push_back(v[c] * sign);
                    }
                    const std::vector<std::size_t> keep = needed(values, part.width, 1e-4f);
                    std::vector<float> times, kept;
                    for (const std::size_t i : keep) {
                        times.push_back(std::min(static_cast<float>(i) / AnimationClip::kRate, clip.duration));
                        kept.insert(kept.end(), values.begin() + static_cast<std::ptrdiff_t>(i * part.width), values.begin() + static_cast<std::ptrdiff_t>((i + 1) * part.width));
                    }
                    const int in = accessor(view(times.data(), times.size() * 4, 0), kFloat, times.size(), "SCALAR");
                    doc["accessors"].back()["min"] = {times.front()};
                    doc["accessors"].back()["max"] = {times.back()};
                    const int out = accessor(view(kept.data(), kept.size() * 4, 0), kFloat, times.size(), part.shape);
                    channels.push_back({{"sampler", samplers.size()}, {"target", {{"node", node}, {"path", part.path}}}});
                    samplers.push_back({{"input", in}, {"output", out}, {"interpolation", "LINEAR"}});
                }
            }
            if (channels.empty()) continue;
            // Two of the same kind move in one clip, or there would be one of each name for each of them.
            const auto known = animations.find({&rig, k});
            if (known == animations.end()) {
                animations[{&rig, k}] = static_cast<int>(doc["animations"].size());
                doc["animations"].push_back({{"name", clip.name}, {"samplers", std::move(samplers)}, {"channels", std::move(channels)}});
                ++report.clips;
                continue;
            }
            Json& there = doc["animations"][static_cast<std::size_t>(known->second)];
            const std::size_t before = there["samplers"].size();
            for (Json& c : channels) {
                c["sampler"] = c["sampler"].get<std::size_t>() + before;
                there["channels"].push_back(std::move(c));
            }
            for (Json& x : samplers) there["samplers"].push_back(std::move(x));
        }
    }

    // -1 if there is nothing to see in it.
    int node(Entity e, bool top) {
        if (!scene.info(e).active) return -1;
        const Transform& t = scene.transform(e);
        Json out = {{"name", scene.info(e).name}};
        int shown = -1;
        Json children = Json::array();
        if (const Rig* rig = rigOf(e); rig != nullptr && holdsSkin(e)) {
            children = skeleton(e, *rig);
            clips(e, *rig);
        }
        if (const MeshRenderer* r = scene.get<MeshRenderer>(e); r != nullptr && r->visible) {
            const int id = assets.mesh(r->mesh);
            bool skinned = false;
            const Entity owner = AnimationSystem::animatorOf(scene, e);
            shown = mesh(id, assets.material(r->material), owner, skinned);
            if (skinned && shown >= 0) {
                if (const Rig* rig = owner != kNoEntity && bones.count(owner) != 0 ? rigOf(owner) : nullptr) out["skin"] = skin(owner, *rig, jointsOf[id]);
                else notes.insert("a mesh with bones but without the Animator that moves them stands as it was modeled");
            }
            if (shown >= 0) {
                out["mesh"] = shown;
                ++report.objects;
                report.triangles += assets.meshes()[static_cast<std::size_t>(id)].lods[0].indexCount / 3;
            }
        }
        if (scene.get<BoneAttachment>(e) != nullptr) notes.insert("objects that hang on bones stand where they are now");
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
    for (const char* list : {"nodes", "meshes", "materials", "textures", "images", "accessors", "bufferViews", "extensionsUsed", "skins", "animations"}) w.doc[list] = Json::array();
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
    for (const char* list : {"textures", "images", "extensionsUsed", "skins", "animations"}) {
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
    replaceFile(fresh, file, ec);
    if (ec) return "cannot write " + file.string();
    out.bytes = size;
    out.notes.assign(w.notes.begin(), w.notes.end());
    return {};
}

}  // namespace orange
