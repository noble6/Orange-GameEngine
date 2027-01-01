#pragma once

#include <array>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/assets/AssetLibrary.h"
#include "engine/fx/ParticleSystem.h"
#include "engine/graphics/RenderGraph.h"
#include "engine/render/VulkanContext.h"
#include "engine/runtime/World.h"

namespace orange {

// Written by the culling shader. After it follow two numbers per material, see TextureStreaming.cpp.
struct GpuStats {
    std::uint32_t drawnEarly, drawnLate, frustumCulled, occluded, shadowInstances, triangles, shadowTriangles, lightRefs;
    std::uint32_t lodCounts[kMaxLods];
};

enum class DebugView { Lit, Albedo, Normals, Material, Occlusion, Lights, Cascades, Lods, Overdraw, Bounce, Count };
extern const char* const kDebugViewNames[static_cast<int>(DebugView::Count)];

struct PipelineDesc;

struct RenderSettings {
    bool linkNodes = true;         // Makes a shader for each graph of nodes. Without, its steps are read one by one.
    bool shadows = true;
    bool ambientOcclusion = true;
    bool bounceLight = true;       // Light that surfaces pass on to each other, from probes around the camera.
    bool fineBounces = true;       // The same for things that are too small for the probes, from what is on screen. Needs temporal.
    bool reflections = true;       // Smooth surfaces mirror what is on screen. Needs temporal.
    bool bloom = true;
    bool antialiasing = true;
    bool airLight = true;
    bool decals = true;
    bool water = true;
    bool lens = true;              // Depth of field and motion blur of the camera.
    bool grass = true;
    float grassDistance = 90.0f;
    float grassDensity = 1.0f;
    bool temporal = true;          // Smooth edges over several frames, and rebuild full resolution below render scale 1.
    bool fog = true;
    bool occlusionCulling = true;
    bool frustumFreeze = false;  // Keep culling from the old camera, to look at what was culled.
    float renderScale = 1.0f;
    bool dynamicResolution = false;  // Lower the scale while the GPU is over budget. Needs temporal.
    float minimumScale = 0.5f;
    float lodPixelError = 1.0f;
    int forcedLod = -1;
    int shadowResolution = 2048;
    bool shadowCaching = true;     // Keep sun shadow cascades until something in them changes.
    bool localShadows = true;      // Point and spot lights.
    int localShadowUpdates = 8;    // Most cached shadow views redrawn per frame.
    bool textureStreaming = true;  // Only the mips that somebody can see are in memory.
    int textureMemory = 0;         // In MB. 0 takes a third of what the GPU has.
    float budgetMs = 16.67f;
    DebugView view = DebugView::Lit;

    void loadEnvironment();  // The TPS_* variables documented in the README.

