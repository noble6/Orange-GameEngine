#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/anim/Animation.h"
#include "engine/assets/MaterialGraph.h"
#include "engine/assets/TextureCodec.h"
#include "engine/geometry/PolyMesh.h"
#include "engine/physics/CollisionMesh.h"
#include "engine/terrain/Terrain.h"
#include "engine/scene/Reflect.h"

namespace orange {

class Sculptor;

// 20 bytes: float3 position, octahedral snorm16 normal, half float UV. Tangents come from derivatives.
struct PackedVertex {
    Vec3 position;
    std::int16_t normal[2];
    std::uint16_t uv[2];
};
static_assert(sizeof(PackedVertex) == 20);

struct SourceVertex {
    Vec3 position;
    Vec3 normal;
    Vec2 uv;
    std::uint16_t joints[4] = {0, 0, 0, 0};
    float weights[4] = {0, 0, 0, 0};
};

// Kept apart from PackedVertex, so rigid meshes do not pay for it.
struct SkinVertex {
    std::uint16_t joints[4];
    std::uint8_t weights[4];
};
static_assert(sizeof(SkinVertex) == 12);

// What a shape key does to one vertex. The normal is in steps of 2/511, ten bits per axis.
struct ShapeDelta {
    Vec3 position;
    std::uint32_t normal = 0;
    static ShapeDelta of(const Vec3& position, const Vec3& normal);
};
static_assert(sizeof(ShapeDelta) == 16);

// The shape keys of a mesh, in Blender's words. Elsewhere they are called blend shapes or morph targets.
struct MeshShapes {
    std::vector<std::string> names;
    std::vector<float> rest;         // How much of each there is unless something else says so.
    std::vector<ShapeDelta> deltas;  // All vertices for the first one, then for the next.
    int source = -1;                 // Which mesh of the file this is, for its clips.
};

constexpr int kMaxLods = 5;

struct MeshLod {
    std::uint32_t firstIndex = 0;
    std::uint32_t indexCount = 0;
    float error = 0.0f;  // Object space deviation from the full mesh.
};

struct MeshAsset {
    std::string name;
    std::vector<PackedVertex> vertices;
    std::vector<SkinVertex> skin;  // Empty for rigid meshes, otherwise one per vertex.
    std::vector<std::uint32_t> indices;
    std::vector<MeshLod> lods;
    MeshShapes shapes;
    Vec3 boundsMin{};
    Vec3 boundsMax{};
    Vec3 center{};
    float radius = 0.0f;
    float uvDensity = 0.0f;  // Texture repeats per meter where the texture is stretched most. 0 if unknown.
    int indicesOf = -1;  // Another mesh with the same indices, which is not stored again on the GPU.
};

// A picture on disk whose mips can be read one by one.
struct TextureFile {
    std::filesystem::path path;
    OgtHeader header;
    std::uint64_t bytes(std::uint32_t firstMip, std::uint32_t count) const { return mipOffset(header, firstMip + count) - mipOffset(header, firstMip); }
    bool read(std::uint32_t firstMip, std::uint32_t count, void* out) const;  // That many bytes.
    bool read(std::uint32_t firstMip, std::uint32_t count, std::vector<std::uint8_t>& out) const {
        out.resize(bytes(firstMip, count));
        return read(firstMip, count, out.data());
    }
};

struct TextureAsset {
    std::string name;
    bool srgb = true;
    std::uint32_t width = 1;
    std::uint32_t height = 1;
    std::uint32_t mips = 1;
    std::uint32_t blockFormat = 0;  // 0 = RGBA8, otherwise 4, 5 or 7 for BC4/BC5/BC7.
    std::uint32_t top = 0;          // First mip in data. The larger ones are in the file.
    std::vector<std::uint8_t> data;
    std::shared_ptr<const TextureFile> file;
    bool pending = false;           // Being imported, there is nothing to show yet.
    std::uint64_t version = 0;      // Changes with the contents.
    std::filesystem::file_time_type modified{};
};

struct MaterialAsset {
    std::string name;
    Vec4 baseColor{0.8f, 0.8f, 0.8f, 1.0f};
    float metallic = 0.0f;
    float roughness = 0.6f;
    Vec3 emissive{1.0f, 1.0f, 1.0f};
    float emissiveStrength = 0.0f;
    std::string albedoMap;
    std::string normalMap;
    std::string ormMap;
    std::string emissiveMap;
    float normalStrength = 1.0f;
    float uvScale = 1.0f;
    bool worldUv = false;
    bool transparent = false;
    float alphaCut = 0;  // Above 0: nothing is drawn where the base color has less alpha.
    bool twoSided = false;
    float grassHeight = 0;  // Grows where a terrain is painted with this material.
    float grassDensity = 0.6f;
    float grassWidth = 0.02f;
    Vec3 grassColor{0.36f, 0.5f, 0.16f};
    // Terrain, made by TerrainSystem. baseColor then maps world x and z into the weights.
    bool terrain = false;
    int weights = 0;
    int layers[4] = {0, 0, 0, 0};
    MaterialGraph graph;  // Made of nodes, if there are any. Set it with setGraph().
    std::shared_ptr<const MaterialProgram> program;
    void setGraph(MaterialGraph g);
    std::filesystem::file_time_type modified{};