    // What a project stores as its quality settings.
    template <class V>
    void reflect(V& v) {
        v.field("shadows", shadows);
        v.field("localShadows", localShadows);
        v.field("ambientOcclusion", ambientOcclusion);
        v.field("bounceLight", bounceLight);
        v.field("fineBounces", fineBounces);
        v.field("reflections", reflections);
        v.field("bloom", bloom);
        v.field("antialiasing", antialiasing);
        v.field("airLight", airLight);
        v.field("lens", lens);
        v.field("decals", decals);
        v.field("water", water);
        v.field("grass", grass);
        v.field("grassDistance", grassDistance, range(10.0f, 400.0f));
        v.field("grassDensity", grassDensity, range(0.05f, 1.0f));
        v.field("temporal", temporal);
        v.field("fog", fog);
        v.field("renderScale", renderScale, range(0.25f, 2.0f));
        v.field("dynamicResolution", dynamicResolution);
        v.field("minimumScale", minimumScale, range(0.25f, 1.0f));
        v.field("lodPixelError", lodPixelError, range(0.25f, 16.0f));
        v.field("shadowResolution", shadowResolution);
        v.field("localShadowUpdates", localShadowUpdates);
        v.field("textureStreaming", textureStreaming);
        v.field("textureMemory", textureMemory, range(0, 65536, 16));
        v.field("budgetMs", budgetMs, range(0.5f, 100.0f));
    }
    void load(const Json& json);
    Json save();
};

struct PassTiming {
    std::string name;
    double gpuMs = 0.0;
    double smoothMs = 0.0;
};

// Every number here is read back from the GPU or measured, none are estimates.
struct RenderStats {
    std::uint32_t instances = 0;
    std::uint32_t drawnEarly = 0;
    std::uint32_t drawnLate = 0;
    std::uint32_t frustumCulled = 0;
    std::uint32_t occluded = 0;
    std::uint32_t shadowInstances = 0;
    std::uint32_t triangles = 0;
    std::uint32_t shadowTriangles = 0;
    std::uint32_t lightReferences = 0;
    std::uint32_t lodCounts[kMaxLods] = {};
    std::uint32_t lights = 0;
    std::uint32_t localShadowViews = 0;    // Cached views in use, six per point light.
    std::uint32_t localShadowsDrawn = 0;   // Views redrawn this frame.
    std::uint32_t particles = 0;
    std::uint32_t animated = 0;  // Skeletons posed this frame.
    std::uint32_t meshBatches = 0;
    std::uint64_t shadedPixels = 0;  // Fragment shader runs in the lighting pass.
    std::uint64_t screenPixels = 0;
    std::uint64_t sceneTriangles = 0;  // What a renderer without culling and LODs would submit.
    double gpuMs = 0.0;
    double recordMs = 0.0;
    float renderScale = 1.0f;  // In use, after dynamic resolution.
    double waitMs = 0.0;
    std::uint64_t gpuMemory = 0;
    std::uint64_t textureBytes = 0;        // In GPU memory now.
    std::uint64_t textureBytesWanted = 0;  // For everything in view at full sharpness.
    std::uint64_t textureBytesAll = 0;     // Without streaming.
    std::uint64_t textureBudget = 0;
    std::uint32_t texturesLoading = 0;
    std::uint32_t textureBias = 0;         // Mips given up to stay in the budget.
};

struct RenderView {
    CameraView camera;
    bool grid = false;
    const std::vector<Entity>* selection = nullptr;
    const LineList* lines = nullptr;
    const LineList* editorLines = nullptr;
};

class SceneRenderer {
public:
    bool initialize(VulkanContext& context, AssetLibrary& assets, const std::string& shaderDirectory);
    void shutdown();
    void resize(std::uint32_t width, std::uint32_t height);
    void render(VkCommandBuffer cmd, World& world, const RenderView& view);
    // Must be called when the World's scene object was replaced or reloaded.
    void invalidateScene() { poolVersion_ = 0; }
    bool instancesMatch(World& world);  // For tests: what was updated piece by piece equals what is built from scratch.
    bool reloadShaders();

    VkImageView output() const { return images_[Ldr].view; }
    const GpuImage& outputImage() const { return images_[Ldr]; }
    std::uint32_t outputVersion() const { return outputVersion_; }
    VkImageView textureView(int id);  // For the interface. From then on it is kept in full size.
    std::uint32_t textureTop(int id) const { return id >= 0 && id < static_cast<int>(streams_.size()) ? streams_[static_cast<std::size_t>(id)].top : 0; }
    bool waitForAssets = false;       // Never show anything that is still loading. For pictures and tests.
    VkSampler sampler() const { return linearRepeat_; }

    const RenderStats& stats() const { return stats_; }
    const std::vector<PassTiming>& timings() const { return timings_; }
    const RenderGraph& graph() const { return graph_; }

    static Mat4 viewMatrix(const CameraView& camera);
    static Mat4 projectionMatrix(const CameraView& camera, float aspect);

    RenderSettings settings;

private:
    enum ImageId { Depth, HiZ, Shadow, ShadowAtlas, AoRaw, Ao, Hdr, Bloom, Selection, Ldr, Velocity, Resolved, History, SunView, SunViewDepth, BounceVolume, AirNow, AirPast, AirSum, Behind, Lens, LensHalf, LensMotion, LensSoft, ImageCount };
    enum BufferId { Instances, Meshes, Materials, Lights, Visible, DrawArgs, Visibility, Clusters, Stats, BounceCells, Exposure, Decals, Waters, Blades, GrassArgs, GrassPlan, Ground, GrassArgsTemplate, Particles, ParticleOrder, ParticleBirths, ParticleLooks, Programs, Palettes, ShadowViews, PastRows, PastPalettes, Lines, ArgsTemplate, StatsReadback, GlobalsBuffer, BufferCount };
    enum PipelineId {
        CullPipe, HizPipe, ClusterPipe, SsaoPipe, TemporalPipe, BouncePipe, BouncePublishPipe, BloomPipe, GrassPlacePipe, AirPipe, AirSumPipe, ExposurePipe, LensPipe, ParticlePlacePipe,
        DepthPipe, SkinDepthPipe, ShadowPipe, SkinShadowPipe, LocalShadowPipe, SkinLocalShadowPipe,
        LightingPipe, SkinLightingPipe, LampLightingPipe, SkinLampLightingPipe, VelocityPipe, SkinVelocityPipe, SunViewPipe, SkinSunViewPipe, VoxelPipe, SkinVoxelPipe, OverdrawPipe, SkyPipe, TransparentPipe,
        ThinDepthPipe, ThinShadowPipe, ThinLocalShadowPipe, ThinLightingPipe, ThinLampLightingPipe, ThinVelocityPipe, ThinSunViewPipe, ThinTransparentPipe,
        NodesDepthPipe, NodesShadowPipe, NodesLocalShadowPipe, NodesLightingPipe, NodesLampLightingPipe, NodesTransparentPipe, ParticlePipe, WaterPipe, MaskPipe, PostPipe, GridPipe, LinePipe,
        GrassDepthPipe, GrassPipe, GrassLampPipe, PipelineCount
    };
    static constexpr int kNodePipes = 6;  // From NodesDepthPipe on.
    // A shader made for one graph.
    struct GraphShader {
        std::string key;
        std::vector<MaterialProgram::Word> words, alpha;
        std::array<VkPipeline, kNodePipes> pipes{};
        std::uint32_t asked = 0;
        int building = 0;
        std::uint64_t seen = 0;
    };
    struct GraphInbox {
        struct Item {
            int shader, pipe;
            std::uint32_t round;
            VkPipeline pipeline;
        };
        std::mutex mutex;
        std::condition_variable idle;
        std::vector<Item> done;
        int working = 0;
    };
    // What the GPU takes for a mesh of its own, see nodeRow().
    struct NodeRow {
        enum Kind { Solid, TwoSided, Holes };
        std::uint32_t mesh;
        int shader;
        Kind kind;
        std::uint32_t count;
    };
    struct Frame {
        GpuBuffer buffers[BufferCount];  // Host visible, one set per frame in flight.
        VkDescriptorSet set = VK_NULL_HANDLE;
        std::uint32_t texturesWritten = 0;
        std::uint32_t wishes = 0;  // Materials the shader reported on.
        std::vector<std::uint8_t> dirtyChunks;
        bool instancesStale = true;
        VkQueryPool timestamps = VK_NULL_HANDLE;
        VkQueryPool pixelQuery = VK_NULL_HANDLE;
        std::vector<std::string> timedPasses;
        bool pending = false;
        bool pixelsPending = false;
        std::uint64_t materialVersion = 0;
        std::size_t meshCount = 0;
        std::uint64_t nodeRowsVersion = 0;
        std::uint64_t meshVersion = 0;
        std::uint64_t screenPixels = 0;
        const void* groundOf = nullptr;
        std::uint64_t groundVersion = 0;
    };
    struct Push {
        std::uint32_t mode = 0;
        std::uint32_t pass = 0;
        std::uint32_t argsBase = 0;
        std::uint32_t direct = 0;
        float data[4] = {};
        float data2[4] = {};
    };
    struct Track {
        RenderResourceState state = RenderResourceState::Undefined;
        VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    };
    struct GpuMaterial {
        float baseColor[4];
        float emissive[4];
        float params[4];
        std::uint32_t maps[4];
        float grassColor[4];
    };
    struct GpuInstance {
        float rows[12];
        std::uint32_t mesh;
        std::uint32_t material;
        std::uint32_t flags;
        std::uint32_t palette;
    };

    bool createPipelines(std::array<VkPipeline, PipelineCount>& out);
    std::vector<std::uint32_t> readShader(const std::string& name) const;
    VkShaderModule makeShader(const std::vector<std::uint32_t>& code) const;
    VkPipeline makeGraphics(const PipelineDesc& desc, VkShaderModule vert, VkShaderModule frag) const;
    static PipelineDesc nodesPipeline(int which);
    int graphShader(const MaterialProgram& program);
    void buildGraphShader(int id, std::uint32_t pipes);
    void collectGraphShaders(bool wait);
    void dropGraphShaders();
    VkPipeline nodesPipe(int shader, int which) const;
    void createTargets();
    void createShadowMap();
    bool ensure(GpuBuffer& buffer, VkDeviceSize size, VkBufferUsageFlags usage, bool host, bool readback = false);
    void uploadMeshes();
    void uploadTextures(VkCommandBuffer cmd);
    int uploadTexture(const TextureAsset& asset, GpuImage& image);
    void syncMaterials(Frame& frame);