    template <class V>
    void reflect(V& v) {
        v.field("baseColor", baseColor, kind(FieldKind::Color));
        v.field("metallic", metallic, range(0.0f, 1.0f, 0.005f));
        v.field("roughness", roughness, range(0.0f, 1.0f, 0.005f));
        v.field("emissive", emissive, kind(FieldKind::Color));
        v.field("emissiveStrength", emissiveStrength, range(0.0f, 1000.0f, 0.05f));
        v.field("albedoMap", albedoMap, kind(FieldKind::Texture));
        v.field("normalMap", normalMap, kind(FieldKind::Texture));
        v.field("ormMap", ormMap, kind(FieldKind::Texture, "R = occlusion, G = roughness, B = metallic"));
        v.field("emissiveMap", emissiveMap, kind(FieldKind::Texture, "Multiplied with the emissive color"));
        v.field("normalStrength", normalStrength, range(0.0f, 4.0f, 0.01f));
        v.field("uvScale", uvScale, range(0.001f, 1000.0f, 0.01f));
        v.field("worldUv", worldUv, range(0, 0, 0, "Project textures from world space, handy for scaled boxes"));
        v.field("transparent", transparent, range(0, 0, 0, "Sorted alpha blending using the base color alpha"));
        v.field("alphaCut", alphaCut, range(0.0f, 1.0f, 0.005f, "Cuts holes where the base color has less alpha than this. For leaves and fences. 0 turns it off"));
        v.field("twoSided", twoSided, range(0, 0, 0, "Draws the back as well. For cloth, leaves and paper"));
        v.field("grassHeight", grassHeight, range(0.0f, 4.0f, 0.005f, "In meters. Grass grows where a terrain is painted with this material"));
        v.field("grassDensity", grassDensity, range(0.0f, 1.0f, 0.005f, "1 is 192 blades per square meter"));
        v.field("grassWidth", grassWidth, range(0.005f, 0.5f, 0.0005f));
        v.field("grassColor", grassColor, kind(FieldKind::Color));
    }
};

// CPU side asset store. Names are project relative paths, or "builtin:..." for generated assets.
// The renderer watches the version counters and uploads what is new.
class AssetLibrary {
public:
    AssetLibrary();

    void setRoot(const std::filesystem::path& root);
    const std::filesystem::path& root() const { return root_; }
    std::filesystem::path resolve(const std::string& name) const { return root_ / name; }