    // TextureStreaming.cpp
    struct Stream {
        std::uint64_t version = 0;  // Of the asset that is on the GPU.
        std::uint32_t top = 0;      // Largest mip on the GPU.
        std::uint32_t loading = 0;  // Largest mip that is on its way, or the same as top.
        std::uint32_t target = 0;
        float pixels = 0;           // That one repeat covers on screen.
        std::uint64_t seen = 0;
        bool streams = false;
        bool usable = true;
        bool pinned = false;
    };
    struct MaterialMaps {
        std::array<std::uint32_t, 4> maps{};
        std::array<std::uint32_t, 4> maps4{};  // Materials of a terrain.
        float uvScale = 1;
        bool world = false;
        bool terrain = false;
    };
    void packProgram(const MaterialProgram& program, const MaterialAsset& m, GpuMaterial& g, MaterialMaps& maps, std::vector<MaterialProgram::Word>& programs);
    struct StreamInbox;
    void readWishes(const Frame& frame);
    void streamTextures(VkCommandBuffer cmd);
    bool resizeTexture(VkCommandBuffer cmd, std::size_t i, std::uint32_t top, GpuBuffer* staging);
    void stopStreaming();
    std::uint64_t textureBudget() const;
    std::vector<Stream> streams_;
    std::vector<MaterialMaps> materialMaps_;
    std::shared_ptr<StreamInbox> streamInbox_;
    void syncInstances(World& world, Frame& frame);
    std::uint32_t nodeRow(std::uint32_t mesh, int shader, NodeRow::Kind kind);
    std::uint32_t meshOf(std::uint32_t row) const;
    void writeInstance(Scene& scene, std::size_t slot);
    void fillGlobals(World& world, const RenderView& view, Frame& frame);
    void gatherLights(World& world, Frame& frame);
    std::uint32_t gatherDecals(World& world, Frame& frame);
    void gatherWater(World& world, Frame& frame, const Vec3& eye);
    void planGrass(World& world, const RenderView& view, Frame& frame);
    std::vector<std::array<std::uint32_t, 4>> grassPlan_;
    bool air_ = false;       // Fog is lit through the air volume this frame.
    bool adapts_ = false;    // The exposure follows the light.
    bool adapted_ = false;   // It did so in the last frame.
    bool lens_ = false;
    std::uint32_t waters_ = 0;     // Areas of water in view.
    const Water* below_ = nullptr;  // The water that the camera is in.
    double adaptedAt_ = 0;
    bool airValid_ = false;  // The volume holds the last frame.
    std::uint32_t grassJobs_ = 0;  // Groups of places near the camera this frame. 0 when nothing grows.
    std::array<Vec4, 5> cullPlanes_{};
    void planLocalShadows(World& world, const RenderView& view, Frame& frame);
    void createShadowAtlas();
    void noteMoved(std::size_t slot);
    void updateDescriptors(Frame& frame);
    void collectResults(Frame& frame);
    void buildGraph(bool selection, bool hasTransparent);
    void barriersFor(VkCommandBuffer cmd, const CompiledRenderPass& pass);
    void bind(VkCommandBuffer cmd, PipelineId id);
    void push(VkCommandBuffer cmd, const Push& data);
    void pushImages(VkCommandBuffer cmd, bool compute, std::initializer_list<std::tuple<std::uint32_t, VkImageView, VkImageLayout, VkSampler>> sampled, VkImageView storage = VK_NULL_HANDLE);
    void beginPass(VkCommandBuffer cmd, std::uint32_t width, std::uint32_t height, VkImageView color, bool clearColor, VkImageView depth, bool clearDepth, bool depthWrite, bool flip = true, float clearValue = 0.0f);
    void drawBatches(VkCommandBuffer cmd, PipelineId rigid, PipelineId skinned, PipelineId thin, std::uint32_t firstPass, std::uint32_t passes = 1, int nodes = -1);
    void bindGeometry(VkCommandBuffer cmd);
    void dispatchCull(VkCommandBuffer cmd, std::uint32_t mode, std::uint32_t pass, std::uint32_t argsPass);
    std::size_t meshCapacity() const { return meshCapacity_; }

    VulkanContext* vk_ = nullptr;
    AssetLibrary* assets_ = nullptr;
    std::string shaderDirectory_;
    std::array<GpuImage, ImageCount> images_{};
    GpuBuffer shared_[BufferCount];  // GPU only buffers shared by all frames.
    GpuBuffer vertices_;
    GpuBuffer indices_;
    GpuBuffer skins_;
    std::size_t skinCount_ = 0;
    GpuBuffer shapes_;
    std::size_t shapeCount_ = 0;
    std::size_t vertexCount_ = 0;
    std::size_t indexCount_ = 0;
    struct MeshSlot {
        std::uint32_t firstIndex = 0;
        std::int32_t vertexOffset = 0;
        std::int32_t skinDelta = 0;  // Added to a vertex index to find its skin data.
        bool skinned = false;
        std::size_t vertexRoom = 0;  // How much fits at this place.
        std::size_t indexRoom = 0;
        std::size_t skinRoom = 0;
        std::int32_t shapeDelta = 0;  // Added to a vertex index to find what the first shape key does to it.
        std::size_t shapeRoom = 0;
    };
    std::size_t meshWaste_ = 0;  // Bytes that belong to no mesh any more.
    std::vector<MeshSlot> meshSlots_;
    std::size_t meshCapacity_ = 256;
    std::vector<GpuImage> textures_;
    std::array<VkPipeline, PipelineCount> pipelines_{};
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout pushLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool pool_ = VK_NULL_HANDLE;
    VkSampler linearRepeat_ = VK_NULL_HANDLE;
    VkSampler linearClamp_ = VK_NULL_HANDLE;
    VkSampler nearestClamp_ = VK_NULL_HANDLE;
    VkSampler shadowSampler_ = VK_NULL_HANDLE;
    PFN_vkCmdPushDescriptorSetKHR pushDescriptors_ = nullptr;
    std::array<Frame, kFramesInFlight> frames_;

    std::vector<GpuInstance> instances_;
    std::vector<std::uint32_t> perMesh_;
    std::vector<std::uint32_t> thinPerMesh_;  // Of those, how many have holes or two sides.
    std::uint32_t thin_ = 0;
    std::vector<NodeRow> nodeRows_;
    std::uint64_t nodeRowsVersion_ = 1;
    std::vector<int> materialShaders_;  // For each material, -1 if it is not made of nodes.
    std::vector<GraphShader> graphShaders_;
    std::unordered_map<std::string, int> graphShaderIds_;
    std::shared_ptr<GraphInbox> graphInbox_;
    std::uint32_t graphRound_ = 0;
    std::uint32_t passes_ = 0;
    std::vector<std::uint32_t> transparent_;
    std::uint64_t poolVersion_ = 0;
    std::uint64_t hierarchyVersion_ = 0;
    std::uint64_t sceneEpoch_ = 0;
    std::vector<Entity> changed_;
    std::vector<std::uint32_t> skinnedSlots_;  // Shown or not.
    void retractInstance(std::size_t slot);
    void describeInstance(World& world, std::size_t slot);
    bool updateInstances(World& world);
    std::uint64_t paletteLayout_ = 0;
    std::uint64_t instanceMaterialVersion_ = 0;
    std::uint64_t instanceMeshVersion_ = 0;
    std::uint64_t sceneTriangles_ = 0;
    bool resetVisibility_ = true;

    RenderGraph graph_;
    std::uint64_t graphKey_ = ~0ull;
    std::unordered_map<std::string, Track> tracks_;
    std::unordered_map<std::string, int> graphImages_;
    std::unordered_map<std::string, std::function<void(VkCommandBuffer)>> executors_;