    int mesh(const std::string& name);
    // Pictures are loaded in the background. Until then they are pending, or show a small version.
    int texture(const std::string& name, bool srgb, bool normal = false);
    int thumbnail(const std::string& name);  // At most 160 texels wide.
    bool collect();  // Takes over what was loaded in the background. True if there was something.
    void finish();   // Waits until nothing is pending.
    int loading() const;
    std::uint64_t textureBytes(int id) const;  // With all mips.
    bool compress = true;  // Block compression for imported pictures. Off for a GPU that cannot read it.
    // Puts everything that was imported for this project into a folder of it, for games that are given away.
    int shipCache(const std::filesystem::path& project);
    int material(const std::string& name);
    const CollisionMesh* collision(const std::string& mesh);  // Built on first use. Null if the mesh is missing.
    const Rig* rig(const std::string& name);  // By model file. Null if it has no skeleton or clips.

    const AnimGraph* animGraph(const std::string& name);  // By .anim file. Null if it cannot be read.
    AnimGraph* setAnimGraph(const std::string& name, AnimGraph graph);  // Replaces it for every user, unsaved.

    TerrainAsset* terrain(const std::string& name);  // By .terrain file. Null if it cannot be read.
    // Call after changing heights or weights of these points.
    void terrainChanged(TerrainAsset& t, const TerrainRect& rect, bool heights, bool weights);
    bool saveTerrain(const std::string& name);
    void reloadTerrain(const std::string& name);  // Forgets unsaved edits.
    bool restoreTerrain(const std::string& name, const std::filesystem::path& from);  // Unsaved edits from another file.

    static bool isShape(const std::string& name);  // Ends in .shape, without naming a part of it.
    ShapeAsset* shape(const std::string& name);    // By .shape file. Null if it cannot be read.
    // Call after changing it. Without detail it takes no time to speak of, but every distance shows all of it.
    void shapeChanged(ShapeAsset& s, bool detail = true);
    void clipsChanged(ShapeAsset& s);  // The same if only its clips did.
    // Shows a shape as a Sculptor has it, and what a touch changed.
    void showSculpture(ShapeAsset& s, Sculptor& sculptor);
    void sculpted(ShapeAsset& s, Sculptor& sculptor);
    // Everything that is made or changed by the program goes in here, until saveShape().
    ShapeAsset* putShape(const std::string& name, PolyMesh mesh, std::vector<std::string> materials = {}, ShapeBones bones = {});  // New or in place, unsaved.
    bool saveShape(const std::string& name);
    void reloadShape(const std::string& name);  // Forgets unsaved edits.
    bool restoreShape(const std::string& name, const std::filesystem::path& from);
    void renameShapes(const std::function<std::string(const std::string&)>& rename);  // Files that moved, and materials on them.
    std::uint64_t shapeVersion = 1;  // Counts changes of materials and of how many parts there are.
    int setMaterial(MaterialAsset material);  // Adds it or replaces the one of that name.
    std::vector<int>& changedMeshes() { return changedMeshes_; }

    const std::vector<MeshAsset>& meshes() const { return meshes_; }
    const std::vector<TextureAsset>& textures() const { return textures_; }
    std::vector<MaterialAsset>& materials() { return materials_; }
    std::vector<int>& changedTextures() { return changedTextures_; }

    void touchMaterials() { ++materialVersion; }
    void setMaterialGraph(int material, MaterialGraph graph);
    bool saveMaterial(const std::string& name);

    // Turns an .obj, .gltf or .glb file into prefab JSON that references its meshes and materials.
    Json importModel(const std::string& path);
    // The file of a picture as it is, or of one inside a model. False for those that are computed.
    bool picture(const std::string& name, std::vector<std::uint8_t>& bytes) const;

    // Models that can be loaded, by their ending.
    static bool isModel(const std::string& name);

    // Reloads materials, textures and models whose files changed on disk. Returns true if anything did. Models have
    // to wait while a game runs, as its physics uses their shapes.
    bool pollChanges(bool models = true);

    // Another shape for a mesh. Everything that uses it follows.
    void replaceMesh(int id, MeshAsset mesh);

    static bool generateFoliage(const std::string& name, MeshAsset& mesh);
    // A mesh that the engine made, unless there is one of that name.
    void keepMesh(const std::string& name, std::vector<SourceVertex> vertices, std::vector<std::uint32_t> indices);
    static const std::vector<const char*>& builtinMeshes();
    static const std::vector<const char*>& builtinTextures();