    // Where everything was last frame, for motion vectors. By entity, because instance slots get shuffled.
    struct Past {
        Entity entity = kNoEntity;
        float rows[12] = {};
    };
    struct Mover {
        std::uint32_t slot = 0;
        float rows[12] = {};
    };
    void setMoved(std::size_t slot, bool moved);
    std::vector<Past> past_;
    std::vector<Mover> movers_;
    std::vector<std::uint32_t> lastMovers_;
    std::vector<PaletteMatrix> pastPalettes_;
    bool temporal_ = false;       // Active this frame.
    bool historyValid_ = false;
    void adjustResolution();
    float dynamicScale_ = 1.0f;
    double dynamicGpu_ = 0;       // Smoothed GPU time since the last change.
    int dynamicFrames_ = 0;
    double knownPixels_ = 0;      // Measurement at the size before.
    double knownGpu_ = 0;
    std::uint64_t frameNumber_ = 0;
    Mat4 previousViewProj_{};
    Vec3 previousEye_{};
    Vec3 previousForward_{};

    std::vector<ParticleBirth> births_;
    std::vector<ParticleLook> looks_;
    std::uint32_t particles_ = 0;  // At most, see ParticleSystem::write.
    bool sortParticles_ = false;
    Mat4 cullViewProj_{};
    Vec3 cullEye_{};
    float cullScale_ = 1000;  // Pixels per meter one meter away.
    // A sun cascade covers a little more than it needs, so it stays usable while the camera moves inside it.
    struct Cascade {
        Mat4 matrix{};
        Vec4 scale{};
        Vec3 center{};  // In light space.
        Vec3 toSun{};
        float radius = 0;
        int age = 0;    // Frames since it was drawn.
        bool valid = false;
        bool dirty = true;  // A caster in it moved.
        bool draw = false;
    };
    void planSunShadows(const RenderView& view, const Vec3& toSun, float distance, float* splits);
    std::array<Cascade, 4> cascades_{};

    // The probe grid follows the camera in steps. After a change every probe is updated a number of times, an
    // eighth of them per frame. Then it costs nothing until something changes.
    void planBounceLight(const Environment& env, const RenderView& view, const Vec3& toSun, const Vec3& sunColor);
    struct Bounce {
        Mat4 matrix{};
        Mat4 inverse{};
        Vec4 scale{};
        Vec3 corner{};
        float cell = 0;
        float sampleArea = 0;
        Vec3 toSun{};
        Vec3 published{};            // Corner of the grid in the texture.
        std::array<float, 16> light{};  // Sky and sun that the probes were traced with.
        std::uint64_t materials = 0;
        int sweep = 0;               // Times every probe was updated since the last change.
        int phase = 0;
        int age = 0;
        std::uint32_t lamps = 0;     // The first lights of the list, whose light is passed on.
        std::uint64_t lampState = 0;
        int lampAge = 0;
        bool lampsDirty = false;
        bool relight = false;        // Light from lamps on the voxels again.
        bool dirty = true;
        bool valid = false;
        bool enabled = false;
        bool usable = false;         // The texture holds light.
        bool draw = false;           // Build the voxels again.
        bool fresh = false;          // Some probes have no light yet.
        bool gather = false;
    } bounce_;
    bool anyCascade_ = false;
    bool sunShadows_ = false;

    // Local light shadows live in one atlas of equal tiles. A tile keeps its picture until its light or
    // something within the light's range moves.
    struct ShadowTile {
        Entity light = kNoEntity;
        Mat4 wanted{};
        Mat4 drawn{};  // Matrix the current contents were rendered with.
        float texel = 0;
        bool valid = false;
        bool dirty = true;
        std::uint64_t stamp = 0;
    };
    struct ShadowLight {
        int base = 0;
        int count = 0;
        float key[10] = {};
        Vec3 position{};
        float range = 0;
    };
    struct Bounds {
        Vec3 center{};
        float radius = 0;
    };
    std::array<ShadowTile, 64> shadowTiles_{};
    std::unordered_map<Entity, ShadowLight> shadowLights_;
    std::vector<int> shadowUpdates_;
    std::vector<Bounds> movedCasters_;
    std::vector<std::uint32_t> animatedSlots_;
    bool castersChanged_ = true;
    std::uint64_t shadowStamp_ = 0;
    RenderStats stats_;
    std::vector<PassTiming> timings_;
    std::uint32_t width_ = 0;
    std::uint32_t height_ = 0;
    std::uint32_t targetWidth_ = 0;  // Output size. The scene itself may be drawn smaller.
    std::uint32_t targetHeight_ = 0;
    std::uint32_t outputVersion_ = 0;
    std::uint32_t lineCount_ = 0;
    std::uint32_t worldLineCount_ = 0;
};

}  // namespace orange