    std::uint64_t materialVersion = 1;
    std::uint64_t textureArrivals = 0;  // How many of those were only a picture that finished loading.
    std::uint64_t modelVersion = 1;  // Counts model files that were read again.
    std::uint64_t meshVersion = 1;  // Counts meshes that changed in place.

    // Exposed for tests and tools.
    // For a skinned mesh, pivots says where each joint is while the mesh is at rest. Detail levels then keep what
    // is needed to bend.
    static MeshAsset buildMesh(std::string name, std::vector<SourceVertex> vertices, std::vector<std::uint32_t> indices, const std::vector<Vec3>* pivots = nullptr, const std::vector<ShapeDelta>& shapes = {}, bool detail = true);
    // Every shape key that this entity shows, itself or through the parts of it, as a fresh component has them.
    ShapeKeys shapeKeys(Scene& scene, Entity e);
    static PackedVertex pack(const SourceVertex& v);
    static bool rayMesh(const MeshAsset& mesh, const Vec3& origin, const Vec3& direction, float& distance, Vec3* normal = nullptr);

private:
    int addMesh(MeshAsset&& mesh);
    int addMaterial(MaterialAsset&& material);
    int putMaterial(MaterialAsset&& material);  // Takes the place of one with the same name.
    int putMesh(MeshAsset&& mesh);
    int addTexture(TextureAsset&& texture);
    bool loadModelFile(const std::string& path);
    bool readMeshes(const std::string& path, std::uint64_t key, std::vector<MeshAsset>& out);
    void writeMeshes(const std::string& path, std::uint64_t key, const std::vector<MeshAsset>& meshes);
    std::unordered_map<std::string, std::filesystem::path> modelBlobs_;  // Where finished meshes of a model are kept.
    bool loadTextureFile(TextureAsset& texture);
    void importTexture(int id, const std::string& use);
    struct Inbox;
    std::shared_ptr<Inbox> inbox_;
    std::uint64_t textureVersion_ = 0;
    bool loadMaterialFile(MaterialAsset& material);

    std::filesystem::path root_ = ".";
    std::vector<MeshAsset> meshes_;
    std::vector<TextureAsset> textures_;
    std::vector<MaterialAsset> materials_;
    std::vector<int> changedTextures_;
    std::vector<int> changedMeshes_;
    bool loadTerrainFile(TerrainAsset& t, const std::filesystem::path& from = {});
    std::unordered_map<std::string, std::unique_ptr<TerrainAsset>> terrains_;
    void meshEdited(int id);
    const Rig* bonesOf(ShapeAsset& s);  // Brings its rig up to date. Null without bones.
    static std::vector<Vec3> reachOf(const ShapeAsset& s, const Rig& rig);
    std::unordered_map<std::string, std::unique_ptr<ShapeAsset>> shapes_;
    std::unordered_map<std::string, int> meshIds_;
    std::unordered_map<std::string, int> textureIds_;
    std::unordered_map<std::string, int> materialIds_;
    std::unordered_map<std::string, Json> models_;
    struct ModelFile {
        std::filesystem::file_time_type modified{};
        std::vector<std::string> meshes;
    };
    std::unordered_map<std::string, ModelFile> modelFiles_;
    std::unordered_map<std::string, std::unique_ptr<Rig>> rigs_;
    struct GraphFile {
        std::unique_ptr<AnimGraph> graph;
        std::filesystem::file_time_type modified{};
    };
    bool loadGraphFile(const std::string& name, GraphFile& file);
    std::unordered_map<std::string, GraphFile> graphs_;
    std::uint64_t graphVersion_ = 0;
    std::unordered_map<int, std::unique_ptr<CollisionMesh>> collision_;
    std::vector<std::unique_ptr<CollisionMesh>> oldCollision_;  // Bodies may still point to them.
};

}  // namespace orange
