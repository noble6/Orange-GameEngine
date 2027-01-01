#include "engine/render/SceneRenderer.h"

#include "engine/core/Jobs.h"
#include "engine/render/GraphLinker.h"

#include <meshoptimizer.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <tuple>
#include <fstream>

#include "engine/core/CpuProfiler.h"
#include "engine/core/Log.h"
#include "engine/water/Water.h"

namespace orange {

const char* const kDebugViewNames[] = {"Lit",           "Albedo",          "Normals", "Roughness / metallic", "Ambient occlusion",
                                       "Light count", "Shadow cascades", "LOD level", "Overdraw", "Bounce light"};

namespace {

constexpr std::uint32_t kCascades = 4;
constexpr std::uint32_t kVelocityPass = 2 + kCascades;
constexpr std::uint32_t kSunViewPass = kVelocityPass + 1;
constexpr std::uint32_t kLocalPass = kSunViewPass + 1;  // Early, late, one per cascade, moving objects, sun view, then local shadow views.
constexpr std::uint32_t kBounceCells = 32;
constexpr std::uint32_t kVoxelCells = 64;
constexpr std::ptrdiff_t kBounceLamps = 256;
constexpr int kBounceSettle = 20;  // Updates of every probe until old light is gone. In a white room that takes long.
constexpr std::uint32_t kSunViewSize = 512;
constexpr VkFormat kSunViewFormat = VK_FORMAT_R32G32B32A32_UINT;
constexpr std::uint32_t kMoved = 4;  // Instance flag, FLAG_MOVED in common.glsl.
constexpr std::uint32_t kMaxLocalUpdates = 16;
constexpr std::uint32_t kPasses = kLocalPass + kMaxLocalUpdates;
constexpr std::uint32_t kAtlasSize = 4096;
constexpr std::uint32_t kTileSize = 512;
constexpr std::uint32_t kMaxTextures = 1024;
constexpr std::uint32_t kMaxTimestamps = 64;
constexpr std::uint32_t kChunk = 256;  // Instances per dirty chunk.
constexpr std::uint32_t kClusterWords = 16 * 9 * 24 * (64 + 16);  // Lamps, then decals.
constexpr std::uint32_t kNoDecals = 8;  // Instance flag.
constexpr std::uint32_t kSkinned = 16;  // Only for the CPU.
constexpr std::uint32_t kShaped = 64;   // FLAG_SHAPED in common.glsl.
constexpr std::uint32_t kThin = 32;     // FLAG_THIN in common.glsl.
constexpr VkFormat kHdrFormat = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
constexpr VkFormat kLdrFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;
constexpr VkFormat kShadowFormat = VK_FORMAT_D16_UNORM;

struct GpuGlobals {
    Mat4 view, proj, viewProj, invViewProj;
    Vec4 frustum[6];
    Mat4 cascade[kCascades + 1];
    Vec4 cascadeScale[kCascades + 1];
    float cascadeSplits[4];
    Vec4 eye, viewport, sunDirection, sunColor, skyTop, skyHorizon, ground, fogColor, fogParams, post, ao, lod, cluster, hiz;
    Mat4 cleanViewProj, previousViewProj, invCleanViewProj;
    Vec4 jitter, target;
    Mat4 bounceInverse;
    Vec4 bounceGrid, bounceParams;
    std::uint32_t counts[4];
    std::uint32_t more[4];
};

struct GpuDecal {
    float rows[12];
    float sphere[4];
    float normal[4];
    float params[4];
    std::uint32_t material[4];
};

struct GpuWater {  // As in water.glsl.
    float rowX[4], rowZ[4], color[4], shape[4], reach[4], more[4];
    Wave waves[kWaves];
};

struct GpuMesh {
    float sphere[4];
    std::uint32_t lodCount;
    std::int32_t vertexOffset;
    std::int32_t skinDelta;
    std::uint32_t skinned;
    std::int32_t shapeDelta;
    std::uint32_t vertexCount;
    std::uint32_t pad[2];
    struct {
        std::uint32_t firstIndex, indexCount;
        float error;
        float uvDensity;
    } lods[kMaxLods];
};

// Cells of the air volume, as in air.comp.
constexpr std::uint32_t kAirX = 160;
constexpr std::uint32_t kAirY = 90;
constexpr std::uint32_t kAirZ = 64;

struct GpuLight {
    float positionRange[4];
    float color[4];
    float direction[4];
    float params[4];
};

struct GpuShadowView {
    Mat4 viewProj;
    float rect[4];
    float params[4];
};


Vec4 color4(const Vec3& c, float w) {
    // Colors are authored in sRGB, lighting happens in linear space.
    const auto lin = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
    return Vec4{lin(c.x), lin(c.y), lin(c.z), w};
}

bool envFlag(const char* name, bool fallback) {
    const char* v = std::getenv(name);
    return v == nullptr || v[0] == '\0' ? fallback : (v[0] != '0' && v[0] != 'n' && v[0] != 'f');
}

constexpr int kSunViewDepthId = 14;  // SceneRenderer::SunViewDepth, checked in initialize().

bool isDepth(int id) {
    return id == 0 || id == 2 || id == 3 || id == kSunViewDepthId;
}

struct StateInfo {
    VkPipelineStageFlags2 stage;
    VkAccessFlags2 access;
    VkImageLayout layout;
};

StateInfo stateInfo(RenderResourceState state, bool depth) {
    switch (state) {
        case RenderResourceState::RenderTarget:
            return {VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        case RenderResourceState::DepthStencilTarget:
            return {VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL};
        case RenderResourceState::DepthStencilRead:
            return {VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_SHADER_READ_BIT, VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL};
        case RenderResourceState::ShaderResource:
            return {VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT, depth ? VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        case RenderResourceState::UnorderedAccess:
            return {VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL};
        case RenderResourceState::TransferSrc:
            return {VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
        case RenderResourceState::TransferDst:
            return {VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL};
        case RenderResourceState::IndirectArgument:
            return {VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT, VK_IMAGE_LAYOUT_GENERAL};
        case RenderResourceState::Undefined:
        case RenderResourceState::Present:
            break;
    }
    return {VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED};
}

void memoryBarrier(VkCommandBuffer cmd, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess) {
    VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask = srcStage;
    b.srcAccessMask = srcAccess;
    b.dstStageMask = dstStage;
    b.dstAccessMask = dstAccess;
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.memoryBarrierCount = 1;
    d.pMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}

std::uint32_t floorPow2(std::uint32_t v) {
    std::uint32_t p = 1;
    while (p * 2 <= v) p *= 2;
    return p;
}

std::uint32_t mipCount(std::uint32_t w, std::uint32_t h) {
    std::uint32_t n = 1;
    while ((std::max(w, h) >> n) > 0) ++n;
    return n;
}

}  // namespace

// Everything about a pipeline that differs between them.
enum class VertexKind { None, Mesh, Line };
enum class Blend { Off, Premultiplied, Alpha, Add };
struct PipelineDesc {
    const char* vert;
    const char* frag;
    VertexKind input = VertexKind::None;
    VkFormat color = VK_FORMAT_UNDEFINED;
    VkFormat depth = VK_FORMAT_UNDEFINED;
    bool depthWrite = false;
    VkCompareOp compare = VK_COMPARE_OP_ALWAYS;
    Blend blend = Blend::Off;
    VkCullModeFlags cull = VK_CULL_MODE_NONE;
    bool shadow = false;
    bool strip = false;
    bool chooseCull = false;  // While recording.
};

void RenderSettings::load(const Json& json) {
    if (!json.is_object()) return;
    JsonReader r{json};
    reflect(r);
    renderScale = std::clamp(renderScale, 0.25f, 2.0f);
    minimumScale = std::clamp(minimumScale, 0.25f, 1.0f);
    lodPixelError = std::clamp(lodPixelError, 0.25f, 16.0f);
    budgetMs = std::clamp(budgetMs, 0.5f, 1000.0f);
    localShadowUpdates = std::clamp(localShadowUpdates, 1, 16);
    shadowResolution = shadowResolution <= 1024 ? 1024 : (shadowResolution <= 2048 ? 2048 : 4096);
}

Json RenderSettings::save() {
    Json json;
    JsonWriter w{json};
    reflect(w);
    return json;
}

void RenderSettings::loadEnvironment() {
    shadows = envFlag("TPS_SHADOWS", shadows);
    ambientOcclusion = envFlag("TPS_SSAO", ambientOcclusion);
    fog = envFlag("TPS_FOG", fog);
    bloom = envFlag("TPS_POST", bloom);
    antialiasing = envFlag("TPS_POST", antialiasing);
    if (const char* v = std::getenv("TPS_TARGET_FRAME_MS"); v != nullptr && std::atof(v) > 0) budgetMs = static_cast<float>(std::atof(v));
}

Mat4 SceneRenderer::viewMatrix(const CameraView& c) {
    return inverse(composeTransform(c.position, c.rotation, Vec3{1, 1, 1}));
}

Mat4 SceneRenderer::projectionMatrix(const CameraView& c, float aspect) {
    return perspectiveReverseZ(radians(c.fov), aspect, c.nearPlane);
}

std::vector<std::uint32_t> SceneRenderer::readShader(const std::string& name) const {
    std::ifstream in(shaderDirectory_ + "/" + name + ".spv", std::ios::binary | std::ios::ate);
    if (!in) {
        ORANGE_ERROR("Shader missing: %s/%s.spv", shaderDirectory_.c_str(), name.c_str());
        return {};
    }
    std::vector<std::uint32_t> code(static_cast<std::size_t>(in.tellg()) / 4);
    in.seekg(0);
    in.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size() * 4));
    if (code.empty() || code[0] != 0x07230203u) {
        ORANGE_ERROR("Shader damaged: %s", name.c_str());
        return {};
    }
    return code;
}

VkShaderModule SceneRenderer::makeShader(const std::vector<std::uint32_t>& code) const {
    if (code.empty()) return VK_NULL_HANDLE;
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = code.size() * 4;
    ci.pCode = code.data();
    VkShaderModule m = VK_NULL_HANDLE;
    vkCreateShaderModule(vk_->device, &ci, nullptr, &m);
    return m;
}

VkPipeline SceneRenderer::makeGraphics(const PipelineDesc& d, VkShaderModule vert, VkShaderModule frag) const {
    VkPipelineShaderStageCreateInfo stages[2]{};
    std::uint32_t stageCount = 0;
    for (const auto& [stage, module] : {std::pair(VK_SHADER_STAGE_VERTEX_BIT, vert), std::pair(VK_SHADER_STAGE_FRAGMENT_BIT, frag)}) {
        if (module == VK_NULL_HANDLE) continue;
        stages[stageCount].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[stageCount].stage = stage;
        stages[stageCount].module = module;
        stages[stageCount++].pName = "main";
    }
    const VkVertexInputBindingDescription binding{0, d.input == VertexKind::Mesh ? static_cast<std::uint32_t>(sizeof(PackedVertex)) : static_cast<std::uint32_t>(sizeof(LineVertex)), VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription meshAttributes[] = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0}, {1, 0, VK_FORMAT_R16G16_SNORM, 12}, {2, 0, VK_FORMAT_R16G16_SFLOAT, 16}};
    const VkVertexInputAttributeDescription lineAttributes[] = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0}, {1, 0, VK_FORMAT_R8G8B8A8_UNORM, 12}};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    if (d.input != VertexKind::None) {
        vi.vertexBindingDescriptionCount = 1;
        vi.pVertexBindingDescriptions = &binding;
        vi.vertexAttributeDescriptionCount = d.input == VertexKind::Mesh ? 3 : 2;
        vi.pVertexAttributeDescriptions = d.input == VertexKind::Mesh ? meshAttributes : lineAttributes;
    }
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = d.input == VertexKind::Line ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : (d.strip ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.cullMode = d.cull;
    rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    if (d.shadow) {
        rs.depthClampEnable = VK_TRUE;  // Casters behind the light's near plane still count.
        rs.depthBiasEnable = VK_TRUE;
        rs.depthBiasConstantFactor = 1.5f;
        rs.depthBiasSlopeFactor = 1.75f;
    }
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = d.depth != VK_FORMAT_UNDEFINED ? VK_TRUE : VK_FALSE;
    ds.depthWriteEnable = d.depthWrite ? VK_TRUE : VK_FALSE;
    ds.depthCompareOp = d.compare;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = 0xF;
    blend.blendEnable = d.blend != Blend::Off ? VK_TRUE : VK_FALSE;
    blend.srcColorBlendFactor = d.blend == Blend::Alpha ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_ONE;
    blend.dstColorBlendFactor = d.blend == Blend::Add ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = d.color != VK_FORMAT_UNDEFINED ? 1 : 0;
    cb.pAttachments = &blend;
    const VkDynamicState dynamics[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = d.chooseCull ? 3 : 2;
    dy.pDynamicStates = dynamics;
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = cb.attachmentCount;
    ri.pColorAttachmentFormats = &d.color;
    ri.depthAttachmentFormat = d.depth;
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
    ci.stageCount = stageCount;
    ci.pStages = stages;
    ci.pVertexInputState = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = &ds;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &dy;
    ci.layout = layout_;
    VkPipeline made = VK_NULL_HANDLE;
    return vkCreateGraphicsPipelines(vk_->device, VK_NULL_HANDLE, 1, &ci, nullptr, &made) == VK_SUCCESS ? made : VK_NULL_HANDLE;
}

bool SceneRenderer::createPipelines(std::array<VkPipeline, PipelineCount>& out) {
    out.fill(VK_NULL_HANDLE);
    std::unordered_map<std::string, VkShaderModule> modules;
    bool ok = true;
    const auto shader = [&](const char* name) {
        auto it = modules.find(name);
        if (it == modules.end()) it = modules.emplace(name, makeShader(readShader(name))).first;
        ok = ok && it->second != VK_NULL_HANDLE;
        return it->second;
    };
    const auto compute = [&](PipelineId id, const char* name) {
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.module = shader(name);
        ci.stage.pName = "main";
        ci.layout = layout_;
        if (ok) ok = vkCreateComputePipelines(vk_->device, VK_NULL_HANDLE, 1, &ci, nullptr, &out[id]) == VK_SUCCESS;
    };
    const auto graphics = [&](PipelineId id, PipelineDesc d) {
        d.chooseCull = id == ThinTransparentPipe || id == NodesTransparentPipe;
        const VkShaderModule vert = shader(d.vert);
        const VkShaderModule frag = d.frag != nullptr ? shader(d.frag) : VK_NULL_HANDLE;
        if (ok) ok = (out[id] = makeGraphics(d, vert, frag)) != VK_NULL_HANDLE;
    };

    compute(CullPipe, "cull.comp");
    compute(HizPipe, "hiz.comp");
    compute(ClusterPipe, "clusters.comp");
    compute(SsaoPipe, "ssao.comp");
    compute(TemporalPipe, "temporal.comp");
    compute(BouncePipe, "bounce.comp");
    compute(BouncePublishPipe, "bounce_publish.comp");
    compute(BloomPipe, "bloom.comp");
    compute(GrassPlacePipe, "grass.comp");
    compute(AirPipe, "air.comp");
    compute(AirSumPipe, "air_sum.comp");
    compute(ExposurePipe, "exposure.comp");
    compute(LensPipe, "lens.comp");
    compute(ParticlePlacePipe, "particles.comp");
    const VkCompareOp closer = VK_COMPARE_OP_GREATER_OR_EQUAL;
    for (const bool skin : {false, true}) {
        graphics(skin ? SkinDepthPipe : DepthPipe, {skin ? "skin_depth.vert" : "mesh_depth.vert", nullptr, VertexKind::Mesh, VK_FORMAT_UNDEFINED, kDepthFormat, true, closer, Blend::Off, VK_CULL_MODE_BACK_BIT});
        graphics(skin ? SkinShadowPipe : ShadowPipe, {skin ? "skin_shadow.vert" : "mesh_shadow.vert", nullptr, VertexKind::Mesh, VK_FORMAT_UNDEFINED, kShadowFormat, true, VK_COMPARE_OP_LESS_OR_EQUAL, Blend::Off, VK_CULL_MODE_NONE, true});
        graphics(skin ? SkinLocalShadowPipe : LocalShadowPipe, {skin ? "skin_local_shadow.vert" : "mesh_local_shadow.vert", nullptr, VertexKind::Mesh, VK_FORMAT_UNDEFINED, kShadowFormat, true, VK_COMPARE_OP_LESS_OR_EQUAL, Blend::Off, VK_CULL_MODE_NONE, true});
        // The depth prepass already resolved visibility, so EQUAL shades every pixel exactly once.
        graphics(skin ? SkinLightingPipe : LightingPipe, {skin ? "skin.vert" : "mesh.vert", "mesh.frag", VertexKind::Mesh, kHdrFormat, kDepthFormat, false, VK_COMPARE_OP_EQUAL, Blend::Off, VK_CULL_MODE_BACK_BIT});
        graphics(skin ? SkinLampLightingPipe : LampLightingPipe, {skin ? "skin.vert" : "mesh.vert", "mesh_lamps.frag", VertexKind::Mesh, kHdrFormat, kDepthFormat, false, VK_COMPARE_OP_EQUAL, Blend::Off, VK_CULL_MODE_BACK_BIT});
    }
    graphics(GrassDepthPipe, {"grass_depth.vert", nullptr, VertexKind::None, VK_FORMAT_UNDEFINED, kDepthFormat, true, closer, Blend::Off, VK_CULL_MODE_NONE, false, true});
    graphics(GrassPipe, {"grass.vert", "grass.frag", VertexKind::None, kHdrFormat, kDepthFormat, false, VK_COMPARE_OP_EQUAL, Blend::Off, VK_CULL_MODE_NONE, false, true});
    graphics(GrassLampPipe, {"grass.vert", "grass_lamps.frag", VertexKind::None, kHdrFormat, kDepthFormat, false, VK_COMPARE_OP_EQUAL, Blend::Off, VK_CULL_MODE_NONE, false, true});
    graphics(VelocityPipe, {"mesh_velocity.vert", "velocity.frag", VertexKind::Mesh, VK_FORMAT_R16G16_SFLOAT, kDepthFormat, false, VK_COMPARE_OP_EQUAL, Blend::Off, VK_CULL_MODE_BACK_BIT});
    graphics(SkinVelocityPipe, {"skin_velocity.vert", "velocity.frag", VertexKind::Mesh, VK_FORMAT_R16G16_SFLOAT, kDepthFormat, false, VK_COMPARE_OP_EQUAL, Blend::Off, VK_CULL_MODE_BACK_BIT});
    graphics(SunViewPipe, {"mesh_sunview.vert", "sunview.frag", VertexKind::Mesh, kSunViewFormat, kShadowFormat, true, VK_COMPARE_OP_LESS_OR_EQUAL, Blend::Off, VK_CULL_MODE_NONE});
    graphics(SkinSunViewPipe, {"skin_sunview.vert", "sunview.frag", VertexKind::Mesh, kSunViewFormat, kShadowFormat, true, VK_COMPARE_OP_LESS_OR_EQUAL, Blend::Off, VK_CULL_MODE_NONE});
    graphics(VoxelPipe, {"mesh_voxel.vert", "voxel.frag", VertexKind::Mesh});
    graphics(SkinVoxelPipe, {"skin_voxel.vert", "voxel.frag", VertexKind::Mesh});
    graphics(OverdrawPipe, {"skin.vert", "mesh_overdraw.frag", VertexKind::Mesh, kHdrFormat, kDepthFormat, false, VK_COMPARE_OP_ALWAYS, Blend::Add, VK_CULL_MODE_BACK_BIT});
    graphics(SkyPipe, {"fullscreen.vert", "sky.frag", VertexKind::None, kHdrFormat, kDepthFormat, false, VK_COMPARE_OP_EQUAL});
    graphics(TransparentPipe, {"skin.vert", "mesh_transparent.frag", VertexKind::Mesh, kHdrFormat, kDepthFormat, false, closer, Blend::Premultiplied, VK_CULL_MODE_BACK_BIT});
    // Cut-outs and things with two sides. One vertex shader for rigid and skinned ones keeps this list short.
    graphics(ThinDepthPipe, {"cut_depth.vert", "cut.frag", VertexKind::Mesh, VK_FORMAT_UNDEFINED, kDepthFormat, true, closer, Blend::Off, VK_CULL_MODE_NONE});
    graphics(ThinShadowPipe, {"cut_shadow.vert", "cut.frag", VertexKind::Mesh, VK_FORMAT_UNDEFINED, kShadowFormat, true, VK_COMPARE_OP_LESS_OR_EQUAL, Blend::Off, VK_CULL_MODE_NONE, true});
    graphics(ThinLocalShadowPipe, {"cut_local_shadow.vert", "cut.frag", VertexKind::Mesh, VK_FORMAT_UNDEFINED, kShadowFormat, true, VK_COMPARE_OP_LESS_OR_EQUAL, Blend::Off, VK_CULL_MODE_NONE, true});
    graphics(ThinLightingPipe, {"skin.vert", "mesh_thin.frag", VertexKind::Mesh, kHdrFormat, kDepthFormat, false, VK_COMPARE_OP_EQUAL, Blend::Off, VK_CULL_MODE_NONE});
    graphics(ThinLampLightingPipe, {"skin.vert", "mesh_thin_lamps.frag", VertexKind::Mesh, kHdrFormat, kDepthFormat, false, VK_COMPARE_OP_EQUAL, Blend::Off, VK_CULL_MODE_NONE});
    graphics(ThinVelocityPipe, {"skin_velocity.vert", "velocity.frag", VertexKind::Mesh, VK_FORMAT_R16G16_SFLOAT, kDepthFormat, false, VK_COMPARE_OP_EQUAL, Blend::Off, VK_CULL_MODE_NONE});
    graphics(ThinSunViewPipe, {"skin_sunview.vert", "sunview_cut.frag", VertexKind::Mesh, kSunViewFormat, kShadowFormat, true, VK_COMPARE_OP_LESS_OR_EQUAL, Blend::Off, VK_CULL_MODE_NONE});
    graphics(ThinTransparentPipe, {"skin.vert", "mesh_thin_transparent.frag", VertexKind::Mesh, kHdrFormat, kDepthFormat, false, closer, Blend::Premultiplied, VK_CULL_MODE_NONE});
    for (int i = 0; i < kNodePipes; ++i) graphics(static_cast<PipelineId>(NodesDepthPipe + i), nodesPipeline(i));
    graphics(WaterPipe, {"water.vert", "water.frag", VertexKind::None, kHdrFormat, kDepthFormat, false, closer, Blend::Off, VK_CULL_MODE_NONE});
    graphics(ParticlePipe, {"particle.vert", "particle.frag", VertexKind::None, kHdrFormat, kDepthFormat, false, closer, Blend::Premultiplied});
    graphics(MaskPipe, {"mask.vert", "mask.frag", VertexKind::Mesh, VK_FORMAT_R8_UNORM, VK_FORMAT_UNDEFINED, false, VK_COMPARE_OP_ALWAYS, Blend::Off, VK_CULL_MODE_NONE});
    graphics(PostPipe, {"fullscreen.vert", "post.frag", VertexKind::None, kLdrFormat});
    graphics(GridPipe, {"fullscreen.vert", "grid.frag", VertexKind::None, kLdrFormat, VK_FORMAT_UNDEFINED, false, closer, Blend::Alpha});
    graphics(LinePipe, {"line.vert", "line.frag", VertexKind::Line, kLdrFormat, VK_FORMAT_UNDEFINED, false, closer, Blend::Alpha});

    for (const auto& [name, m] : modules) vkDestroyShaderModule(vk_->device, m, nullptr);
    if (!ok) {
        for (VkPipeline& p : out) {
            if (p != VK_NULL_HANDLE) vkDestroyPipeline(vk_->device, p, nullptr);
            p = VK_NULL_HANDLE;
        }
    }
    return ok;
}

// What draws materials made of nodes, in the order of NodesDepthPipe and those after it.
PipelineDesc SceneRenderer::nodesPipeline(int which) {
    const VkCompareOp closer = VK_COMPARE_OP_GREATER_OR_EQUAL;
    switch (which) {
        case 0: return {"nodes_depth.vert", "nodes_cut.frag", VertexKind::Mesh, VK_FORMAT_UNDEFINED, kDepthFormat, true, closer};
        case 1: return {"nodes_shadow.vert", "nodes_cut.frag", VertexKind::Mesh, VK_FORMAT_UNDEFINED, kShadowFormat, true, VK_COMPARE_OP_LESS_OR_EQUAL, Blend::Off, VK_CULL_MODE_NONE, true};
        case 2: return {"nodes_local_shadow.vert", "nodes_cut.frag", VertexKind::Mesh, VK_FORMAT_UNDEFINED, kShadowFormat, true, VK_COMPARE_OP_LESS_OR_EQUAL, Blend::Off, VK_CULL_MODE_NONE, true};
        case 3: return {"skin.vert", "nodes.frag", VertexKind::Mesh, kHdrFormat, kDepthFormat, false, VK_COMPARE_OP_EQUAL};
        case 4: return {"skin.vert", "nodes_lamps.frag", VertexKind::Mesh, kHdrFormat, kDepthFormat, false, VK_COMPARE_OP_EQUAL};
        default: {
            PipelineDesc d{"skin.vert", "nodes_transparent.frag", VertexKind::Mesh, kHdrFormat, kDepthFormat, false, closer, Blend::Premultiplied};
            d.chooseCull = true;
            return d;
        }
    }
}

// The shader of a graph. Graphs that differ in nothing but numbers and pictures share one.
int SceneRenderer::graphShader(const MaterialProgram& program) {
    std::string key;
    for (const std::vector<MaterialProgram::Word>* code : {&program.words, &program.alpha}) {
        if (!code->empty()) key.append(reinterpret_cast<const char*>(code->data()), ((*code)[0][0] + 1) * sizeof(MaterialProgram::Word));
    }
    if (const auto it = graphShaderIds_.find(key); it != graphShaderIds_.end()) return it->second;
    // Those that nobody used for a while make room. While a graph is edited there is a new one with every change.
    int id = -1;
    for (std::size_t i = 0; i < graphShaders_.size() && graphShaders_.size() >= 48 && id < 0; ++i) {
        GraphShader& old = graphShaders_[i];
        if (old.building == 0 && frameNumber_ > old.seen + 600) {
            vk_->deferred([device = vk_->device, pipes = old.pipes] {
                for (const VkPipeline p : pipes) vkDestroyPipeline(device, p, nullptr);
            });
            graphShaderIds_.erase(old.key);
            old = GraphShader{};
            id = static_cast<int>(i);
        }
    }
    if (id < 0) {
        id = static_cast<int>(graphShaders_.size());
        graphShaders_.emplace_back();
    }
    GraphShader& g = graphShaders_[static_cast<std::size_t>(id)];
    g.key = key;
    g.words = program.words;
    g.alpha = program.alpha;
    graphShaderIds_[key] = id;
    return id;
}

// Has the pipelines made that this shader needs and does not have. Until they are there, its steps are read one by one.
void SceneRenderer::buildGraphShader(int id, std::uint32_t pipes) {
    GraphShader& g = graphShaders_[static_cast<std::size_t>(id)];
    g.seen = frameNumber_;
    pipes &= ~g.asked;
    if (pipes == 0 || !settings.linkNodes) return;
    g.asked |= pipes;
    if (graphInbox_ == nullptr) graphInbox_ = std::make_shared<GraphInbox>();
    for (int i = 0; i < kNodePipes; ++i) {
        if ((pipes >> i & 1u) == 0) continue;
        const std::vector<MaterialProgram::Word>& code = i < 3 ? g.alpha : g.words;
        if (code.empty()) continue;
        ++g.building;
        {
            const std::lock_guard lock(graphInbox_->mutex);
            ++graphInbox_->working;
        }
        Jobs::run([this, inbox = graphInbox_, id, i, code, round = graphRound_] {
            static const char* const templates[kNodePipes] = {"link_cut.frag", "link_cut.frag", "link_cut.frag", "link.frag", "link_lamps.frag", "link_transparent.frag"};
            const PipelineDesc d = nodesPipeline(i);
            const VkShaderModule vert = makeShader(readShader(d.vert));
            const VkShaderModule frag = makeShader(linkGraph(readShader(templates[i]), code));
            VkPipeline made = vert != VK_NULL_HANDLE && frag != VK_NULL_HANDLE ? makeGraphics(d, vert, frag) : VK_NULL_HANDLE;
            vkDestroyShaderModule(vk_->device, vert, nullptr);
            vkDestroyShaderModule(vk_->device, frag, nullptr);
            const std::lock_guard lock(inbox->mutex);
            inbox->done.push_back({id, i, round, made});
            --inbox->working;
            inbox->idle.notify_all();
        });
    }
}

void SceneRenderer::collectGraphShaders(bool wait) {
    if (graphInbox_ == nullptr) return;
    std::vector<GraphInbox::Item> done;
    {
        std::unique_lock lock(graphInbox_->mutex);
        if (wait) graphInbox_->idle.wait(lock, [&] { return graphInbox_->working == 0; });
        done.swap(graphInbox_->done);
    }
    for (const GraphInbox::Item& item : done) {
        if (item.round != graphRound_) {  // From before the shaders were loaded again.
            vkDestroyPipeline(vk_->device, item.pipeline, nullptr);
            continue;
        }
        GraphShader& g = graphShaders_[static_cast<std::size_t>(item.shader)];
        g.pipes[static_cast<std::size_t>(item.pipe)] = item.pipeline;
        --g.building;
        if (item.pipeline == VK_NULL_HANDLE) ORANGE_WARN("A material made of nodes stays slow: its shader could not be made");
    }
}

// The pipeline for one of these passes, made for the graph or the one that can run any.
VkPipeline SceneRenderer::nodesPipe(int shader, int which) const {
    const VkPipeline own = shader >= 0 && settings.linkNodes ? graphShaders_[static_cast<std::size_t>(shader)].pipes[static_cast<std::size_t>(which)] : VK_NULL_HANDLE;
    return own != VK_NULL_HANDLE ? own : pipelines_[static_cast<std::size_t>(NodesDepthPipe + which)];
}

void SceneRenderer::dropGraphShaders() {
    for (GraphShader& g : graphShaders_) {
        vk_->deferred([device = vk_->device, pipes = g.pipes] {
            for (const VkPipeline p : pipes) vkDestroyPipeline(device, p, nullptr);
        });
        g.pipes.fill(VK_NULL_HANDLE);
        g.asked = 0;
        g.building = 0;
    }
    ++graphRound_;
    poolVersion_ = 0;  // Ask for them again.
}

bool SceneRenderer::reloadShaders() {
    std::array<VkPipeline, PipelineCount> fresh;
    if (!createPipelines(fresh)) return false;  // Keep the working set.
    const std::array<VkPipeline, PipelineCount> old = pipelines_;
    vk_->deferred([device = vk_->device, old] {
        for (const VkPipeline p : old) vkDestroyPipeline(device, p, nullptr);
    });
    pipelines_ = fresh;
    dropGraphShaders();
    return true;
}

bool SceneRenderer::initialize(VulkanContext& context, AssetLibrary& assets, const std::string& shaderDirectory) {
    vk_ = &context;
    assets_ = &assets;
    shaderDirectory_ = shaderDirectory;
    const VkDevice device = vk_->device;
    pushDescriptors_ = reinterpret_cast<PFN_vkCmdPushDescriptorSetKHR>(vkGetDeviceProcAddr(device, "vkCmdPushDescriptorSetKHR"));

    const auto makeSampler = [&](VkFilter filter, VkSamplerAddressMode address, bool compare, bool anisotropic) {
        VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        ci.magFilter = ci.minFilter = filter;
        ci.mipmapMode = filter == VK_FILTER_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        ci.addressModeU = ci.addressModeV = ci.addressModeW = address;
        ci.maxLod = VK_LOD_CLAMP_NONE;
        ci.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
        ci.compareEnable = compare ? VK_TRUE : VK_FALSE;
        ci.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        VkPhysicalDeviceFeatures f;
        vkGetPhysicalDeviceFeatures(vk_->physical, &f);
        if (anisotropic && f.samplerAnisotropy == VK_TRUE) {
            ci.anisotropyEnable = VK_TRUE;
            ci.maxAnisotropy = std::min(8.0f, vk_->properties.limits.maxSamplerAnisotropy);
        }
        VkSampler s = VK_NULL_HANDLE;
        vkCreateSampler(device, &ci, nullptr, &s);
        return s;
    };
    linearRepeat_ = makeSampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_REPEAT, false, true);
    linearClamp_ = makeSampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, false, false);
    nearestClamp_ = makeSampler(VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, false, false);
    shadowSampler_ = makeSampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, true, false);

    std::vector<VkDescriptorSetLayoutBinding> bindings;
    const VkShaderStageFlags all = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    bindings.push_back({0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, all, nullptr});
    for (std::uint32_t b = 1; b <= 10; ++b) bindings.push_back({b, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, all, nullptr});
    for (std::uint32_t b = 12; b <= 29; ++b) bindings.push_back({b, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, all, nullptr});
    bindings.push_back({11, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxTextures, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr});
    std::vector<VkDescriptorBindingFlags> flags(bindings.size(), 0);
    flags.back() = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
    VkDescriptorSetLayoutBindingFlagsCreateInfo fi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    fi.bindingCount = static_cast<std::uint32_t>(flags.size());
    fi.pBindingFlags = flags.data();
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &fi};
    li.bindingCount = static_cast<std::uint32_t>(bindings.size());
    li.pBindings = bindings.data();
    vkCreateDescriptorSetLayout(device, &li, nullptr, &setLayout_);
    const VkDescriptorSetLayoutBinding pushBindings[] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, all, nullptr},
                                                         {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, all, nullptr},
                                                         {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, all, nullptr},
                                                         {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, all, nullptr},
                                                         {4, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                         {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, all, nullptr},
                                                         {6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, all, nullptr},
                                                         {7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, all, nullptr}};
    VkDescriptorSetLayoutCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    pi.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    pi.bindingCount = static_cast<std::uint32_t>(std::size(pushBindings));
    pi.pBindings = pushBindings;
    vkCreateDescriptorSetLayout(device, &pi, nullptr, &pushLayout_);

    const VkDescriptorSetLayout layouts[] = {setLayout_, pushLayout_};
    const VkPushConstantRange range{all, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 2;
    pl.pSetLayouts = layouts;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &range;
    vkCreatePipelineLayout(device, &pl, nullptr, &layout_);

    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kFramesInFlight},
                                          {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 28 * kFramesInFlight}  /* 1 to 10 and 12 to 29 */,
                                          {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxTextures * kFramesInFlight}};
    VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dp.maxSets = kFramesInFlight;
    dp.poolSizeCount = 3;
    dp.pPoolSizes = sizes;
    vkCreateDescriptorPool(device, &dp, nullptr, &pool_);
    for (Frame& f : frames_) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &setLayout_;
        vkAllocateDescriptorSets(device, &ai, &f.set);
        VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        q.queryType = VK_QUERY_TYPE_TIMESTAMP;
        q.queryCount = kMaxTimestamps;
        vkCreateQueryPool(device, &q, nullptr, &f.timestamps);
        if (vk_->pipelineStatistics) {
            q.queryType = VK_QUERY_TYPE_PIPELINE_STATISTICS;
            q.queryCount = 1;
            q.pipelineStatistics = VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT;
            vkCreateQueryPool(device, &q, nullptr, &f.pixelQuery);
        }
    }
    graphImages_ = {{"depth", Depth}, {"hiz", HiZ}, {"shadow_map", Shadow}, {"shadow_atlas", ShadowAtlas}, {"ao_raw", AoRaw}, {"ao", Ao}, {"hdr_color", Hdr}, {"bloom", Bloom}, {"selection_mask", Selection}, {"backbuffer", Ldr}, {"velocity", Velocity}, {"resolved", Resolved}, {"history", History}, {"sun_view", SunView}, {"sun_view_depth", SunViewDepth}, {"bounce_light", BounceVolume}, {"air_now", AirNow}, {"air_past", AirPast}, {"air", AirSum}, {"lens", Lens}, {"behind", Behind}};
    static_assert(SunViewDepth == kSunViewDepthId);
    createShadowMap();
    createShadowAtlas();
    ImageDesc view;
    view.format = kSunViewFormat;
    view.width = view.height = kSunViewSize;
    view.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    vk_->createImage(view, images_[SunView]);
    view.format = kShadowFormat;
    view.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    vk_->createImage(view, images_[SunViewDepth]);
    ImageDesc volume;
    volume.format = VK_FORMAT_R16G16B16A16_SFLOAT;
    volume.width = volume.height = kBounceCells;
    volume.depth = kBounceCells * 3;
    volume.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    vk_->createImage(volume, images_[BounceVolume]);
    // The lighting pass always binds it, also in scenes that never fill it.
    vk_->immediate([&](VkCommandBuffer cmd) {
        const StateInfo to = stateInfo(RenderResourceState::ShaderResource, false);
        imageBarrier(cmd, images_[BounceVolume].handle, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        const VkClearColorValue black{};
        const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, images_[BounceVolume].handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &whole);
        imageBarrier(cmd, images_[BounceVolume].handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, to.layout, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, to.stage, to.access);
        tracks_["bounce_light"].state = RenderResourceState::ShaderResource;
        tracks_["bounce_light"].layout = to.layout;
    });
    if (!createPipelines(pipelines_)) return false;
    resize(1280, 720);
    createTargets();
    return true;
}

void SceneRenderer::shutdown() {
    if (vk_ == nullptr) return;
    stopStreaming();
    collectGraphShaders(true);
    vk_->waitIdle();
    const VkDevice device = vk_->device;
    for (const GraphShader& g : graphShaders_) {
        for (const VkPipeline p : g.pipes) vkDestroyPipeline(device, p, nullptr);
    }
    graphShaders_.clear();
    graphShaderIds_.clear();
    for (const VkPipeline p : pipelines_) vkDestroyPipeline(device, p, nullptr);
    vkDestroyPipelineLayout(device, layout_, nullptr);
    vkDestroyDescriptorPool(device, pool_, nullptr);
    vkDestroyDescriptorSetLayout(device, setLayout_, nullptr);
    vkDestroyDescriptorSetLayout(device, pushLayout_, nullptr);
    for (const VkSampler s : {linearRepeat_, linearClamp_, nearestClamp_, shadowSampler_}) vkDestroySampler(device, s, nullptr);
    for (Frame& f : frames_) {
        for (GpuBuffer& b : f.buffers) vk_->destroyBuffer(b);
        vkDestroyQueryPool(device, f.timestamps, nullptr);
        if (f.pixelQuery != VK_NULL_HANDLE) vkDestroyQueryPool(device, f.pixelQuery, nullptr);
    }
    for (GpuBuffer& b : shared_) vk_->destroyBuffer(b);
    vk_->destroyBuffer(vertices_);
    vk_->destroyBuffer(indices_);
    vk_->destroyBuffer(skins_);
    vk_->destroyBuffer(shapes_);
    for (GpuImage& i : images_) vk_->destroyImage(i);
    for (GpuImage& t : textures_) vk_->destroyImage(t);
    vk_ = nullptr;
}

void SceneRenderer::resize(std::uint32_t width, std::uint32_t height) {
    targetWidth_ = std::clamp(width, 16u, 8192u);
    targetHeight_ = std::clamp(height, 16u, 8192u);
    createTargets();  // Now, because the interface refers to the output before render() runs.
}

// Moves in steps and waits for a stable measurement in between, because every change allocates new images.
void SceneRenderer::adjustResolution() {
    constexpr float kStep = 0.05f;
    if (!settings.dynamicResolution || !temporal_) {
        dynamicScale_ = 1;
        dynamicFrames_ = 0;
        return;
    }
    if (stats_.gpuMs <= 0) return;
    ++dynamicFrames_;
    if (dynamicFrames_ <= 6) {  // Results of the previous size are still coming in.
        dynamicGpu_ = stats_.gpuMs;
        return;
    }
    dynamicGpu_ += (stats_.gpuMs - dynamicGpu_) * 0.15;
    // Only part of the frame depends on resolution: time = fixed + slope * pixels. The last two sizes tell the slope.
    const double pixels = static_cast<double>(dynamicScale_) * static_cast<double>(dynamicScale_);
    if (dynamicFrames_ < 20) return;
    double slope = 0.5 * dynamicGpu_ / pixels;
    if (knownPixels_ > 0 && std::fabs(knownPixels_ - pixels) > 1e-3) slope = std::clamp((dynamicGpu_ - knownGpu_) / (pixels - knownPixels_), 0.2 * dynamicGpu_ / pixels, dynamicGpu_ / pixels);
    const double target = static_cast<double>(settings.budgetMs) * 0.92;
    const bool over = dynamicGpu_ > static_cast<double>(settings.budgetMs) * 0.96;
    const bool room = dynamicFrames_ > 60 && dynamicScale_ < 1;
    if (!over && !room) return;
    const float lowest = std::min(settings.minimumScale / std::max(settings.renderScale, 0.25f), 1.0f);
    const float wanted = static_cast<float>(std::sqrt(std::max(pixels + (target - dynamicGpu_) / slope, 0.01)));
    float next = std::floor(wanted / kStep + 0.01f) * kStep;
    next = std::clamp(over ? std::min(next, dynamicScale_ - kStep) : std::max(next, dynamicScale_), lowest, 1.0f);
    if (std::fabs(next - dynamicScale_) < 1e-3f) return;
    knownPixels_ = pixels;
    knownGpu_ = dynamicGpu_;
    dynamicScale_ = next;
    dynamicFrames_ = 0;
}

void SceneRenderer::createTargets() {
    temporal_ = settings.temporal && settings.antialiasing && settings.view == DebugView::Lit;
    stats_.renderScale = settings.renderScale * dynamicScale_;
    const auto scaled = [&](std::uint32_t v) { return std::clamp(static_cast<std::uint32_t>(std::lround(static_cast<float>(v) * settings.renderScale * dynamicScale_)), 16u, 8192u); };
    const std::uint32_t w = scaled(targetWidth_);
    const std::uint32_t h = scaled(targetHeight_);
    // Only the temporal pass can rebuild a larger picture. Without it the output is as large as the scene, and whoever shows it scales it.
    const std::uint32_t ow = temporal_ ? targetWidth_ : w;
    const std::uint32_t oh = temporal_ ? targetHeight_ : h;
    const std::uint32_t hw_ = temporal_ ? ow : 1;
    const std::uint32_t hh_ = temporal_ ? oh : 1;
    const bool sceneChanged = w != width_ || h != height_;
    const bool outputChanged = images_[Ldr].width != ow || images_[Ldr].height != oh;
    const bool historyChanged = images_[History].width != hw_ || images_[History].height != hh_;
    if (!sceneChanged && !outputChanged && !historyChanged) return;
    width_ = w;
    height_ = h;
    const auto make = [&](ImageId id, VkFormat format, std::uint32_t mw, std::uint32_t mh, VkImageUsageFlags usage, std::uint32_t mips = 1) {
        vk_->retire(images_[id]);
        ImageDesc d;
        d.format = format;
        d.width = std::max(mw, 1u);
        d.height = std::max(mh, 1u);
        d.mips = mips;
        d.mipViews = mips > 1 || (usage & VK_IMAGE_USAGE_STORAGE_BIT) != 0;
        d.usage = usage | VK_IMAGE_USAGE_SAMPLED_BIT;
        vk_->createImage(d, images_[id]);
    };
    const auto fresh = [&](std::initializer_list<const char*> names) {
        for (const char* name : names) tracks_[name] = Track{};
    };
    if (sceneChanged) {
        const std::uint32_t hw = floorPow2(width_);
        const std::uint32_t hh = floorPow2(height_);
        const std::uint32_t bw = width_ / 2;
        const std::uint32_t bh = height_ / 2;
        make(Depth, kDepthFormat, width_, height_, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
        make(HiZ, VK_FORMAT_R32_SFLOAT, hw, hh, VK_IMAGE_USAGE_STORAGE_BIT, mipCount(hw, hh));
        make(AoRaw, VK_FORMAT_R16G16B16A16_SFLOAT, bw, bh, VK_IMAGE_USAGE_STORAGE_BIT);
        make(Ao, VK_FORMAT_R16G16B16A16_SFLOAT, bw, bh, VK_IMAGE_USAGE_STORAGE_BIT);
        make(Hdr, kHdrFormat, width_, height_, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        make(Velocity, VK_FORMAT_R16G16_SFLOAT, width_, height_, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        make(Bloom, VK_FORMAT_R16G16B16A16_SFLOAT, bw, bh, VK_IMAGE_USAGE_STORAGE_BIT, std::min(6u, mipCount(std::max(bw, 1u), std::max(bh, 1u))));
        fresh({"depth", "hiz", "ao_raw", "ao", "hdr_color", "velocity", "bloom"});
    }
    if (outputChanged) {
        ++outputVersion_;
        make(Selection, VK_FORMAT_R8_UNORM, ow, oh, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        make(Ldr, kLdrFormat, ow, oh, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
        fresh({"selection_mask", "backbuffer"});
    }
    if (historyChanged) {
        make(Resolved, VK_FORMAT_R16G16B16A16_SFLOAT, hw_, hh_, VK_IMAGE_USAGE_STORAGE_BIT);
        make(History, VK_FORMAT_R16G16B16A16_SFLOAT, hw_, hh_, VK_IMAGE_USAGE_STORAGE_BIT);
        fresh({"resolved", "history"});
        historyValid_ = false;
    }
}

void SceneRenderer::createShadowMap() {
    vk_->retire(images_[Shadow]);
    ImageDesc d;
    d.format = kShadowFormat;
    d.width = d.height = static_cast<std::uint32_t>(settings.shadowResolution);
    d.layers = kCascades;
    d.layerViews = true;
    d.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    vk_->createImage(d, images_[Shadow]);
    tracks_["shadow_map"] = Track{};
    for (Cascade& c : cascades_) c.valid = false;
}

bool SceneRenderer::ensure(GpuBuffer& b, VkDeviceSize size, VkBufferUsageFlags usage, bool host, bool readback) {
    if (b.handle != VK_NULL_HANDLE && b.size >= size) return false;
    vk_->retire(b);
    vk_->createBuffer(std::max<VkDeviceSize>(size + size / 2, 1024), usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, host, b, readback);
    return true;
}

void SceneRenderer::uploadMeshes() {
    const std::vector<MeshAsset>& meshes = assets_->meshes();
    std::vector<int>& changed = assets_->changedMeshes();
    std::vector<std::size_t> moved;  // Meshes that grew out of their place.
    if (!changed.empty()) {
        bool waited = false;
        for (const int id : changed) {
            const std::size_t i = static_cast<std::size_t>(id);
            if (i >= meshSlots_.size()) continue;  // Not up there yet.
            const MeshAsset& m = meshes[i];
            MeshSlot& slot = meshSlots_[i];
            if (!waited) vk_->waitIdle();  // Frames in flight still draw the old shape.
            waited = true;
            slot.skinned = !m.skin.empty() || !m.shapes.names.empty();
            const std::size_t indexCount = m.indicesOf < 0 ? m.indices.size() : 0;
            if (m.vertices.size() > slot.vertexRoom || indexCount > slot.indexRoom || m.skin.size() > slot.skinRoom || m.shapes.deltas.size() > slot.shapeRoom) {
                meshWaste_ += slot.vertexRoom * sizeof(PackedVertex) + slot.indexRoom * 4 + slot.skinRoom * sizeof(SkinVertex) + slot.shapeRoom * sizeof(ShapeDelta);
                moved.push_back(i);
                continue;
            }
            const auto put = [&](GpuBuffer& b, std::size_t at, const auto& data) {
                if (!data.empty()) vk_->uploadBuffer(b, at * sizeof(data[0]), data.data(), data.size() * sizeof(data[0]));
            };
            put(vertices_, static_cast<std::size_t>(slot.vertexOffset), m.vertices);
            if (!m.skin.empty()) put(skins_, static_cast<std::size_t>(slot.vertexOffset + slot.skinDelta), m.skin);
            if (!m.shapes.deltas.empty()) put(shapes_, static_cast<std::size_t>(slot.vertexOffset + slot.shapeDelta), m.shapes.deltas);
            if (indexCount > 0) put(indices_, slot.firstIndex, m.indices);
        }
        changed.clear();
        if (!moved.empty() && meshWaste_ > (64u << 20) && meshWaste_ * 2 > vertexCount_ * sizeof(PackedVertex) + indexCount_ * 4 + skinCount_ * sizeof(SkinVertex) + shapeCount_ * sizeof(ShapeDelta)) {
            // Mostly leftovers by now: pack everything again.
            meshSlots_.clear();
            moved.clear();
            vertexCount_ = indexCount_ = skinCount_ = shapeCount_ = meshWaste_ = 0;
        }
    }
    if (meshSlots_.size() == meshes.size() && moved.empty()) return;
    ORANGE_PROFILE("mesh upload");
    std::vector<PackedVertex> v;
    std::vector<std::uint32_t> idx;
    std::vector<SkinVertex> skin;
    std::vector<ShapeDelta> shapes;
    const auto place = [&](std::size_t i, bool again) {
        const MeshAsset& m = meshes[i];
        MeshSlot slot;
        slot.firstIndex = static_cast<std::uint32_t>(indexCount_ + idx.size());
        if (m.indicesOf >= 0) slot.firstIndex = meshSlots_[static_cast<std::size_t>(m.indicesOf)].firstIndex;
        slot.vertexOffset = static_cast<std::int32_t>(vertexCount_ + v.size());
        slot.skinned = !m.skin.empty() || !m.shapes.names.empty();
        slot.shapeDelta = static_cast<std::int32_t>(shapeCount_ + shapes.size()) - slot.vertexOffset;
        slot.skinDelta = static_cast<std::int32_t>(skinCount_ + skin.size()) - slot.vertexOffset;
        // What changed once will change again, so it gets some space to grow.
        const auto room = [&](std::size_t n) { return again ? n + n / 2 : n; };
        slot.vertexRoom = room(m.vertices.size());
        slot.indexRoom = m.indicesOf < 0 ? room(m.indices.size()) : 0;
        slot.skinRoom = room(m.skin.size());
        slot.shapeRoom = room(m.shapes.deltas.size());
        const auto add = [](auto& all, const auto& own, std::size_t space) {
            all.insert(all.end(), own.begin(), own.end());
            all.resize(all.size() + space - own.size());
        };
        add(v, m.vertices, slot.vertexRoom);
        add(skin, m.skin, slot.skinRoom);
        add(shapes, m.shapes.deltas, slot.shapeRoom);
        if (m.indicesOf < 0) add(idx, m.indices, slot.indexRoom);
        return slot;
    };
    for (const std::size_t i : moved) meshSlots_[i] = place(i, true);
    for (std::size_t i = meshSlots_.size(); i < meshes.size(); ++i) meshSlots_.push_back(place(i, false));
    const auto append = [&](GpuBuffer& b, std::size_t used, const void* data, std::size_t bytes, VkBufferUsageFlags usage) {
        if (b.size < used + bytes) {
            GpuBuffer grown;
            vk_->createBuffer(std::max<VkDeviceSize>((used + bytes) * 2, 4u << 20), usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false, grown);
            if (used > 0) {
                vk_->immediate([&](VkCommandBuffer cmd) {
                    const VkBufferCopy copy{0, 0, used};
                    vkCmdCopyBuffer(cmd, b.handle, grown.handle, 1, &copy);
                });
            }
            vk_->retire(b);
            b = grown;
        }
        vk_->uploadBuffer(b, used, data, bytes);
    };
    append(vertices_, vertexCount_ * sizeof(PackedVertex), v.data(), v.size() * sizeof(PackedVertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    append(indices_, indexCount_ * 4, idx.data(), idx.size() * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    if (skin.empty() && skins_.handle == VK_NULL_HANDLE) skin.push_back(SkinVertex{});  // The binding must exist.
    if (!skin.empty()) append(skins_, skinCount_ * sizeof(SkinVertex), skin.data(), skin.size() * sizeof(SkinVertex), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    if (shapes.empty() && shapes_.handle == VK_NULL_HANDLE) shapes.push_back(ShapeDelta{});
    if (!shapes.empty()) append(shapes_, shapeCount_ * sizeof(ShapeDelta), shapes.data(), shapes.size() * sizeof(ShapeDelta), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    shapeCount_ += shapes.size();
    skinCount_ += skin.size();
    vertexCount_ += v.size();
    indexCount_ += idx.size();
}

int SceneRenderer::uploadTexture(const TextureAsset& t, GpuImage& image) {
    VkFormat format = t.srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    if (t.blockFormat == 4) format = VK_FORMAT_BC4_UNORM_BLOCK;
    if (t.blockFormat == 5) format = VK_FORMAT_BC5_UNORM_BLOCK;
    if (t.blockFormat == 7) format = t.srgb ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK;
    ImageDesc d;
    d.format = format;
    d.width = std::max(1u, t.width >> t.top);
    d.height = std::max(1u, t.height >> t.top);
    const bool generate = t.blockFormat == 0 && t.mips == 1;
    d.mips = generate ? mipCount(t.width, t.height) : t.mips - t.top;
    d.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    GpuBuffer staging;
    if (!vk_->createImage(d, image) || !vk_->createBuffer(t.data.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true, staging)) return -1;
    std::memcpy(staging.mapped, t.data.data(), t.data.size());
    vk_->immediate([&](VkCommandBuffer cmd) {
        const VkPipelineStageFlags2 transfer = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        imageBarrier(cmd, image.handle, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, transfer, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkDeviceSize offset = 0;
        for (std::uint32_t m = 0; m < (generate ? 1 : d.mips); ++m) {
            VkBufferImageCopy copy{};
            copy.bufferOffset = offset;
            copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1};
            copy.imageExtent = {std::max(1u, d.width >> m), std::max(1u, d.height >> m), 1};
            vkCmdCopyBufferToImage(cmd, staging.handle, image.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            if (t.blockFormat == 0) offset += static_cast<VkDeviceSize>(copy.imageExtent.width) * copy.imageExtent.height * 4;
            else offset += static_cast<VkDeviceSize>((copy.imageExtent.width + 3) / 4) * ((copy.imageExtent.height + 3) / 4) * (t.blockFormat == 4 ? 8 : 16);
        }
        for (std::uint32_t m = 1; generate && m < d.mips; ++m) {
            imageBarrier(cmd, image.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, transfer, VK_ACCESS_2_TRANSFER_WRITE_BIT, transfer, VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_ASPECT_COLOR_BIT, m - 1, 1);
            VkImageBlit blit{};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m - 1, 0, 1};
            blit.srcOffsets[1] = {static_cast<std::int32_t>(std::max(1u, t.width >> (m - 1))), static_cast<std::int32_t>(std::max(1u, t.height >> (m - 1))), 1};
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1};
            blit.dstOffsets[1] = {static_cast<std::int32_t>(std::max(1u, t.width >> m)), static_cast<std::int32_t>(std::max(1u, t.height >> m)), 1};
            vkCmdBlitImage(cmd, image.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
        }
        if (generate && d.mips > 1) {
            imageBarrier(cmd, image.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, transfer, VK_ACCESS_2_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 0, d.mips - 1);
            imageBarrier(cmd, image.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, transfer, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT, VK_IMAGE_ASPECT_COLOR_BIT, d.mips - 1, 1);
        } else {
            imageBarrier(cmd, image.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, transfer, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
        }
    });
    vk_->destroyBuffer(staging);
    return 0;
}

void SceneRenderer::uploadTextures(VkCommandBuffer cmd) {
    const std::vector<TextureAsset>& source = assets_->textures();
    const auto upload = [&](std::size_t i) {
        GpuImage image;
        const bool unsupported = source[i].blockFormat != 0 && !vk_->blockCompression;
        if (unsupported) ORANGE_ERROR("%s: this GPU cannot read block compressed textures", source[i].name.c_str());
        if (unsupported || source[i].data.empty() || uploadTexture(source[i], image) != 0) {
            TextureAsset white;
            white.data.assign(4, 255);
            uploadTexture(white, image);
        }
        streams_.resize(std::max(streams_.size(), i + 1));
        Stream& s = streams_[i];
        s.version = source[i].version;
        s.top = s.loading = source[i].top;
        s.usable = !unsupported;
        return image;
    };
    if (textures_.size() < source.size()) {
        ORANGE_PROFILE("texture upload");
        while (textures_.size() < std::min<std::size_t>(source.size(), kMaxTextures)) textures_.push_back(upload(textures_.size()));
    }
    for (const int id : assets_->changedTextures()) {
        const std::size_t i = static_cast<std::size_t>(id);
        if (i >= textures_.size()) continue;
        vk_->retire(textures_[i]);
        textures_[i] = upload(i);
        for (Frame& f : frames_) f.texturesWritten = 0;
        if (streams_[i].pinned) ++outputVersion_;
    }
    assets_->changedTextures().clear();
    streamTextures(cmd);
}

// A program follows the ones before it, with the numbers of its pictures. For everything that does not run programs,
// such as bounced light and decals, the material holds what it looks like on average.
void SceneRenderer::packProgram(const MaterialProgram& program, const MaterialAsset& m, GpuMaterial& g, MaterialMaps& maps, std::vector<MaterialProgram::Word>& programs) {
    std::array<std::uint32_t, MaterialProgram::kMaxPictures> ids{};
    maps.maps = {};
    for (std::size_t i = 0; i < program.pictures.size(); ++i) {
        const MaterialProgram::Picture& p = program.pictures[i];
        const std::uint32_t fallback = p.normal ? 1 : 0;
        const auto id = static_cast<std::uint32_t>(assets_->texture(p.name, !p.normal, p.normal));
        ids[i] = id < kMaxTextures && !assets_->textures()[id].pending ? id : fallback;
        maps.maps[i] = ids[i];
    }
    maps.uvScale = program.repeat;
    maps.world = program.byMeter;
    const auto append = [&](const std::vector<MaterialProgram::Word>& code) {
        const auto start = static_cast<std::uint32_t>(programs.size());
        programs.insert(programs.end(), code.begin(), code.end());
        for (std::uint32_t i = 1; i <= code[0][0]; ++i) {
            MaterialProgram::Word& w = programs[start + i];
            if (MaterialProgram::readsPicture(w)) w[2] = ids[w[2]];
        }
        return static_cast<float>(start);
    };
    const GraphSurface s = program.average();
    g = GpuMaterial{{s.color.x, s.color.y, s.color.z, program.rest.alpha}, {s.glow.x, s.glow.y, s.glow.z, 0}, {s.metallic, s.roughness, 1, program.byMeter ? 1.0f : program.repeat},
                    {program.colorPicture >= 0 ? ids[static_cast<std::size_t>(program.colorPicture)] : 0u, 1, 0, 4u | (m.twoSided ? 8u : 0u) | (program.byMeter ? 1u : 0u)},
                    {append(program.words), program.alpha.empty() ? -1.0f : append(program.alpha), program.rest.shade, m.alphaCut}};
}

void SceneRenderer::syncMaterials(Frame& frame) {
    ORANGE_PROFILE("materials");
    std::vector<MaterialAsset>& materials = assets_->materials();
    // Resolving map names can load textures, so do it before looking at the texture list.
    if (frame.materialVersion != assets_->materialVersion) {
        std::vector<GpuMaterial> packed(materials.size());
        std::vector<MaterialProgram::Word> programs;
        materialMaps_.assign(materials.size(), {});
        for (std::size_t i = 0; i < materials.size(); ++i) {
            const MaterialAsset& m = materials[i];
            GpuMaterial& g = packed[i];
            if (m.terrain) {
                materialMaps_[i].terrain = true;
                for (std::size_t l = 0; l < 4; ++l) materialMaps_[i].maps4[l] = static_cast<std::uint32_t>(m.layers[l]);
                g = GpuMaterial{{m.baseColor.x, m.baseColor.y, m.baseColor.z, m.baseColor.w}, {0, 0, 0, 0},
                                {static_cast<float>(m.layers[0]), static_cast<float>(m.layers[1]), static_cast<float>(m.layers[2]), static_cast<float>(m.layers[3])},
                                {static_cast<std::uint32_t>(m.weights), 1, 0, 2}, {}};
                continue;
            }
            const Vec4 base = color4(Vec3{m.baseColor.x, m.baseColor.y, m.baseColor.z}, m.baseColor.w);
            const Vec4 emissive = color4(m.emissive, 0);
            const Vec4 grass = color4(m.grassColor, 0);
            const auto map = [&](const std::string& name, bool srgb, std::uint32_t fallback) {
                const std::uint32_t id = name.empty() ? fallback : static_cast<std::uint32_t>(assets_->texture(name, srgb, fallback == 1));
                return id < kMaxTextures && !assets_->textures()[id].pending ? id : fallback;
            };
            const float k = m.emissiveStrength;
            const GpuMaterial value{{base.x, base.y, base.z, base.w},
                                    {emissive.x * k, emissive.y * k, emissive.z * k, static_cast<float>(k > 0 ? map(m.emissiveMap, true, 0) : 0u)},
                                    {m.metallic, m.roughness, m.normalStrength, m.uvScale},
                                    {map(m.albedoMap, true, 0), map(m.normalMap, false, 1), map(m.ormMap, false, 0), m.worldUv ? 1u : 0u}, {grass.x, grass.y, grass.z, m.alphaCut}};
            materialMaps_[i].maps = {value.maps[0], value.maps[1], value.maps[2], static_cast<std::uint32_t>(value.emissive[3])};
            materialMaps_[i].uvScale = std::fabs(m.uvScale);
            materialMaps_[i].world = m.worldUv;
            g = value;
            if (m.program != nullptr && m.program->trouble.empty()) packProgram(*m.program, m, g, materialMaps_[i], programs);
        }
        ensure(frame.buffers[Programs], std::max<std::size_t>(programs.size(), 1) * sizeof(MaterialProgram::Word), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
        std::memcpy(frame.buffers[Programs].mapped, programs.data(), programs.size() * sizeof(MaterialProgram::Word));
        ensure(frame.buffers[Materials], packed.size() * sizeof(GpuMaterial), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
        std::memcpy(frame.buffers[Materials].mapped, packed.data(), packed.size() * sizeof(GpuMaterial));
        frame.materialVersion = assets_->materialVersion;
    }
    const std::vector<MeshAsset>& meshes = assets_->meshes();
    if (frame.meshCount != meshes.size() || frame.meshVersion != assets_->meshVersion || frame.nodeRowsVersion != nodeRowsVersion_) {
        std::vector<GpuMesh> packed(nodeRows_.empty() ? meshes.size() : meshCapacity_);
        for (std::size_t i = 0; i < meshes.size(); ++i) {
            const MeshAsset& m = meshes[i];
            GpuMesh& g = packed[i];
            g = GpuMesh{};
            g.sphere[0] = m.center.x;
            g.sphere[1] = m.center.y;
            g.sphere[2] = m.center.z;
            g.sphere[3] = m.radius;
            g.lodCount = static_cast<std::uint32_t>(m.lods.size());
            g.vertexOffset = meshSlots_[i].vertexOffset;
            g.skinDelta = meshSlots_[i].skinDelta;
            g.skinned = meshSlots_[i].skinned ? 1 : 0;
            g.shapeDelta = meshSlots_[i].shapeDelta;
            g.vertexCount = static_cast<std::uint32_t>(m.vertices.size());
            for (std::size_t l = 0; l < m.lods.size(); ++l) g.lods[l] = {meshSlots_[i].firstIndex + m.lods[l].firstIndex, m.lods[l].indexCount, m.lods[l].error, l == 0 ? m.uvDensity : 0.0f};
        }
        for (std::size_t i = 0; i < nodeRows_.size(); ++i) packed[meshCapacity_ - 1 - i] = packed[nodeRows_[i].mesh];
        ensure(frame.buffers[Meshes], packed.size() * sizeof(GpuMesh), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
        std::memcpy(frame.buffers[Meshes].mapped, packed.data(), packed.size() * sizeof(GpuMesh));
        frame.meshCount = meshes.size();
        frame.meshVersion = assets_->meshVersion;
        frame.nodeRowsVersion = nodeRowsVersion_;
    }
}

// Remembers where a shadow caster is, so cached light views around it get redrawn.
void SceneRenderer::noteMoved(std::size_t slot) {
    const GpuInstance& g = instances_[slot];
    if ((shadowLights_.empty() && !sunShadows_) || (g.flags & 1u) == 0 || g.mesh == 0xFFFFFFFFu) return;
    const MeshAsset& mesh = assets_->meshes()[meshOf(g.mesh)];
    const float* r = g.rows;
    const Vec3 c{r[0] * mesh.center.x + r[1] * mesh.center.y + r[2] * mesh.center.z + r[3], r[4] * mesh.center.x + r[5] * mesh.center.y + r[6] * mesh.center.z + r[7],
                 r[8] * mesh.center.x + r[9] * mesh.center.y + r[10] * mesh.center.z + r[11]};
    const float scale = std::sqrt(std::max({r[0] * r[0] + r[4] * r[4] + r[8] * r[8], r[1] * r[1] + r[5] * r[5] + r[9] * r[9], r[2] * r[2] + r[6] * r[6] + r[10] * r[10]}));
    movedCasters_.push_back({c, mesh.radius * scale});
}

void SceneRenderer::createShadowAtlas() {
    // Full size only once a scene actually has a shadowed lamp.
    const std::uint32_t size = shadowLights_.empty() ? kTileSize / 8 : kAtlasSize;
    if (images_[ShadowAtlas].width == size) return;
    vk_->retire(images_[ShadowAtlas]);
    ImageDesc d;
    d.format = kShadowFormat;
    d.width = d.height = size;
    d.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    vk_->createImage(d, images_[ShadowAtlas]);
    tracks_["shadow_atlas"] = Track{};
    for (ShadowTile& t : shadowTiles_) t.valid = false;
}

// Picks the lights that matter most from here, gives them atlas tiles, and decides which tiles to redraw.
void SceneRenderer::planLocalShadows(World& world, const RenderView& view, Frame& frame) {
    ORANGE_PROFILE("lamp shadows");
    shadowUpdates_.clear();
    Scene& scene = world.scene;
    struct Candidate {
        float score;
        Entity e;
        const Light* light;
        Vec3 position;
        Vec3 direction;
    };
    std::vector<Candidate> list;
    Pool<Light>& pool = scene.pool<Light>();
    for (std::size_t i = 0; settings.shadows && settings.localShadows && i < pool.size(); ++i) {
        const Light& l = pool.data()[i];
        const Entity e = pool.entities()[i];
        if (l.type == Light::Directional || !l.castShadows || l.intensity <= 0 || !scene.activeInHierarchy(e)) continue;
        const Mat4& m = scene.transform(e).display;
        const Vec3 p{m.m[3][0], m.m[3][1], m.m[3][2]};
        const float away = std::max(length(p - view.camera.position) - l.range, 1.0f);
        list.push_back({std::sqrt(l.intensity) * l.range / away, e, &l, p, normalizedOrZero(transformDirection(m, Vec3{0, 0, -1}))});
    }
    std::sort(list.begin(), list.end(), [](const Candidate& a, const Candidate& b) { return a.score != b.score ? a.score > b.score : a.e < b.e; });
    std::size_t kept = 0;
    int tiles = 0;
    for (; kept < list.size(); ++kept) {
        const int need = list[kept].light->type == Light::Point ? 6 : 1;
        if (tiles + need > static_cast<int>(shadowTiles_.size())) break;
        tiles += need;
    }
    list.resize(kept);
    const auto release = [&](const ShadowLight& s) {
        for (int k = 0; k < s.count; ++k) shadowTiles_[static_cast<std::size_t>(s.base + k)] = ShadowTile{};
    };
    std::erase_if(shadowLights_, [&](const auto& item) {
        const auto it = std::find_if(list.begin(), list.end(), [&](const Candidate& c) { return c.e == item.first; });
        if (it != list.end() && item.second.count == (it->light->type == Light::Point ? 6 : 1)) return false;
        release(item.second);
        return true;
    });
    for (int attempt = 0; attempt < 2; ++attempt) {
        bool fits = true;
        for (const Candidate& c : list) {
            if (shadowLights_.count(c.e) != 0) continue;
            const int need = c.light->type == Light::Point ? 6 : 1;
            int run = 0;
            int base = -1;
            for (int t = 0; t < static_cast<int>(shadowTiles_.size()) && base < 0; ++t) {
                run = shadowTiles_[static_cast<std::size_t>(t)].light == kNoEntity ? run + 1 : 0;
                if (run == need) base = t - need + 1;
            }
            if (base < 0) {
                fits = false;
                break;
            }
            for (int k = 0; k < need; ++k) shadowTiles_[static_cast<std::size_t>(base + k)].light = c.e;
            ShadowLight s;
            s.base = base;
            s.count = need;
            shadowLights_[c.e] = s;
        }
        if (fits) break;
        // Fragmented: start over once with everything packed.
        shadowLights_.clear();
        shadowTiles_.fill(ShadowTile{});
    }
    createShadowAtlas();

    for (const Candidate& c : list) {
        const auto found = shadowLights_.find(c.e);
        if (found == shadowLights_.end()) continue;
        ShadowLight& s = found->second;
        const Light& l = *c.light;
        const float key[10] = {c.position.x, c.position.y, c.position.z, c.direction.x, c.direction.y, c.direction.z, l.range, l.outerAngle, static_cast<float>(l.type), 1};
        const bool changed = std::memcmp(key, s.key, sizeof(key)) != 0;
        if (changed) {
            std::memcpy(s.key, key, sizeof(key));
            s.position = c.position;
            s.range = l.range;
            const float zn = std::max(l.range * 0.02f, 0.05f);
            const bool point = l.type == Light::Point;
            // A border of a few texels, so filtering never reads the neighbouring tile.
            const float tangent = (point ? 1.0f : std::tan(radians(std::min(l.outerAngle, 85.0f)))) * (1.0f + 6.0f / static_cast<float>(kTileSize));
            Mat4 projection{};
            for (auto& column : projection.m) std::fill(std::begin(column), std::end(column), 0.0f);
            projection.m[0][0] = projection.m[1][1] = 1 / tangent;
            projection.m[2][2] = l.range / (zn - l.range);
            projection.m[2][3] = -1;
            projection.m[3][2] = zn * l.range / (zn - l.range);
            const Vec3 faces[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
            for (int k = 0; k < s.count; ++k) {
                const Vec3 d = point ? faces[k] : c.direction;
                ShadowTile& t = shadowTiles_[static_cast<std::size_t>(s.base + k)];
                t.wanted = projection * lookAt(c.position, c.position + d, std::fabs(d.y) > 0.99f ? Vec3{0, 0, 1} : Vec3{0, 1, 0});
                t.texel = 2 * tangent / static_cast<float>(kTileSize);
                t.dirty = true;
            }
        }
        bool touched = castersChanged_;
        for (std::size_t i = 0; i < movedCasters_.size() && !touched; ++i) {
            const float reach = movedCasters_[i].radius + s.range;
            touched = distanceSquared(movedCasters_[i].center, s.position) < reach * reach;
        }
        for (int k = 0; touched && k < s.count; ++k) shadowTiles_[static_cast<std::size_t>(s.base + k)].dirty = true;
    }

    // Oldest first, so a busy scene spreads its updates evenly instead of starving some lights.
    for (int t = 0; t < static_cast<int>(shadowTiles_.size()); ++t) {
        const ShadowTile& tile = shadowTiles_[static_cast<std::size_t>(t)];
        if (tile.light != kNoEntity && (tile.dirty || !tile.valid)) shadowUpdates_.push_back(t);
    }
    std::stable_sort(shadowUpdates_.begin(), shadowUpdates_.end(), [&](int a, int b) { return shadowTiles_[static_cast<std::size_t>(a)].stamp < shadowTiles_[static_cast<std::size_t>(b)].stamp; });
    const std::size_t most = std::min<std::size_t>(kMaxLocalUpdates, static_cast<std::size_t>(std::max(settings.localShadowUpdates, 1)));
    if (shadowUpdates_.size() > most) shadowUpdates_.resize(most);
    ++shadowStamp_;
    for (const int t : shadowUpdates_) {
        ShadowTile& tile = shadowTiles_[static_cast<std::size_t>(t)];
        tile.drawn = tile.wanted;
        tile.valid = true;
        tile.dirty = false;
        tile.stamp = shadowStamp_;
    }

    ensure(frame.buffers[ShadowViews], shadowTiles_.size() * sizeof(GpuShadowView), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
    // Mapped memory is slow to write in small pieces, so build the records first and copy only the used ones.
    std::array<GpuShadowView, kAtlasSize / kTileSize * (kAtlasSize / kTileSize)> views;
    const std::uint32_t across = kAtlasSize / kTileSize;
    const float k = 1.0f / static_cast<float>(across);
    std::size_t used = 0;
    stats_.localShadowViews = 0;
    for (std::uint32_t t = 0; t < shadowTiles_.size(); ++t) {
        const ShadowTile& tile = shadowTiles_[t];
        if (tile.light == kNoEntity) continue;
        ++stats_.localShadowViews;
        for (; used < t; ++used) views[used] = GpuShadowView{};
        views[t] = GpuShadowView{tile.drawn, {static_cast<float>(t % across) * k, static_cast<float>(t / across) * k, k, k}, {tile.texel, 1.0f / static_cast<float>(kTileSize), 0, 0}};
        used = t + 1;
    }
    if (used > 0) std::memcpy(frame.buffers[ShadowViews].mapped, views.data(), used * sizeof(GpuShadowView));
    stats_.localShadowsDrawn = static_cast<std::uint32_t>(shadowUpdates_.size());
}

void SceneRenderer::writeInstance(Scene& scene, std::size_t slot) {
    const Entity e = scene.pool<MeshRenderer>().entities()[slot];
    const Mat4& m = scene.transform(e).display;
    GpuInstance& g = instances_[slot];
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c) g.rows[r * 4 + c] = m.m[c][r];
    }
    const std::size_t index = e & 0xFFFFFFu;
    if (past_.size() <= index) past_.resize(std::max(index + 1, past_.size() * 2));
    Past& p = past_[index];
    if (p.entity == e) {
        if (std::memcmp(p.rows, g.rows, sizeof(p.rows)) == 0) return;
        Mover& mover = movers_.emplace_back();
        mover.slot = static_cast<std::uint32_t>(slot);
        std::memcpy(mover.rows, p.rows, sizeof(p.rows));
    }
    p.entity = e;
    std::memcpy(p.rows, g.rows, sizeof(p.rows));
}

void SceneRenderer::setMoved(std::size_t slot, bool moved) {
    if (slot >= instances_.size()) return;
    std::uint32_t& flags = instances_[slot].flags;
    const std::uint32_t next = moved ? flags | kMoved : flags & ~kMoved;
    if (next == flags) return;
    flags = next;
    for (Frame& f : frames_) {
        if (f.dirtyChunks.size() <= slot / kChunk) f.dirtyChunks.resize(slot / kChunk + 1, 0);
        f.dirtyChunks[slot / kChunk] = 1;
    }
}

// Takes an instance out of everything that is counted per mesh or listed.
void SceneRenderer::retractInstance(std::size_t slot) {
    GpuInstance& g = instances_[slot];
    const std::uint32_t id = static_cast<std::uint32_t>(slot);
    if (g.mesh != 0xFFFFFFFFu) {
        noteMoved(slot);
        const std::uint32_t mesh = meshOf(g.mesh);
        if (mesh != g.mesh) --nodeRows_[meshCapacity_ - 1 - g.mesh].count;
        else --perMesh_[mesh];
        if ((g.flags & (kThin | 2u)) == kThin) {
            if (mesh == g.mesh) --thinPerMesh_[mesh];
            --thin_;
        }
        const std::vector<MeshLod>& lods = assets_->meshes()[mesh].lods;
        sceneTriangles_ -= lods.empty() ? 0 : lods[0].indexCount / 3;
        if (g.flags & 2u) std::erase(transparent_, id);
        if (g.palette != 0) std::erase(animatedSlots_, id);
    }
    if (g.flags & kSkinned) std::erase(skinnedSlots_, id);
    g.mesh = 0xFFFFFFFFu;
    g.flags = 0;
    g.palette = 0;
}

// Draws are sorted by mesh, and everything in one draw has the same shader. So objects with a material made of nodes are
// drawn as another mesh: one for each pair of mesh and shader, which the GPU takes for a mesh like any other. They are
// numbered from the far end of the table.
std::uint32_t SceneRenderer::nodeRow(std::uint32_t mesh, int shader, NodeRow::Kind kind) {
    std::size_t i = 0;
    while (i < nodeRows_.size() && !(nodeRows_[i].mesh == mesh && nodeRows_[i].shader == shader && nodeRows_[i].kind == kind)) ++i;
    if (i == nodeRows_.size()) {
        nodeRows_.push_back({mesh, shader, kind, 0});
        ++nodeRowsVersion_;
    }
    ++nodeRows_[i].count;
    return static_cast<std::uint32_t>(meshCapacity_ - 1 - i);
}

std::uint32_t SceneRenderer::meshOf(std::uint32_t row) const { return row + nodeRows_.size() < meshCapacity_ ? row : nodeRows_[meshCapacity_ - 1 - row].mesh; }

void SceneRenderer::describeInstance(World& world, std::size_t slot) {
    Scene& scene = world.scene;
    const Pool<MeshRenderer>& pool = scene.pool<MeshRenderer>();
    const Entity e = pool.entities()[slot];
    const MeshRenderer& r = *scene.get<MeshRenderer>(e);
    GpuInstance& g = instances_[slot];
    const bool shown = r.visible && scene.activeInHierarchy(e);
    const int mesh = assets_->mesh(r.mesh);
    const int material = assets_->material(r.material);
    const MaterialAsset& look = assets_->materials()[static_cast<std::size_t>(material)];
    const bool clear = look.transparent;
    // Materials made of nodes are counted as thin: those are drawn with other shaders than the rest.
    const bool nodes = look.program != nullptr && look.program->trouble.empty();
    const bool thin = look.twoSided || (look.alphaCut > 0 && !clear) || (nodes && !clear);
    const MeshAsset& form = assets_->meshes()[static_cast<std::size_t>(mesh)];
    const bool skinned = !form.skin.empty() || !form.shapes.names.empty();
    g.mesh = shown ? static_cast<std::uint32_t>(mesh) : 0xFFFFFFFFu;
    g.material = static_cast<std::uint32_t>(material);
    g.flags = (r.castShadows && !clear ? 1u : 0u) | (clear ? 2u : 0u) | (r.decals ? 0u : kNoDecals) | (skinned ? kSkinned : 0u) | (thin ? kThin : 0u) |
              static_cast<std::uint32_t>(std::clamp(r.clearView * 8.0f, 0.0f, 255.0f)) << 8 |  // Bits 8 to 15, in eighths of a meter.
              static_cast<std::uint32_t>((scene.info(e).uuid * 0x9E3779B97F4A7C15u) >> 48) << 16;  // Random, for materials.
    bool shaped = false;
    g.palette = skinned ? world.animation.paletteFor(scene, e, shaped) : 0;
    if (shaped) g.flags |= kShaped;
    else if (form.skin.empty()) g.palette = 0;  // Nobody set its keys, and it has no joints.
    writeInstance(scene, slot);
    if (skinned) skinnedSlots_.push_back(static_cast<std::uint32_t>(slot));
    if (!shown) return;
    if (g.palette != 0) animatedSlots_.push_back(static_cast<std::uint32_t>(slot));
    if (clear) transparent_.push_back(static_cast<std::uint32_t>(slot));
    if (materialShaders_.size() <= static_cast<std::size_t>(material)) materialShaders_.resize(static_cast<std::size_t>(material) + 1, -1);
    if (nodes) {
        int& shader = materialShaders_[static_cast<std::size_t>(material)];
        if (shader < 0) shader = graphShader(*look.program);
        const bool holes = look.alphaCut > 0 && !clear;
        buildGraphShader(shader, clear ? 32u : (holes ? 31u : 24u));
        if (!clear) {
            g.mesh = nodeRow(static_cast<std::uint32_t>(mesh), shader, holes ? NodeRow::Holes : (look.twoSided ? NodeRow::TwoSided : NodeRow::Solid));
            ++thin_;
        }
    }
    if (!nodes || clear) {
        if (perMesh_.size() <= static_cast<std::size_t>(mesh)) perMesh_.resize(static_cast<std::size_t>(mesh) + 1, 0);
        thinPerMesh_.resize(perMesh_.size(), 0);
        ++perMesh_[static_cast<std::size_t>(mesh)];
        if (thin && !clear) {
            ++thinPerMesh_[static_cast<std::size_t>(mesh)];
            ++thin_;
        }
    }
    const std::vector<MeshLod>& lods = assets_->meshes()[static_cast<std::size_t>(mesh)].lods;
    sceneTriangles_ += lods.empty() ? 0 : lods[0].indexCount / 3;
}

bool SceneRenderer::instancesMatch(World& world) {
    const auto state = [&] {
        std::vector<GpuInstance> list = instances_;
        std::vector<std::uint32_t> rows;  // Their order depends on who came first.
        for (const NodeRow& n : nodeRows_) {
            if (n.count > 0) rows.push_back(n.count * 1000003 + n.mesh * 1009 + static_cast<std::uint32_t>(n.shader * 3 + n.kind));
        }
        std::sort(rows.begin(), rows.end());
        for (GpuInstance& g : list) {
            g.flags &= ~kMoved;
            if (g.mesh != 0xFFFFFFFFu) g.mesh = meshOf(g.mesh);
        }
        std::vector<std::vector<std::uint32_t>> lists{transparent_, animatedSlots_, skinnedSlots_, perMesh_, thinPerMesh_, rows};
        for (std::size_t i = 0; i < 3; ++i) std::sort(lists[i].begin(), lists[i].end());
        for (std::size_t i = 3; i < 5; ++i) {
            while (!lists[i].empty() && lists[i].back() == 0) lists[i].pop_back();
        }
        return std::tuple(std::move(list), std::move(lists), sceneTriangles_);
    };
    const auto [before, lists, triangles] = state();
    poolVersion_ = 0;
    syncInstances(world, frames_[0]);
    const auto [after, freshLists, freshTriangles] = state();
    return before.size() == after.size() && std::memcmp(before.data(), after.data(), before.size() * sizeof(GpuInstance)) == 0 && lists == freshLists && triangles == freshTriangles;
}

// Redoes only the instances that changed. False if it cannot tell which those are.
bool SceneRenderer::updateInstances(World& world) {
    Scene& scene = world.scene;
    Pool<MeshRenderer>& pool = scene.pool<MeshRenderer>();
    changed_.clear();
    std::vector<Entity> moved;
    if (poolVersion_ == 0 || sceneEpoch_ != scene.epoch || instanceMaterialVersion_ != assets_->materialVersion - assets_->textureArrivals || instanceMeshVersion_ != assets_->meshVersion) return false;
    if (!pool.changes().since(poolVersion_, changed_) || !scene.hierarchy.since(hierarchyVersion_, moved)) return false;
    for (const Entity e : moved) {
        if (scene.valid(e)) scene.collectSubtree(e, changed_);
    }
    std::vector<std::uint32_t> slots;
    for (const Entity e : changed_) {
        // By number only: what was removed left its place to another one, which is in the list as well.
        if (const std::uint32_t slot = pool.slotOf(e & 0xFFFFFFu); slot != Pool<MeshRenderer>::kNone) slots.push_back(slot);
    }
    if (paletteLayout_ != world.animation.layoutVersion()) slots.insert(slots.end(), skinnedSlots_.begin(), skinnedSlots_.end());
    std::sort(slots.begin(), slots.end());
    slots.erase(std::unique(slots.begin(), slots.end()), slots.end());
    if (slots.size() > 4 * ChangeLog::kKept) return false;
    for (std::size_t i = pool.size(); i < instances_.size(); ++i) retractInstance(i);
    for (const std::uint32_t slot : slots) {
        if (slot < instances_.size()) retractInstance(slot);
    }
    instances_.resize(pool.size());
    while (!slots.empty() && slots.back() >= pool.size()) slots.pop_back();
    for (const std::uint32_t slot : slots) {
        describeInstance(world, slot);
        noteMoved(slot);
        for (Frame& f : frames_) {
            if (f.dirtyChunks.size() <= slot / kChunk) f.dirtyChunks.resize(slot / kChunk + 1, 0);
            f.dirtyChunks[slot / kChunk] = 1;
        }
    }
    return true;
}

// The instance buffer persists between frames. A static scene costs no upload and no per object CPU work.
void SceneRenderer::syncInstances(World& world, Frame& frame) {
    ORANGE_PROFILE("instance sync");
    Scene& scene = world.scene;
    Pool<MeshRenderer>& pool = scene.pool<MeshRenderer>();
    movers_.clear();
    const bool rebuilt = !updateInstances(world);
    if (rebuilt) {
        instances_.assign(pool.size(), GpuInstance{});
        perMesh_.clear();
        thinPerMesh_.clear();
        thin_ = 0;
        transparent_.clear();
        animatedSlots_.clear();
        skinnedSlots_.clear();
        castersChanged_ = true;
        sceneTriangles_ = 0;
        nodeRows_.clear();
        ++nodeRowsVersion_;
        materialShaders_.clear();
        for (std::size_t i = 0; i < pool.size(); ++i) describeInstance(world, i);
        for (Frame& f : frames_) f.instancesStale = true;
    }
    poolVersion_ = pool.version();
    hierarchyVersion_ = scene.hierarchy.version();
    sceneEpoch_ = scene.epoch;
    paletteLayout_ = world.animation.layoutVersion();
    instanceMaterialVersion_ = assets_->materialVersion - assets_->textureArrivals;
    instanceMeshVersion_ = assets_->meshVersion;
    for (const Entity e : scene.moved()) {
        if (rebuilt) break;  // They are where they belong.
        const std::uint32_t slot = scene.valid(e) ? pool.slotOf(e & 0xFFFFFFu) : Pool<MeshRenderer>::kNone;
        if (slot == Pool<MeshRenderer>::kNone) continue;
        noteMoved(slot);
        writeInstance(scene, slot);
        noteMoved(slot);
        for (Frame& f : frames_) {
            if (f.dirtyChunks.size() <= slot / kChunk) f.dirtyChunks.resize(slot / kChunk + 1, 0);
            f.dirtyChunks[slot / kChunk] = 1;
        }
    }
    if (stats_.animated > 0) {
        for (const std::uint32_t slot : animatedSlots_) noteMoved(slot);
    }
    scene.consumeMoved();

    // Flag what moved since the last frame, and clear the flags of what came to rest.
    if (stats_.animated > 0) {
        const std::size_t moved = movers_.size();
        for (const std::uint32_t slot : animatedSlots_) {
            bool known = false;
            for (std::size_t i = 0; i < moved && !known; ++i) known = movers_[i].slot == slot;
            if (known) continue;
            Mover& m = movers_.emplace_back();
            m.slot = slot;
            std::memcpy(m.rows, instances_[slot].rows, sizeof(m.rows));
        }
    }
    for (const std::uint32_t slot : lastMovers_) setMoved(slot, false);
    lastMovers_.clear();
    for (const Mover& m : movers_) {
        setMoved(m.slot, true);
        lastMovers_.push_back(m.slot);
    }
    ensure(frame.buffers[PastRows], std::max<std::size_t>(instances_.size(), 1) * sizeof(Mover::rows), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
    for (const Mover& m : movers_) std::memcpy(static_cast<char*>(frame.buffers[PastRows].mapped) + m.slot * sizeof(m.rows), m.rows, sizeof(m.rows));

    const std::size_t bytes = instances_.size() * sizeof(GpuInstance);
    GpuBuffer& target = frame.buffers[Instances];
    if (ensure(target, std::max<std::size_t>(bytes, sizeof(GpuInstance)), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true)) frame.instancesStale = true;
    if (frame.instancesStale) {
        if (bytes > 0) std::memcpy(target.mapped, instances_.data(), bytes);
        frame.instancesStale = false;
        frame.dirtyChunks.assign(instances_.size() / kChunk + 1, 0);
        return;
    }
    for (std::size_t c = 0; c < frame.dirtyChunks.size(); ++c) {
        if (frame.dirtyChunks[c] == 0) continue;
        frame.dirtyChunks[c] = 0;
        const std::size_t first = c * kChunk;
        if (first >= instances_.size()) continue;
        const std::size_t count = std::min<std::size_t>(kChunk, instances_.size() - first);
        std::memcpy(static_cast<GpuInstance*>(target.mapped) + first, instances_.data() + first, count * sizeof(GpuInstance));
    }
}

void SceneRenderer::gatherLights(World& world, Frame& frame) {
    ORANGE_PROFILE("lights");
    std::vector<GpuLight> list;
    Pool<Light>& pool = world.scene.pool<Light>();
    for (std::size_t i = 0; i < pool.size() && list.size() < 4096; ++i) {
        const Light& l = pool.data()[i];
        const Entity e = pool.entities()[i];
        if (l.type == Light::Directional || l.intensity <= 0 || !world.scene.activeInHierarchy(e)) continue;
        const Mat4& m = world.scene.transform(e).display;
        const Vec3 d = normalizedOrZero(transformDirection(m, Vec3{0, 0, -1}));
        const Vec4 c = color4(l.color, 0);
        const float outer = std::cos(radians(l.outerAngle));
        const float inner = std::max(std::cos(radians(std::min(l.innerAngle, l.outerAngle))), outer + 1e-3f);
        float shadow = 0;
        if (const auto s = shadowLights_.find(e); s != shadowLights_.end()) {
            bool ready = true;
            for (int k = 0; k < s->second.count; ++k) ready = ready && shadowTiles_[static_cast<std::size_t>(s->second.base + k)].valid;
            if (ready) shadow = static_cast<float>(s->second.base + 1);
        }
        list.push_back(GpuLight{{m.m[3][0], m.m[3][1], m.m[3][2], l.range},
                                {c.x * l.intensity, c.y * l.intensity, c.z * l.intensity, l.type == Light::Spot ? 1.0f : 0.0f},
                                {d.x, d.y, d.z, outer},
                                {inner, shadow, l.bounces ? 1.0f : 0.0f, 0}});
    }
    stats_.lights = static_cast<std::uint32_t>(list.size());
    // Those that can reach the grid of bounced light come first.
    Bounce& b = bounce_;
    const float half = b.cell * kBounceCells / 2;
    const Vec3 middle = b.corner + Vec3{half, half, half};
    const auto apart = [&](const GpuLight& l) {
        const Vec3 d{std::max(std::fabs(l.positionRange[0] - middle.x) - half, 0.0f), std::max(std::fabs(l.positionRange[1] - middle.y) - half, 0.0f), std::max(std::fabs(l.positionRange[2] - middle.z) - half, 0.0f)};
        return lengthSquared(d);
    };
    const auto reaching = std::stable_partition(list.begin(), list.end(), [&](const GpuLight& l) { return l.params[2] > 0 && apart(l) < l.positionRange[3] * l.positionRange[3]; });
    if (reaching - list.begin() > kBounceLamps) {
        std::stable_sort(list.begin(), reaching, [&](const GpuLight& x, const GpuLight& y) { return apart(x) < apart(y); });
    }
    b.lamps = static_cast<std::uint32_t>(std::min<std::ptrdiff_t>(reaching - list.begin(), kBounceLamps));
    std::uint64_t state = 14695981039346656037ull;
    for (std::uint32_t i = 0; i < b.lamps; ++i) {
        GpuLight l = list[i];
        l.params[1] = 0;  // Which shadow map it has does not matter.
        std::uint32_t bits[sizeof(GpuLight) / 4];
        std::memcpy(bits, &l, sizeof bits);
        for (const std::uint32_t v : bits) state = (state ^ v) * 1099511628211ull;
    }
    b.lampsDirty = b.lampsDirty || state != b.lampState;
    b.lampState = state;
    ensure(frame.buffers[Lights], std::max<std::size_t>(list.size(), 1) * sizeof(GpuLight), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
    if (!list.empty()) std::memcpy(frame.buffers[Lights].mapped, list.data(), list.size() * sizeof(GpuLight));
}

void SceneRenderer::gatherWater(World& world, Frame& frame, const Vec3& eye) {
    waters_ = 0;
    below_ = nullptr;
    Scene& scene = world.scene;
    Pool<Water>& pool = scene.pool<Water>();
    std::vector<std::pair<float, GpuWater>> list;
    for (std::size_t i = 0; settings.water && settings.view == DebugView::Lit && i < pool.size(); ++i) {
        const Water& w = pool.data()[i];
        const Entity e = pool.entities()[i];
        const Mat4& m = scene.transform(e).display;
        const Vec3 x{m.m[0][0], 0, m.m[0][2]};
        const Vec3 z{m.m[2][0], 0, m.m[2][2]};
        const float sx = lengthSquared(x) * w.width * 0.5f;
        const float sz = lengthSquared(z) * w.length * 0.5f;
        if (sx <= 0 || sz <= 0 || !scene.activeInHierarchy(e)) continue;
        const Vec3 center{m.m[3][0], m.m[3][1], m.m[3][2]};
        const Vec3 hx = x * (w.width * 0.5f);
        const Vec3 hz = z * (w.length * 0.5f);
        const auto outside = [&](const Vec4& p) {
            return p.x * center.x + p.y * center.y + p.z * center.z + p.w < -(std::fabs(p.x * hx.x + p.z * hx.z) + std::fabs(p.x * hz.x + p.z * hz.z) + std::fabs(p.y) * w.waveHeight);
        };
        const bool inside = coversWater(w, m, eye.x, eye.z);
        float level = center.y;
        const bool below = inside && waterAt(scene, world.time, eye.x, eye.z, level) && eye.y < level && eye.y > center.y - 1000;
        if (below) below_ = &w;
        if (std::any_of(cullPlanes_.begin(), cullPlanes_.end(), outside)) continue;
        float far = 0;
        for (const float a : {-1.0f, 1.0f}) {
            for (const float b : {-1.0f, 1.0f}) {
                const Vec3 corner = center + hx * a + hz * b;
                far = std::max(far, std::hypot(corner.x - eye.x, corner.z - eye.z));
            }
        }
        const Vec4 c = color4(w.color, 0);
        const auto map = [&](const char* name) { return static_cast<float>(assets_->texture(name, false)); };
        const float above = std::fabs(eye.y - center.y);
        GpuWater g{{x.x / sx, x.z / sx, 0, -(center.x * x.x + center.z * x.z) / sx},
                   {z.x / sz, z.z / sz, 0, -(center.x * z.x + center.z * z.z) / sz},
                   {c.x, c.y, c.z, w.clarity},
                   {center.y, w.choppiness, w.foam, w.ripples},
                   {std::min(far * 1.02f + 1, 20000.0f), std::clamp(above, 0.6f, far * 0.5f + 0.6f), below ? 1.0f : 0.0f, map("builtin:bumps")},
                   {w.caustics, map("builtin:noise"), static_cast<float>(std::fmod(world.time, 3600.0)) * w.waveSpeed, w.roughness},
                   {}};
        const std::array<Wave, kWaves> waves = wavesOf(w, world.time);
        std::copy(waves.begin(), waves.end(), g.waves);
        list.emplace_back(length(center - eye), g);
    }
    std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    if (list.size() > 16) list.erase(list.begin(), list.end() - 16);
    ensure(frame.buffers[Waters], std::max<std::size_t>(list.size(), 1) * sizeof(GpuWater), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
    for (std::size_t i = 0; i < list.size(); ++i) std::memcpy(static_cast<GpuWater*>(frame.buffers[Waters].mapped) + i, &list[i].second, sizeof(GpuWater));
    waters_ = static_cast<std::uint32_t>(list.size());
    if (waters_ > 0 && (images_[Behind].width != width_ || images_[Behind].height != height_)) {
        vk_->retire(images_[Behind]);
        ImageDesc d;
        d.format = kHdrFormat;
        d.width = width_;
        d.height = height_;
        d.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        vk_->createImage(d, images_[Behind]);
        tracks_["behind"] = Track{};
    }
}

std::uint32_t SceneRenderer::gatherDecals(World& world, Frame& frame) {
    Pool<Decal>& pool = world.scene.pool<Decal>();
    std::vector<std::pair<float, GpuDecal>> list;
    for (std::size_t i = 0; settings.decals && i < pool.size(); ++i) {
        const Decal& d = pool.data()[i];
        const Entity e = pool.entities()[i];
        if (d.opacity <= 0 || d.material.empty() || !world.scene.activeInHierarchy(e)) continue;
        Mat4 m = world.scene.transform(e).display;
        const Vec3 center{m.m[3][0], m.m[3][1], m.m[3][2]};
        if (const Entity on = world.scene.transform(e).parent; d.fixed.x > 0 && on != kNoEntity) {
            Vec3 p, scale;
            Quat turn;
            decomposeTransform(world.scene.transform(on).display, p, turn, scale);
            m = composeTransform(center, turn * world.scene.transform(e).rotation, d.fixed);
        }
        const Vec3 x = transformDirection(m, Vec3{0.5f, 0, 0}), y = transformDirection(m, Vec3{0, 0.5f, 0}), z = transformDirection(m, Vec3{0, 0, 0.5f});
        if (std::fabs(dot(x, cross(y, z))) < 1e-12f) continue;
        const float radius = std::sqrt(lengthSquared(x) + lengthSquared(y) + lengthSquared(z));
        const bool seen = std::all_of(cullPlanes_.begin(), cullPlanes_.end(), [&](const Vec4& p) { return p.x * center.x + p.y * center.y + p.z * center.z + p.w > -radius; });
        if (!seen) continue;
        const float fade = d.life > 0 && d.fade > 0 ? std::clamp((d.life - d.age) / d.fade, 0.0f, 1.0f) : 1.0f;
        const Mat4 inv = inverse(m);
        const Vec3 up = normalizedOrZero(cross(z, x)) * (dot(cross(z, x), y) < 0 ? -1.0f : 1.0f);
        // A material that was loaded just now is not in the table of this frame yet, so it shows from the next one on.
        const std::uint32_t material = static_cast<std::uint32_t>(assets_->material(d.material));
        if (material >= materialMaps_.size()) continue;
        GpuDecal& g = list.emplace_back(d.order, GpuDecal{}).second;
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 4; ++c) g.rows[r * 4 + c] = inv.m[c][r];
        }
        const float numbers[12] = {center.x, center.y, center.z, radius, up.x, up.y, up.z, 0, d.opacity * fade, std::cos(radians(std::min(d.maxAngle, 179.0f))) - 0.15f, 0, 0};
        std::memcpy(g.sphere, numbers, sizeof numbers);
        g.material[0] = material;
        {
            const float side = 2 * std::sqrt(std::max(lengthSquared(x), lengthSquared(z)));
            const float pixels = side * cullScale_ / std::max(length(center - cullEye_) - radius, 0.1f);
            for (const std::uint32_t id : materialMaps_[g.material[0]].maps) {
                if (id >= streams_.size()) continue;
                streams_[id].pixels = std::max(streams_[id].pixels, pixels / std::max(materialMaps_[g.material[0]].uvScale, 1e-4f));
                streams_[id].seen = frameNumber_;
            }
        }
    }
    std::stable_sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (list.size() > 4096) list.resize(4096);
    ensure(frame.buffers[Decals], std::max<std::size_t>(list.size(), 1) * sizeof(GpuDecal), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
    for (std::size_t i = 0; i < list.size(); ++i) std::memcpy(static_cast<GpuDecal*>(frame.buffers[Decals].mapped) + i, &list[i].second, sizeof(GpuDecal));
    return static_cast<std::uint32_t>(list.size());
}

void SceneRenderer::planBounceLight(const Environment& env, const RenderView& view, const Vec3& toSun, const Vec3& sunColor) {
    Bounce& b = bounce_;
    b.draw = b.fresh = b.gather = b.relight = false;
    constexpr float kCells = static_cast<float>(kBounceCells);
    constexpr float kStep = 4;  // Cells the grid moves by.
    constexpr int kSweeps = kBounceSettle + 24;
    const float cell = 2 * std::max(env.bounceDistance, 4.0f) / kCells;
    const float step = cell * kStep;
    // Most of the grid goes in front of the camera.
    const Vec3 middle = view.camera.position + rotate(view.camera.rotation, Vec3{0, 0, -1}) * (cell * kCells * 0.25f);
    const auto snap = [&](float v) { return std::round(v / step - kCells / kStep / 2) * step; };
    const Vec3 corner{snap(middle.x), snap(middle.y), snap(middle.z)};
    const Vec3 shift = corner - b.corner;
    // A little slack keeps the grid from jumping back and forth.
    const bool left = !b.valid || b.cell != cell || std::max({std::fabs(shift.x), std::fabs(shift.y), std::fabs(shift.z)}) > step * 1.5f;

    const Vec3 center = b.corner + Vec3{1, 1, 1} * (cell * kCells / 2);
    const float radius = cell * kCells * 0.8660254f;
    // Things smaller than a cell hardly change the result.
    for (std::size_t m = 0; m < movedCasters_.size() && !b.dirty; ++m) {
        const float reach = radius + movedCasters_[m].radius;
        b.dirty = movedCasters_[m].radius > cell * 0.75f && distanceSquared(movedCasters_[m].center, center) < reach * reach;
    }
    b.dirty = b.dirty || castersChanged_ || b.materials != assets_->materialVersion || lengthSquared(toSun - b.toSun) > 0;
    const std::array<float, 16> light{env.skyTop.x, env.skyTop.y, env.skyTop.z, env.skyIntensity, env.skyHorizon.x, env.skyHorizon.y, env.skyHorizon.z, env.ambient,
                                      env.ground.x, env.ground.y, env.ground.z, env.bounce, sunColor.x, sunColor.y, sunColor.z, 0};
    // Switched off, it still notes what changed, so that switching it on again continues where it was.
    b.enabled = settings.bounceLight && env.bounce > 0 && !instances_.empty();
    if (!b.enabled) return;
    if (light != b.light) b.sweep = 0;
    b.light = light;

    ++b.age;
    if (left || (b.dirty && b.age >= 4)) {
        if (!b.valid || b.cell != cell) b.usable = false;
        b.sweep = b.dirty || !b.usable ? 0 : std::min(b.sweep, kBounceSettle);
        b.draw = b.valid = true;
        b.fresh = left;
        b.dirty = false;
        b.age = 0;
        b.cell = cell;
        if (left) b.corner = corner;
        b.toSun = toSun;
        b.materials = assets_->materialVersion;
        const Vec3 from = lengthSquared(toSun) > 0.5f ? toSun : Vec3{0, 1, 0};
        const Mat4 rot = lookAt(Vec3{}, -from, std::fabs(from.y) > 0.99f ? Vec3{0, 0, 1} : Vec3{0, 1, 0});
        const Vec3 c = transformPoint(rot, b.corner + Vec3{1, 1, 1} * (cell * kCells / 2));
        const float texel = 2 * radius / static_cast<float>(kSunViewSize);
        b.matrix = orthographic(c.x - radius, c.x + radius, c.y - radius, c.y + radius, -(c.z + radius + 60.0f), -(c.z - radius)) * rot;
        b.inverse = inverse(b.matrix);
        b.scale = Vec4{1 / radius, 1 / radius, 1 / (radius * 2 + 60.0f), texel};
        b.sampleArea = texel * texel;
    }
    // A flickering torch changes all the time.
    ++b.lampAge;
    b.relight = b.draw || (b.lampsDirty && b.lampAge >= 2);
    if (b.relight) {
        if (b.lampsDirty) b.sweep = 0;
        b.lampsDirty = false;
        b.lampAge = 0;
    }
    b.gather = b.relight || b.sweep < kSweeps;
}

// Fits the cascades to the view and decides which ones have to be drawn again. Cascades are spheres around
// frustum slices, so their size does not depend on where the camera looks.
void SceneRenderer::planSunShadows(const RenderView& view, const Vec3& toSun, float distance, float* splits) {
    // Extra radius to move in, and the most frames that a moving caster may lag behind. Distant shadows cover
    // few pixels, so they can do with fewer updates.
    constexpr float kMargin[kCascades] = {0.0f, 0.06f, 0.10f, 0.14f};
    constexpr int kLag[kCascades] = {1, 1, 2, 4};
    const float aspect = static_cast<float>(width_) / static_cast<float>(height_);
    const float zn = view.camera.nearPlane;
    const float tanY = std::tan(radians(view.camera.fov) * 0.5f);
    const float tanX = tanY * aspect;
    const float k = tanX * tanX + tanY * tanY;
    const Mat4 rot = lookAt(Vec3{}, -toSun, std::fabs(toSun.y) > 0.99f ? Vec3{0, 0, 1} : Vec3{0, 1, 0});
    anyCascade_ = false;
    float start = zn;
    const auto draw = [&](Cascade& c, const Vec3& center, float radius) {
        c.draw = c.valid = anyCascade_ = true;
        c.dirty = false;
        c.age = 0;
        c.center = center;
        c.radius = radius;
        c.toSun = toSun;
        const float depth = radius * 2 + 60.0f;
        c.matrix = orthographic(center.x - radius, center.x + radius, center.y - radius, center.y + radius, -(center.z + radius + 60.0f), -(center.z - radius)) * rot;
        c.scale = Vec4{1 / radius, 1 / radius, 1 / depth, 2 * radius / static_cast<float>(settings.shadowResolution)};
    };
    for (std::uint32_t i = 0; i < kCascades; ++i) {
        const float p = static_cast<float>(i + 1) / static_cast<float>(kCascades);
        const float base = std::max(zn, 0.5f);
        const float split = mathLerp(base + (distance - base) * p, base * std::pow(distance / base, p), 0.8f);
        splits[i] = split;
        Cascade& c = cascades_[i];
        c.draw = false;
        if (!sunShadows_) {
            c.valid = false;
            continue;
        }
        // Smallest sphere through the slice corners.
        const float centerZ = std::min(split, 0.5f * (start + split) * (1 + k));
        const float needed = std::ceil(std::sqrt((split - centerZ) * (split - centerZ) + split * split * k) * 16.0f) / 16.0f;
        start = split;
        const float radius = settings.shadowCaching ? needed * (1 + kMargin[i]) : needed;
        const float texel = 2 * radius / static_cast<float>(settings.shadowResolution);
        const Vec3 wanted = transformPoint(rot, view.camera.position + rotate(view.camera.rotation, Vec3{0, 0, -centerZ}));
        // Whole texels, so edges do not shimmer.
        const Vec3 center{std::floor(wanted.x / texel) * texel, std::floor(wanted.y / texel) * texel, std::floor(wanted.z / texel) * texel};

        const bool turned = lengthSquared(toSun - c.toSun) > 0;
        c.dirty = c.dirty || castersChanged_ || turned;
        for (std::size_t m = 0; m < movedCasters_.size() && !c.dirty; ++m) {
            // Anything between the sun and the cascade counts, whatever its height.
            const Vec3 at = transformPoint(rot, movedCasters_[m].center);
            const float reach = c.radius + movedCasters_[m].radius;
            c.dirty = std::fabs(at.x - c.center.x) < reach && std::fabs(at.y - c.center.y) < reach && at.z > c.center.z - reach;
        }
        ++c.age;
        const float moved = length(wanted - c.center);
        const bool covered = c.valid && c.radius == radius && !turned && (kMargin[i] > 0 ? moved + needed <= c.radius : lengthSquared(center - c.center) == 0);
        const bool wait = c.valid && !castersChanged_ && c.age < kLag[i] && (covered || turned);
        if (settings.shadowCaching && ((covered && !c.dirty) || wait)) continue;
        draw(c, center, radius);
    }
    castersChanged_ = false;
    movedCasters_.clear();
}

void SceneRenderer::fillGlobals(World& world, const RenderView& view, Frame& frame) {
    ORANGE_PROFILE("view");
    const Environment& env = world.scene.environment;
    const float aspect = static_cast<float>(width_) / static_cast<float>(height_);
    GpuGlobals g{};
    g.view = viewMatrix(view.camera);
    g.proj = projectionMatrix(view.camera, aspect);
    g.viewProj = g.proj * g.view;
    const Vec3 eye = view.camera.position;
    const Vec3 forward = rotate(view.camera.rotation, Vec3{0, 0, -1});
    g.cleanViewProj = g.viewProj;
    g.invCleanViewProj = inverse(g.viewProj);
    // After a cut or a teleport nothing on screen has a history.
    const bool cut = distanceSquared(eye, previousEye_) > 25 || dot(forward, previousForward_) < 0.7f;
    if (cut) historyValid_ = airValid_ = adapted_ = false;
    g.previousViewProj = cut ? g.viewProj : previousViewProj_;
    previousViewProj_ = g.viewProj;
    previousEye_ = eye;
    previousForward_ = forward;
    g.target = Vec4{static_cast<float>(images_[Ldr].width), static_cast<float>(images_[Ldr].height), 1.0f / static_cast<float>(images_[Ldr].width), 1.0f / static_cast<float>(images_[Ldr].height)};
    if (!settings.frustumFreeze) {
        cullViewProj_ = g.viewProj;
        cullEye_ = eye;
    }
    if (temporal_) {
        // Halton points. Upscaling needs more of them to cover every output pixel.
        const auto halton = [](std::uint32_t i, std::uint32_t b) {
            float f = 1;
            float v = 0;
            for (; i > 0; i /= b) {
                f /= static_cast<float>(b);
                v += f * static_cast<float>(i % b);
            }
            return v;
        };
        const float ratio = std::max(g.target.x / static_cast<float>(width_), 1.0f);
        const std::uint32_t count = static_cast<std::uint32_t>(std::ceil(8 * ratio * ratio));
        const std::uint32_t i = static_cast<std::uint32_t>(frameNumber_ % count) + 1;
        const float x = (halton(i, 2) - 0.5f) / static_cast<float>(width_);
        const float y = (halton(i, 3) - 0.5f) / static_cast<float>(height_);
        g.jitter = Vec4{x, y, -std::log2(ratio), 0};
        for (auto& column : g.viewProj.m) {
            column[0] += 2 * x * column[3];
            column[1] -= 2 * y * column[3];
        }
    }
    g.invViewProj = inverse(g.viewProj);
    ++frameNumber_;
    const Mat4& c = cullViewProj_;
    const auto row = [&](int r) { return Vec4{c.m[0][r], c.m[1][r], c.m[2][r], c.m[3][r]}; };
    const Vec4 r0 = row(0);
    const Vec4 r1 = row(1);
    const Vec4 r2 = row(2);
    const Vec4 r3 = row(3);
    const auto plane = [](const Vec4& a, const Vec4& b, float s) {
        const Vec4 p{a.x + b.x * s, a.y + b.y * s, a.z + b.z * s, a.w + b.w * s};
        const float l = length(Vec3{p.x, p.y, p.z});
        return Vec4{p.x / l, p.y / l, p.z / l, p.w / l};
    };
    g.frustum[0] = plane(r3, r0, 1);
    g.frustum[1] = plane(r3, r0, -1);
    g.frustum[2] = plane(r3, r1, 1);
    g.frustum[3] = plane(r3, r1, -1);
    g.frustum[4] = plane(r3, r2, -1);  // Reversed depth: near is w - z >= 0.
    g.frustum[5] = Vec4{0, 0, 0, 1};
    std::copy(g.frustum, g.frustum + 5, cullPlanes_.begin());
    g.eye = Vec4{eye.x, eye.y, eye.z, static_cast<float>(world.time)};
    g.viewport = Vec4{static_cast<float>(width_), static_cast<float>(height_), 1.0f / static_cast<float>(width_), 1.0f / static_cast<float>(height_)};

    // The first active directional light is the sun.
    sunShadows_ = false;
    Pool<Light>& lights = world.scene.pool<Light>();
    for (std::size_t i = 0; i < lights.size(); ++i) {
        const Light& l = lights.data()[i];
        const Entity e = lights.entities()[i];
        if (l.type != Light::Directional || !world.scene.activeInHierarchy(e)) continue;
        const Vec3 to = normalizedOrZero(transformDirection(world.scene.transform(e).display, Vec3{0, 0, 1}));
        g.sunDirection = Vec4{to.x, to.y, to.z, l.intensity > 0 ? 1.0f : 0.0f};
        const Vec4 color = color4(l.color, 0);
        sunShadows_ = l.castShadows && settings.shadows && l.intensity > 0;
        g.sunColor = Vec4{color.x * l.intensity, color.y * l.intensity, color.z * l.intensity, sunShadows_ ? 1.0f : 0.0f};
        break;
    }

    const float zn = view.camera.nearPlane;
    planBounceLight(env, view, Vec3{g.sunDirection.x, g.sunDirection.y, g.sunDirection.z}, Vec3{g.sunColor.x, g.sunColor.y, g.sunColor.z});
    planSunShadows(view, Vec3{g.sunDirection.x, g.sunDirection.y, g.sunDirection.z}, std::max(env.shadowDistance, zn * 4), g.cascadeSplits);
    for (std::uint32_t i = 0; i < kCascades; ++i) {
        g.cascade[i] = cascades_[i].matrix;
        g.cascadeScale[i] = cascades_[i].scale;
    }

    g.cascade[kCascades] = bounce_.matrix;
    g.cascadeScale[kCascades] = bounce_.scale;
    g.bounceInverse = bounce_.inverse;
    g.bounceGrid = Vec4{bounce_.corner.x, bounce_.corner.y, bounce_.corner.z, bounce_.cell};
    g.bounceParams = Vec4{env.bounce, bounce_.enabled && bounce_.valid ? 1.0f : 0.0f, bounce_.sampleArea, settings.reflections && historyValid_ && temporal_ ? 1.0f : 0.0f};
    g.skyTop = color4(env.skyTop, env.skyIntensity);
    g.skyHorizon = color4(env.skyHorizon, env.ambient);
    g.ground = color4(env.ground, 0);
    g.fogColor = color4(env.fogColor, settings.fog ? env.fogDensity : 0.0f);
    gatherWater(world, frame, eye);
    if (below_ != nullptr && settings.fog) {
        // Under water everything drowns in its color, all the same at any height.
        const Vec4 tint = color4(below_->color, 0);
        const float grey = std::max((tint.x + tint.y + tint.z) / 3, 0.05f);
        g.fogColor = Vec4{tint.x * 0.16f, tint.y * 0.16f, tint.z * 0.16f, -std::log(std::min(grey, 0.9f)) * 0.7f / std::max(below_->clarity, 0.05f)};
    }
    air_ = settings.airLight && settings.fog && g.fogColor.w > 0 && env.fogLight > 0 && settings.view == DebugView::Lit;
    g.fogParams = Vec4{below_ != nullptr ? 0.0f : env.fogHeight, air_ ? std::max(env.shadowDistance, 10.0f) : 0.0f, env.fogLight, 0};
    g.post = Vec4{env.exposure, settings.bloom ? env.bloom : 0.0f, env.vignette, env.saturation};
    const bool ao = settings.ambientOcclusion && env.aoStrength > 0;
    g.ao = Vec4{env.aoStrength, env.aoRadius, ao ? 1.0f : 0.0f, settings.bounceLight && settings.fineBounces && settings.view == DebugView::Lit && historyValid_ && temporal_ ? env.bounce : 0.0f};
    cullScale_ = static_cast<float>(height_) * 0.5f * g.proj.m[1][1];
    g.lod = Vec4{cullScale_, settings.lodPixelError, zn, static_cast<float>(settings.forcedLod)};
    const float clusterNear = std::max(zn, 0.5f);
    const float scale = 23.0f / std::log2(200.0f / clusterNear);
    g.cluster = Vec4{scale, 1.0f - std::log2(clusterNear) * scale, clusterNear, 200.0f};
    const bool occlusion = settings.occlusionCulling && !settings.frustumFreeze;
    g.hiz = Vec4{static_cast<float>(images_[HiZ].width), static_cast<float>(images_[HiZ].height), static_cast<float>(images_[HiZ].mips), occlusion ? 1.0f : 0.0f};
    g.counts[0] = static_cast<std::uint32_t>(instances_.size());
    g.counts[1] = stats_.lights;
    g.counts[2] = static_cast<std::uint32_t>(assets_->meshes().size());
    g.counts[3] = static_cast<std::uint32_t>(settings.view);
    g.more[0] = gatherDecals(world, frame);
    // Where the draws of cut-out and two-sided objects start. They come after everything else, and only if there are any.
    passes_ = kLocalPass + static_cast<std::uint32_t>(shadowUpdates_.size());
    g.more[1] = thin_ > 0 ? passes_ * static_cast<std::uint32_t>(meshCapacity_) * kMaxLods : 0;
    ensure(frame.buffers[GlobalsBuffer], sizeof(GpuGlobals), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true);
    std::memcpy(frame.buffers[GlobalsBuffer].mapped, &g, sizeof(g));
}

// Lists the parts of the ground near the camera that are in view. The placing itself happens on the GPU.
void SceneRenderer::planGrass(World& world, const RenderView& view, Frame& frame) {
    ORANGE_PROFILE("grass");
    struct Plan {
        Vec4 map, form, wind;
        Vec4 benders[8];
        struct {
            Vec4 shape;
        } layers[4];
        Vec4 lakes[8];
        std::uint32_t counts[4];
    } plan{};
    constexpr float kTile = 4.0f;  // As in grass.glsl.
    constexpr std::uint32_t kBlocks = 48;
    constexpr std::uint32_t kNear = 98304;
    constexpr std::uint32_t kMiddle = 262144;
    constexpr std::uint32_t kAll = 786432;
    grassJobs_ = 0;
    Scene& scene = world.scene;
    const Vec3 eye = view.camera.position;
    const float reach = settings.grassDistance;
    std::vector<std::array<std::uint32_t, 4>>& jobs = grassPlan_;
    jobs.clear();
    std::vector<std::array<std::uint32_t, 4>> roads;
    static_assert(kTile == PathSystem::kTile);
    const auto halves = [](float a, float b) { return static_cast<std::uint32_t>(meshopt_quantizeHalf(a)) | static_cast<std::uint32_t>(meshopt_quantizeHalf(b)) << 16; };
    const TerrainAsset* ground = nullptr;
    Pool<Terrain>& terrains = scene.pool<Terrain>();
    for (std::size_t i = 0; settings.grass && i < terrains.size() && ground == nullptr; ++i) {
        const Terrain& t = terrains.data()[i];
        const Entity e = terrains.entities()[i];
        const TerrainAsset* asset = assets_->terrain(t.file);
        if (asset == nullptr || !scene.activeInHierarchy(e)) continue;
        const Mat4& w = scene.transform(e).world;
        const float sx = w.m[0][0];
        const float sz = w.m[2][2];
        const float half = asset->size() * 0.5f;
        if (sx <= 0 || sz <= 0 || std::fabs(eye.x - w.m[3][0]) > half * sx + reach || std::fabs(eye.z - w.m[3][2]) > half * sz + reach) continue;
        const std::string* names[4] = {&t.ground, &t.soil, &t.rock, &t.top};
        float densest = 0;
        for (int l = 0; l < 4; ++l) {
            const int id = assets_->material(names[l]->empty() ? "builtin:default" : *names[l]);
            const MaterialAsset& m = assets_->materials()[static_cast<std::size_t>(id)];
            const bool known = static_cast<std::size_t>(id) < materialMaps_.size();  // As with decals.
            const float density = known && m.grassHeight > 0 && m.program == nullptr ? std::clamp(m.grassDensity * settings.grassDensity, 0.0f, 1.0f) : 0.0f;
            plan.layers[l].shape = Vec4{density > 0 ? m.grassHeight : 0.0f, density, m.grassWidth, static_cast<float>(id)};
            densest = std::max(densest, density);
        }
        if (densest <= 0) continue;
        ground = asset;
        plan.map = Vec4{w.m[3][0] - half * sx, w.m[3][2] - half * sz, 1 / (asset->cell * sx), 1 / (asset->cell * sz)};
        plan.form = Vec4{static_cast<float>(asset->side()), w.m[3][1], w.m[1][1], reach};
        const auto tileOf = [&](float v) { return static_cast<int>(std::floor(v / kTile)); };
        for (int z = tileOf(std::max(eye.z - reach, plan.map.y)); z <= tileOf(std::min(eye.z + reach, w.m[3][2] + half * sz)); ++z) {
            for (int x = tileOf(std::max(eye.x - reach, plan.map.x)); x <= tileOf(std::min(eye.x + reach, w.m[3][0] + half * sx)); ++x) {
                Vec3 c{(static_cast<float>(x) + 0.5f) * kTile, 0, (static_cast<float>(z) + 0.5f) * kTile};
                const float flat = std::hypot(c.x - eye.x, c.z - eye.z) - kTile;
                if (flat > reach) continue;
                // Off to the side at any height, as long as the camera does not look straight up or down.
                if (std::any_of(cullPlanes_.begin(), cullPlanes_.begin() + 2, [&](const Vec4& p) { return std::fabs(p.y) < 0.05f && p.x * c.x + p.y * eye.y + p.z * c.z + p.w < -kTile - 0.05f * reach; })) continue;
                const int cx = static_cast<int>((static_cast<float>(x) * kTile - plan.map.x) * plan.map.z);
                const int cz = static_cast<int>((static_cast<float>(z) * kTile - plan.map.y) * plan.map.w);
                const int span = static_cast<int>(kTile * std::max(plan.map.z, plan.map.w)) + 1;
                const Vec2 range = asset->range(std::clamp(cx, 0, asset->cells - 1), std::clamp(cz, 0, asset->cells - 1), std::clamp(cx + span, 1, asset->cells), std::clamp(cz + span, 1, asset->cells));
                c.y = plan.form.y + (range.x + range.y) * 0.5f * plan.form.z;
                const float radius = std::hypot(kTile * 0.71f, (range.y - range.x) * 0.5f * plan.form.z) + 1.5f;
                const float away = std::max(length(c - eye) - radius, 0.0f);
                if (away > reach) continue;
                if (std::any_of(cullPlanes_.begin(), cullPlanes_.end(), [&](const Vec4& p) { return p.x * c.x + p.y * c.y + p.z * c.z + p.w < -radius; })) continue;
                // The same thinning as in the shader, for the nearest place of the tile.
                const float keep = std::clamp(std::pow(8.0f / std::max(away, 8.0f), 1.3f), 0.03f, 1.0f);
                const std::uint32_t blocks = std::min(kBlocks, static_cast<std::uint32_t>(std::ceil(static_cast<float>(kBlocks) * densest * keep)));
                std::uint32_t crossing = 0;
                if (const auto* pieces = world.paths.roadsIn(x, z)) {
                    const std::size_t count = std::min<std::size_t>(pieces->size(), 255);
                    crossing = static_cast<std::uint32_t>(count) << 24 | static_cast<std::uint32_t>(roads.size());
                    const float left = static_cast<float>(x) * kTile;
                    const float top = static_cast<float>(z) * kTile;
                    for (std::size_t k = 0; k < count; ++k) {
                        const PathSystem::RoadPiece& r = (*pieces)[k];
                        // Some blades lean over the edge.
                        roads.push_back({halves(r.from.x - left, r.from.y - top), halves(r.to.x - left, r.to.y - top), std::bit_cast<std::uint32_t>(r.half - 0.05f), 0});
                    }
                }
                for (std::uint32_t b = 0; b < blocks; ++b) jobs.push_back({static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z), b, crossing});
            }
        }
    }
    if (jobs.size() > 65535) jobs.resize(65535);
    grassJobs_ = static_cast<std::uint32_t>(jobs.size());
    if (grassJobs_ > 0) jobs.insert(jobs.end(), roads.begin(), roads.end());

    if (grassJobs_ > 0) {
        const float turn = radians(scene.environment.windDirection);
        plan.wind = Vec4{std::sin(turn), -std::cos(turn), scene.environment.windSpeed, static_cast<float>(std::fmod(world.time, 3600.0))};
        // Whoever walks through it.
        std::vector<std::pair<float, Vec4>> near;
        const auto bend = [&](Entity e, float radius) {
            const Mat4& w = scene.transform(e).display;
            const Vec3 p{w.m[3][0], w.m[3][1], w.m[3][2]};
            const float d = length(p - eye);
            if (d < 40 && scene.activeInHierarchy(e)) near.emplace_back(d, Vec4{p.x, p.y, p.z, radius});
        };
        Pool<CharacterController>& walkers = scene.pool<CharacterController>();
        for (std::size_t i = 0; i < walkers.size(); ++i) bend(walkers.entities()[i], walkers.data()[i].radius * 2.2f);
        Pool<NavAgent>& agents = scene.pool<NavAgent>();
        for (std::size_t i = 0; i < agents.size(); ++i) {
            if (scene.get<CharacterController>(agents.entities()[i]) == nullptr) bend(agents.entities()[i], agents.data()[i].radius * 2.2f + agents.data()[i].lift);
        }
        std::sort(near.begin(), near.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        for (std::size_t i = 0; i < std::min<std::size_t>(near.size(), 8); ++i) plan.benders[plan.counts[0]++] = near[i].second;
        plan.counts[1] = grassJobs_;
        for (std::uint32_t i = 0; i < std::min(waters_, 4u); ++i) {
            const GpuWater& w = static_cast<const GpuWater*>(frame.buffers[Waters].mapped)[waters_ - 1 - i];  // The closest ones.
            plan.lakes[i * 2] = Vec4{w.rowX[0], w.shape[0], w.rowX[1], w.rowX[3]};
            plan.lakes[i * 2 + 1] = Vec4{w.rowZ[0], 0, w.rowZ[1], w.rowZ[3]};
            ++plan.counts[2];
        }
        if (frame.groundOf != ground || frame.groundVersion != ground->version) {
            frame.groundOf = ground;
            frame.groundVersion = ground->version;
            const std::size_t points = ground->heights.size();
            ensure(frame.buffers[Ground], points * 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
            auto* out = static_cast<std::uint32_t*>(frame.buffers[Ground].mapped);
            for (std::size_t i = 0; i < points; ++i) {
                std::memcpy(out + i * 2, &ground->heights[i], 4);
                out[i * 2 + 1] = ground->weights[i];
            }
        }
    }
    const VkBufferUsageFlags storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    ensure(frame.buffers[Ground], 8, storage, true);
    ensure(frame.buffers[GrassPlan], sizeof(Plan) + std::max<std::size_t>(jobs.size(), 1) * 16, storage, true);
    std::memcpy(frame.buffers[GrassPlan].mapped, &plan, sizeof plan);
    if (!jobs.empty()) std::memcpy(static_cast<std::uint8_t*>(frame.buffers[GrassPlan].mapped) + sizeof plan, jobs.data(), jobs.size() * 16);
    ensure(shared_[Blades], VkDeviceSize{grassJobs_ > 0 ? kAll : 1u} * 32, storage, false);
    ensure(shared_[GrassArgs], 64, storage | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, false);
    ensure(frame.buffers[GrassArgsTemplate], 64, 0, true);
    const VkDrawIndirectCommand draws[3] = {{9, 0, 0, 0}, {5, 0, 0, kNear}, {3, 0, 0, kNear + kMiddle}};
    std::memcpy(frame.buffers[GrassArgsTemplate].mapped, draws, sizeof draws);
}

void SceneRenderer::updateDescriptors(Frame& frame) {
    const VkBuffer buffers[11] = {frame.buffers[GlobalsBuffer].handle, frame.buffers[Instances].handle, frame.buffers[Meshes].handle, frame.buffers[Materials].handle,
                                  frame.buffers[Lights].handle, shared_[Visible].handle, shared_[DrawArgs].handle, shared_[Visibility].handle,
                                  shared_[Clusters].handle, shared_[Stats].handle, shared_[Particles].handle};
    VkDescriptorBufferInfo infos[11];
    std::vector<VkWriteDescriptorSet> writes;
    for (std::uint32_t i = 0; i < 11; ++i) {
        infos[i] = {buffers[i], 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = frame.set;
        w.dstBinding = i;
        w.descriptorCount = 1;
        w.descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo = &infos[i];
        writes.push_back(w);
    }
    std::vector<VkDescriptorImageInfo> images;
    if (frame.texturesWritten < textures_.size()) {
        for (std::size_t i = frame.texturesWritten; i < textures_.size(); ++i) images.push_back({linearRepeat_, textures_[i].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = frame.set;
        w.dstBinding = 11;
        w.dstArrayElement = frame.texturesWritten;
        w.descriptorCount = static_cast<std::uint32_t>(images.size());
        w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        w.pImageInfo = images.data();
        writes.push_back(w);
        frame.texturesWritten = static_cast<std::uint32_t>(textures_.size());
    }
    const VkDescriptorBufferInfo extra[] = {{skins_.handle, 0, VK_WHOLE_SIZE}, {frame.buffers[Palettes].handle, 0, VK_WHOLE_SIZE}, {frame.buffers[ShadowViews].handle, 0, VK_WHOLE_SIZE},
                                            {frame.buffers[PastRows].handle, 0, VK_WHOLE_SIZE}, {frame.buffers[PastPalettes].handle, 0, VK_WHOLE_SIZE}, {shared_[BounceCells].handle, 0, VK_WHOLE_SIZE},
                                            {frame.buffers[GrassPlan].handle, 0, VK_WHOLE_SIZE}, {frame.buffers[Ground].handle, 0, VK_WHOLE_SIZE}, {shared_[Blades].handle, 0, VK_WHOLE_SIZE}, {shared_[GrassArgs].handle, 0, VK_WHOLE_SIZE}, {shared_[Exposure].handle, 0, VK_WHOLE_SIZE}, {frame.buffers[Decals].handle, 0, VK_WHOLE_SIZE}, {frame.buffers[Waters].handle, 0, VK_WHOLE_SIZE},
                                            {frame.buffers[ParticleBirths].handle, 0, VK_WHOLE_SIZE}, {frame.buffers[ParticleLooks].handle, 0, VK_WHOLE_SIZE}, {shared_[ParticleOrder].handle, 0, VK_WHOLE_SIZE}, {shapes_.handle, 0, VK_WHOLE_SIZE}, {frame.buffers[Programs].handle, 0, VK_WHOLE_SIZE}};
    for (std::uint32_t i = 0; i < std::size(extra); ++i) {
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = frame.set;
        w.dstBinding = 12 + i;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo = &extra[i];
        writes.push_back(w);
    }
    vkUpdateDescriptorSets(vk_->device, static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
}

void SceneRenderer::collectResults(Frame& frame) {
    if (!frame.pending) return;
    frame.pending = false;
    const std::uint32_t count = static_cast<std::uint32_t>(frame.timedPasses.size()) * 2;
    std::vector<std::uint64_t> ticks(count);
    if (count > 0 && vk_->timestampPeriod > 0 &&
        vkGetQueryPoolResults(vk_->device, frame.timestamps, 0, count, count * 8, ticks.data(), 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        std::vector<PassTiming> fresh;
        double total = 0;
        for (std::size_t i = 0; i < frame.timedPasses.size(); ++i) {
            PassTiming t;
            t.name = frame.timedPasses[i];
            t.gpuMs = static_cast<double>(ticks[i * 2 + 1] - ticks[i * 2]) * vk_->timestampPeriod * 1e-6;
            t.smoothMs = t.gpuMs;
            for (const PassTiming& old : timings_) {
                if (old.name == t.name) t.smoothMs = old.smoothMs * 0.92 + t.gpuMs * 0.08;
            }
            total += t.gpuMs;
            fresh.push_back(std::move(t));
        }
        timings_ = std::move(fresh);
        stats_.gpuMs = total;
    }
    if (frame.pixelsPending) {
        std::uint64_t pixels = 0;
        if (vkGetQueryPoolResults(vk_->device, frame.pixelQuery, 0, 1, 8, &pixels, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) stats_.shadedPixels = pixels;
        frame.pixelsPending = false;
    }
    stats_.screenPixels = frame.screenPixels;
    GpuStats s;
    std::memcpy(&s, frame.buffers[StatsReadback].mapped, sizeof(s));
    readWishes(frame);
    stats_.drawnEarly = s.drawnEarly;
    stats_.drawnLate = s.drawnLate;
    stats_.frustumCulled = s.frustumCulled;
    stats_.occluded = s.occluded;
    stats_.shadowInstances = s.shadowInstances;
    stats_.triangles = s.triangles;
    stats_.shadowTriangles = s.shadowTriangles;
    stats_.lightReferences = s.lightRefs;
    std::copy(std::begin(s.lodCounts), std::end(s.lodCounts), stats_.lodCounts);
}

void SceneRenderer::bind(VkCommandBuffer cmd, PipelineId id) {
    vkCmdBindPipeline(cmd, id <= ParticlePlacePipe ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines_[id]);
}

void SceneRenderer::push(VkCommandBuffer cmd, const Push& data) {
    vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push), &data);
}

void SceneRenderer::pushImages(VkCommandBuffer cmd, bool compute, std::initializer_list<std::tuple<std::uint32_t, VkImageView, VkImageLayout, VkSampler>> sampled, VkImageView storage) {
    VkDescriptorImageInfo infos[7];
    VkWriteDescriptorSet writes[7];
    std::uint32_t n = 0;
    for (const auto& [binding, view, layout, sampler] : sampled) {
        infos[n] = {sampler, view, layout};
        writes[n] = VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[n].dstBinding = binding;
        writes[n].descriptorCount = 1;
        writes[n].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[n].pImageInfo = &infos[n];
        ++n;
    }
    if (storage != VK_NULL_HANDLE) {
        infos[n] = {VK_NULL_HANDLE, storage, VK_IMAGE_LAYOUT_GENERAL};
        writes[n] = VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[n].dstBinding = 4;
        writes[n].descriptorCount = 1;
        writes[n].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        writes[n].pImageInfo = &infos[n];
        ++n;
    }
    pushDescriptors_(cmd, compute ? VK_PIPELINE_BIND_POINT_COMPUTE : VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 1, n, writes);
}

void SceneRenderer::beginPass(VkCommandBuffer cmd, std::uint32_t w, std::uint32_t h, VkImageView color, bool clearColor, VkImageView depth, bool clearDepth, bool depthWrite, bool flip, float clearValue) {
    VkRenderingAttachmentInfo c{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    c.imageView = color;
    c.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    c.loadOp = clearColor ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    c.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    c.clearValue.color = {{clearValue, clearValue, clearValue, clearValue}};
    VkRenderingAttachmentInfo d{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    d.imageView = depth;
    d.imageLayout = depthWrite ? VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;
    d.loadOp = clearDepth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    d.storeOp = depthWrite ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_NONE;
    d.clearValue.depthStencil.depth = flip ? 0.0f : 1.0f;  // Scene depth is reversed, shadow maps are not.
    VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
    r.renderArea.extent = {w, h};
    r.layerCount = 1;
    r.colorAttachmentCount = color != VK_NULL_HANDLE ? 1 : 0;
    r.pColorAttachments = &c;
    r.pDepthAttachment = depth != VK_NULL_HANDLE ? &d : nullptr;
    vkCmdBeginRendering(cmd, &r);
    // Negative height puts +y up, so winding and matrices match the usual conventions.
    const VkViewport vp{0, static_cast<float>(h), static_cast<float>(w), -static_cast<float>(h), 0, 1};
    const VkRect2D scissor{{0, 0}, {w, h}};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
}

void SceneRenderer::bindGeometry(VkCommandBuffer cmd) {
    const VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertices_.handle, &zero);
    vkCmdBindIndexBuffer(cmd, indices_.handle, 0, VK_INDEX_TYPE_UINT32);
}

// Draws the culled objects of some passes. Rigid and skinned meshes use different vertex shaders.
void SceneRenderer::drawBatches(VkCommandBuffer cmd, PipelineId rigid, PipelineId skinned, PipelineId thin, std::uint32_t firstPass, std::uint32_t passes, int nodes) {
    for (const bool skin : {false, true}) {
        bool bound = false;
        for (std::size_t first = 0; first < perMesh_.size();) {
            if (perMesh_[first] == 0 || meshSlots_[first].skinned != skin) {
                ++first;
                continue;
            }
            std::size_t last = first + 1;
            while (last < perMesh_.size() && (perMesh_[last] == 0 || meshSlots_[last].skinned == skin)) ++last;
            if (!std::exchange(bound, true)) bind(cmd, skin ? skinned : rigid);
            for (std::uint32_t pass = firstPass; pass < firstPass + passes; ++pass) {
                const VkDeviceSize offset = (static_cast<VkDeviceSize>(pass) * meshCapacity_ + first) * kMaxLods * sizeof(VkDrawIndexedIndirectCommand);
                vkCmdDrawIndexedIndirect(cmd, shared_[DrawArgs].handle, offset, static_cast<std::uint32_t>(last - first) * kMaxLods, sizeof(VkDrawIndexedIndirectCommand));
            }
            first = last;
        }
    }
    if (thin_ == 0) return;
    VkPipeline bound = VK_NULL_HANDLE;
    for (std::size_t i = 0; i < nodeRows_.size(); ++i) {
        const NodeRow& row = nodeRows_[i];
        if (row.count == 0) continue;
        // Depth without holes is the same for everything.
        const bool own = nodes >= 3 || (nodes >= 0 && row.kind == NodeRow::Holes);
        const VkPipeline pipe = own ? nodesPipe(row.shader, nodes) : pipelines_[nodes >= 0 && row.kind == NodeRow::Solid ? skinned : thin];
        if (bound != pipe) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        bound = pipe;
        for (std::uint32_t pass = passes_ + firstPass; pass < passes_ + firstPass + passes; ++pass) {
            const VkDeviceSize offset = (static_cast<VkDeviceSize>(pass) * meshCapacity_ + meshCapacity_ - 1 - i) * kMaxLods * sizeof(VkDrawIndexedIndirectCommand);
            vkCmdDrawIndexedIndirect(cmd, shared_[DrawArgs].handle, offset, kMaxLods, sizeof(VkDrawIndexedIndirectCommand));
        }
    }
    bind(cmd, thin);
    for (std::size_t first = 0; first < thinPerMesh_.size();) {
        if (thinPerMesh_[first] == 0) {
            ++first;
            continue;
        }
        std::size_t last = first + 1;
        while (last < thinPerMesh_.size() && thinPerMesh_[last] > 0) ++last;
        for (std::uint32_t pass = passes_ + firstPass; pass < passes_ + firstPass + passes; ++pass) {
            const VkDeviceSize offset = (static_cast<VkDeviceSize>(pass) * meshCapacity_ + first) * kMaxLods * sizeof(VkDrawIndexedIndirectCommand);
            vkCmdDrawIndexedIndirect(cmd, shared_[DrawArgs].handle, offset, static_cast<std::uint32_t>(last - first) * kMaxLods, sizeof(VkDrawIndexedIndirectCommand));
        }
        first = last;
    }
}

void SceneRenderer::dispatchCull(VkCommandBuffer cmd, std::uint32_t mode, std::uint32_t pass, std::uint32_t argsPass) {
    Push p;
    p.mode = mode;
    p.pass = pass;
    p.argsBase = argsPass * static_cast<std::uint32_t>(meshCapacity_) * kMaxLods;
    push(cmd, p);
    vkCmdDispatch(cmd, (static_cast<std::uint32_t>(instances_.size()) + 63) / 64, 1, 1);
}

void SceneRenderer::barriersFor(VkCommandBuffer cmd, const CompiledRenderPass& pass) {
    std::vector<VkImageMemoryBarrier2> images;
    VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    bool anyMemory = false;
    for (const RenderGraphBarrier& b : pass.prePassBarriers) {
        Track& track = tracks_[b.resourceName];
        const auto it = graphImages_.find(b.resourceName);
        const bool image = it != graphImages_.end();
        const bool depth = image && isDepth(it->second);
        const StateInfo from = stateInfo(track.state, depth);
        const StateInfo to = stateInfo(b.stateAfter, depth);
        if (image) {
            VkImageMemoryBarrier2 m{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            m.srcStageMask = from.stage;
            m.srcAccessMask = from.access;
            m.dstStageMask = to.stage;
            m.dstAccessMask = to.access;
            // First use in a frame: old contents are not needed, so let the driver drop them, except for images that are caches.
            const bool keep = it->second == ShadowAtlas || it->second == Shadow || it->second == History || it->second == BounceVolume || it->second == AirPast;
            m.oldLayout = b.stateBefore == RenderResourceState::Undefined && !keep ? VK_IMAGE_LAYOUT_UNDEFINED : track.layout;
            m.newLayout = to.layout;
            m.srcQueueFamilyIndex = m.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            m.image = images_[static_cast<std::size_t>(it->second)].handle;
            m.subresourceRange = {static_cast<VkImageAspectFlags>(depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
            images.push_back(m);
        } else {
            memory.srcStageMask |= from.stage;
            memory.srcAccessMask |= from.access;
            memory.dstStageMask |= to.stage;
            memory.dstAccessMask |= to.access;
            anyMemory = true;
        }
        track.state = b.stateAfter;
        track.layout = to.layout;
    }
    if (images.empty() && !anyMemory) return;
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = static_cast<std::uint32_t>(images.size());
    d.pImageMemoryBarriers = images.data();
    d.memoryBarrierCount = anyMemory ? 1 : 0;
    d.pMemoryBarriers = &memory;
    vkCmdPipelineBarrier2(cmd, &d);
}

void SceneRenderer::buildGraph(bool selection, bool hasTransparent) {
    const bool ao = settings.ambientOcclusion;
    const bool bloom = settings.bloom && settings.view == DebugView::Lit;
    const std::uint64_t key = (selection ? 1u : 0u) | (hasTransparent ? 2u : 0u) | (ao ? 4u : 0u) | (bloom ? 8u : 0u) | (anyCascade_ ? 16u : 0u) | (shadowUpdates_.empty() ? 0u : 32u) | (temporal_ ? 64u : 0u) | (movers_.empty() ? 0u : 128u) | (bounce_.draw ? 256u : 0u) | (bounce_.gather ? 512u : 0u) | (grassJobs_ > 0 ? 1024u : 0u) | (air_ ? 2048u : 0u) | (lens_ ? 4096u : 0u) | (adapts_ ? 8192u : 0u) | (waters_ > 0 ? 16384u : 0u) | (particles_ > 0 ? 32768u : 0u);
    if (key == graphKey_) return;
    graphKey_ = key;

    using A = RenderResourceAccess;
    using S = RenderResourceState;
    const auto read = [](const char* n, S s) { return RenderResourceUsage{n, A::Read, s}; };
    const auto write = [](const char* n, S s) { return RenderResourceUsage{n, A::Write, s}; };
    const auto modify = [](const char* n, S s) { return RenderResourceUsage{n, A::ReadWrite, s}; };
    std::vector<RenderPassNodeDesc> n;
    n.push_back({"prepare", true, {}, {write("draw_args", S::TransferDst), write("gpu_stats", S::TransferDst), write("visibility", S::TransferDst)}});
    n.push_back({"cull_early", true, {"prepare"}, {modify("draw_args", S::UnorderedAccess), modify("visible_list", S::UnorderedAccess), modify("gpu_stats", S::UnorderedAccess), modify("visibility", S::UnorderedAccess), read("hiz", S::ShaderResource)}});
    n.push_back({"depth_early", true, {"cull_early"}, {read("draw_args", S::IndirectArgument), read("visible_list", S::ShaderResource), write("depth", S::DepthStencilTarget)}});
    n.push_back({"depth_pyramid", true, {"depth_early"}, {read("depth", S::ShaderResource), write("hiz", S::UnorderedAccess)}});
    n.push_back({"cull_late", true, {"depth_pyramid"}, {read("hiz", S::ShaderResource), modify("draw_args", S::UnorderedAccess), modify("visible_list", S::UnorderedAccess), modify("gpu_stats", S::UnorderedAccess), modify("visibility", S::UnorderedAccess)}});
    n.push_back({"grass", grassJobs_ > 0, {"cull_late"}, {read("hiz", S::ShaderResource), write("grass_args", S::UnorderedAccess), write("grass_blades", S::UnorderedAccess), modify("gpu_stats", S::UnorderedAccess)}});
    n.push_back({"depth_late", true, {"cull_late", "grass"}, {read("draw_args", S::IndirectArgument), read("visible_list", S::ShaderResource), read("grass_args", S::IndirectArgument), read("grass_blades", S::ShaderResource), modify("depth", S::DepthStencilTarget)}});
    n.push_back({"shadows", anyCascade_, {"depth_late"}, {read("draw_args", S::IndirectArgument), read("visible_list", S::ShaderResource), modify("shadow_map", S::DepthStencilTarget)}});
    n.push_back({"local_shadows", !shadowUpdates_.empty(), {"depth_late"}, {read("draw_args", S::IndirectArgument), read("visible_list", S::ShaderResource), modify("shadow_atlas", S::DepthStencilTarget)}});
    n.push_back({"sun_view", bounce_.draw, {"cull_late"}, {read("draw_args", S::IndirectArgument), read("visible_list", S::ShaderResource), write("sun_view", S::RenderTarget), write("sun_view_depth", S::DepthStencilTarget)}});
    n.push_back({"bounce_gather", bounce_.gather, {"sun_view"}, {read("sun_view", S::ShaderResource), read("bounce_light", S::ShaderResource), write("bounce_cells", S::UnorderedAccess)}});
    n.push_back({"bounce_light", bounce_.gather, {"bounce_gather"}, {read("bounce_cells", S::ShaderResource), write("bounce_light", S::UnorderedAccess)}});
    n.push_back({"light_clusters", true, {"cull_late", "grass"}, {write("clusters", S::UnorderedAccess), modify("gpu_stats", S::UnorderedAccess)}});
    n.push_back({"ambient_occlusion", ao, {"depth_late"}, {read("depth", S::ShaderResource), read("history", S::ShaderResource), write("ao_raw", S::UnorderedAccess)}});
    n.push_back({"occlusion_blur", ao, {"ambient_occlusion"}, {read("depth", S::ShaderResource), read("ao_raw", S::ShaderResource), write("ao", S::UnorderedAccess)}});
    n.push_back({"air_light", air_, {"shadows", "local_shadows", "light_clusters"}, {read("shadow_map", S::ShaderResource), read("shadow_atlas", S::ShaderResource), read("clusters", S::ShaderResource), read("air_past", S::ShaderResource), write("air_now", S::UnorderedAccess)}});
    n.push_back({"air_sum", air_, {"air_light"}, {read("air_now", S::ShaderResource), write("air", S::UnorderedAccess)}});
    n.push_back({"lighting", true, {"shadows", "local_shadows", "light_clusters", "occlusion_blur", "bounce_light", "air_sum"}, {read("history", S::ShaderResource), read("bounce_light", S::ShaderResource), read("draw_args", S::IndirectArgument), read("grass_args", S::IndirectArgument), read("grass_blades", S::ShaderResource), read("visible_list", S::ShaderResource), read("depth", S::DepthStencilRead), read("shadow_map", S::ShaderResource), read("shadow_atlas", S::ShaderResource), read("ao", S::ShaderResource), read("clusters", S::ShaderResource), write("hdr_color", S::RenderTarget)}});
    n.push_back({"water_behind", waters_ > 0, {"lighting"}, {read("hdr_color", S::TransferSrc), write("behind", S::TransferDst)}});
    n.push_back({"water", waters_ > 0, {"water_behind"}, {read("behind", S::ShaderResource), read("history", S::ShaderResource), read("bounce_light", S::ShaderResource), read("depth", S::DepthStencilRead), read("shadow_map", S::ShaderResource), read("shadow_atlas", S::ShaderResource), read("clusters", S::ShaderResource), modify("hdr_color", S::RenderTarget)}});
    n.push_back({"particles", hasTransparent && particles_ > 0, {"cull_late"}, {write("particle_list", S::UnorderedAccess)}});
    n.push_back({"transparent", hasTransparent, {"lighting", "water", "particles"}, {read("particle_list", S::ShaderResource), read("history", S::ShaderResource), read("bounce_light", S::ShaderResource), read("depth", S::DepthStencilRead), read("shadow_map", S::ShaderResource), read("shadow_atlas", S::ShaderResource), read("clusters", S::ShaderResource), modify("hdr_color", S::RenderTarget)}});
    const char* const sharp = temporal_ ? "resolved" : "hdr_color";
    const char* const picture = lens_ ? "lens" : sharp;
    n.push_back({"velocity", (temporal_ || lens_) && !movers_.empty(), {"lighting"}, {read("draw_args", S::IndirectArgument), read("visible_list", S::ShaderResource), read("depth", S::DepthStencilRead), write("velocity", S::RenderTarget)}});
    n.push_back({"temporal", temporal_, {"transparent", "water", "velocity"}, {read("hdr_color", S::ShaderResource), read("depth", S::ShaderResource), read("velocity", S::ShaderResource), read("history", S::ShaderResource), write("resolved", S::UnorderedAccess)}});
    n.push_back({"lens", lens_, {"transparent", "water", "temporal", "velocity"}, {read(sharp, S::ShaderResource), read("depth", S::ShaderResource), read("velocity", S::ShaderResource), write("lens", S::UnorderedAccess)}});
    n.push_back({"bloom", bloom, {"transparent", "water", "temporal", "lens"}, {read(picture, S::ShaderResource), write("bloom", S::UnorderedAccess)}});
    n.push_back({"exposure", adapts_ && bloom, {"bloom"}, {read("bloom", S::ShaderResource), modify("exposure", S::UnorderedAccess)}});
    n.push_back({"selection", selection, {}, {write("selection_mask", S::RenderTarget)}});
    n.push_back({"post", true, {"bloom", "exposure", "selection", "temporal", "lens"}, {read("exposure", S::ShaderResource), read(picture, S::ShaderResource), read("bloom", S::ShaderResource), read("selection_mask", S::ShaderResource), write("backbuffer", S::RenderTarget)}});
    n.push_back({"overlay", true, {"post"}, {read("depth", S::DepthStencilRead), modify("backbuffer", S::RenderTarget)}});
    n.push_back({"present", true, {"overlay"}, {read("backbuffer", S::ShaderResource), read("gpu_stats", S::TransferSrc)}});
    if (air_) {
        for (RenderPassNodeDesc& pass : n) {
            if (std::strcmp(pass.name, "lighting") == 0 || std::strcmp(pass.name, "transparent") == 0 || std::strcmp(pass.name, "water") == 0) pass.resources.push_back(read("air", S::ShaderResource));
        }
    }
    if (!graph_.build(std::move(n))) ORANGE_ERROR("Render graph: %s", graph_.lastError().c_str());
}

void SceneRenderer::render(VkCommandBuffer cmd, World& world, const RenderView& view) {
    const auto started = std::chrono::steady_clock::now();
    Frame& frame = frames_[vk_->frameIndex];

    adjustResolution();
    createTargets();
    if (images_[Shadow].width != static_cast<std::uint32_t>(settings.shadowResolution)) createShadowMap();
    collectResults(frame);
    assets_->compress = vk_->blockCompression;
    assets_->collect();

    world.animation.buildPalettes(world.scene, *assets_, view.camera.position, world.displayLag());
    stats_.animated = static_cast<std::uint32_t>(world.animation.posesBuilt());
    const std::vector<PaletteMatrix>& palettes = world.animation.palettes();
    ensure(frame.buffers[Palettes], std::max<std::size_t>(palettes.size(), 1) * sizeof(PaletteMatrix), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
    if (!palettes.empty()) std::memcpy(frame.buffers[Palettes].mapped, palettes.data(), palettes.size() * sizeof(PaletteMatrix));
    if (pastPalettes_.size() != palettes.size() || paletteLayout_ != world.animation.layoutVersion()) pastPalettes_ = palettes;
    ensure(frame.buffers[PastPalettes], std::max<std::size_t>(palettes.size(), 1) * sizeof(PaletteMatrix), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
    if (!palettes.empty()) std::memcpy(frame.buffers[PastPalettes].mapped, pastPalettes_.data(), palettes.size() * sizeof(PaletteMatrix));
    pastPalettes_ = palettes;
    collectGraphShaders(false);
    syncInstances(world, frame);
    while (meshCapacity_ < assets_->meshes().size() + nodeRows_.size()) {
        // The far end of the table moves, so everything there gets another number.
        meshCapacity_ *= 2;
        poolVersion_ = 0;
        syncInstances(world, frame);
    }
    if (waitForAssets) collectGraphShaders(true);
    uploadMeshes();
    if (world.scene.pool<Water>().size() > 0) {
        for (const char* name : {"builtin:bumps", "builtin:noise"}) assets_->texture(name, false);  // Before the upload below.
    }
    syncMaterials(frame);
    if (waitForAssets && assets_->loading() > 0) {
        assets_->finish();
        syncMaterials(frame);
    }
    uploadTextures(cmd);
    frame.wishes = static_cast<std::uint32_t>(assets_->materials().size());
    const VkDeviceSize statsBytes = sizeof(GpuStats) + VkDeviceSize{frame.wishes} * 8;
    ensure(frame.buffers[StatsReadback], statsBytes, 0, true, true);
    planLocalShadows(world, view, frame);
    gatherLights(world, frame);
    fillGlobals(world, view, frame);
    planGrass(world, view, frame);
    lens_ = settings.lens && settings.view == DebugView::Lit && ((view.camera.focus > 0 && view.camera.focusBlur > 0) || view.camera.motionBlur > 0);
    adapts_ = world.scene.environment.eyeAdaptation > 0 && settings.bloom && settings.view == DebugView::Lit;
    if (lens_ && (images_[Lens].width != images_[Ldr].width || images_[Lens].height != images_[Ldr].height)) {
        vk_->retire(images_[Lens]);
        ImageDesc d;
        d.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        d.width = images_[Ldr].width;
        d.height = images_[Ldr].height;
        d.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        vk_->createImage(d, images_[Lens]);
        tracks_["lens"] = Track{};
        d.width = (d.width + 1) / 2;
        d.height = (d.height + 1) / 2;
        for (const ImageId id : {LensHalf, LensMotion, LensSoft}) {
            vk_->retire(images_[id]);
            vk_->createImage(d, images_[id]);
            imageBarrier(cmd, images_[id].handle, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
        }
    }
    if (air_ && images_[AirSum].handle == VK_NULL_HANDLE) {
        ImageDesc d;
        d.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        d.width = kAirX;
        d.height = kAirY;
        d.depth = kAirZ;
        d.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        for (const ImageId id : {AirNow, AirPast, AirSum}) vk_->createImage(d, images_[id]);
    }
    particles_ = world.particles.write(world.scene, world.displayLag(), births_, looks_, sortParticles_);
    const auto send = [&](BufferId id, const void* data, std::size_t bytes) {
        ensure(frame.buffers[id], std::max<std::size_t>(bytes, 96), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
        if (bytes > 0) std::memcpy(frame.buffers[id].mapped, data, bytes);
    };
    send(ParticleBirths, births_.data(), births_.size() * sizeof(ParticleBirth));
    send(ParticleLooks, looks_.data(), looks_.size() * sizeof(ParticleLook));
    ensure(shared_[Particles], VkDeviceSize{std::max(particles_, 1u)} * 32, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
    // Sorting works on a power of two, in blocks of 512 as in particles.comp.
    const std::uint32_t slots = std::bit_ceil(std::max(particles_, 512u));
    ensure(shared_[ParticleOrder], sortParticles_ ? VkDeviceSize{slots} * 8 : 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);

    worldLineCount_ = view.lines != nullptr ? static_cast<std::uint32_t>(view.lines->vertices.size()) : 0;
    const std::uint32_t editorLines = view.editorLines != nullptr ? static_cast<std::uint32_t>(view.editorLines->vertices.size()) : 0;
    lineCount_ = worldLineCount_ + editorLines;
    ensure(frame.buffers[Lines], std::max(lineCount_, 1u) * sizeof(LineVertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, true);
    if (worldLineCount_ > 0) std::memcpy(frame.buffers[Lines].mapped, view.lines->vertices.data(), worldLineCount_ * sizeof(LineVertex));
    if (editorLines > 0) std::memcpy(static_cast<LineVertex*>(frame.buffers[Lines].mapped) + worldLineCount_, view.editorLines->vertices.data(), editorLines * sizeof(LineVertex));

    const VkBufferUsageFlags storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    const VkDeviceSize instanceCapacity = std::max<VkDeviceSize>(instances_.size(), 1);
    const std::uint32_t passes = passes_;
    const std::uint32_t kinds = thin_ > 0 ? 2 : 1;
    const VkDeviceSize argsBytes = static_cast<VkDeviceSize>(passes) * kinds * meshCapacity_ * kMaxLods * sizeof(VkDrawIndexedIndirectCommand);
    ensure(shared_[Visible], instanceCapacity * kMaxLods * passes * 4, storage, false);
    ensure(shared_[DrawArgs], argsBytes, storage | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, false);
    if (ensure(shared_[Visibility], instanceCapacity * 4, storage, false)) resetVisibility_ = true;
    ensure(shared_[Exposure], 16, storage, false);
    ensure(shared_[Clusters], kClusterWords * 4, storage, false);
    ensure(shared_[Stats], statsBytes, storage, false);
    ensure(shared_[BounceCells], settings.bounceLight ? (VkDeviceSize{kVoxelCells} * kVoxelCells * kVoxelCells * 15 + kVoxelCells * kVoxelCells * kVoxelCells / 32 + kBounceCells * kBounceCells * kBounceCells * 13) * 4 : 1024, storage, false);
    ensure(frame.buffers[ArgsTemplate], argsBytes, 0, true);

    // One indirect command per mesh, LOD and pass. The culling shader only fills in instance counts.
    auto* args = static_cast<VkDrawIndexedIndirectCommand*>(frame.buffers[ArgsTemplate].mapped);
    const std::vector<MeshAsset>& meshes = assets_->meshes();
    std::uint32_t region = 0;
    stats_.meshBatches = 0;
    const auto describe = [&](std::uint32_t pass, std::size_t row, std::size_t m, std::uint32_t count) {
        if (pass % passes == 0 && count > 0) ++stats_.meshBatches;
        for (std::size_t l = 0; l < kMaxLods; ++l) {
            VkDrawIndexedIndirectCommand& c = args[(pass * meshCapacity_ + row) * kMaxLods + l];
            const bool used = count > 0 && l < meshes[m].lods.size();
            c.indexCount = used ? meshes[m].lods[l].indexCount : 0;
            c.instanceCount = 0;
            c.firstIndex = used ? meshSlots_[m].firstIndex + meshes[m].lods[l].firstIndex : 0;
            c.vertexOffset = meshSlots_[m].vertexOffset;
            c.firstInstance = region;
            region += count;
        }
    };
    for (std::uint32_t p = 0; p < passes * kinds; ++p) {
        for (std::size_t m = 0; m < perMesh_.size(); ++m) describe(p, m, m, p < passes ? perMesh_[m] - thinPerMesh_[m] : thinPerMesh_[m]);
        for (std::size_t i = 0; i < nodeRows_.size() && p >= passes; ++i) describe(p, meshCapacity_ - 1 - i, nodeRows_[i].mesh, nodeRows_[i].count);
    }
    {
        ORANGE_PROFILE("descriptors");
        updateDescriptors(frame);
    }

    std::vector<std::uint32_t> selected;
    if (view.selection != nullptr) {
        for (const Entity root : *view.selection) {
            std::vector<Entity> stack{root};
            while (!stack.empty() && selected.size() < 2000) {
                const Entity e = stack.back();
                stack.pop_back();
                if (!world.scene.valid(e)) continue;
                const std::uint32_t slot = world.scene.pool<MeshRenderer>().slotOf(e & 0xFFFFFFu);
                if (slot < instances_.size() && instances_[slot].mesh != 0xFFFFFFFFu) selected.push_back(slot);
                const std::vector<Entity>& children = world.scene.transform(e).children;
                stack.insert(stack.end(), children.begin(), children.end());
            }
        }
    }
    const bool overdraw = settings.view == DebugView::Overdraw;
    const bool hasTransparent = (!transparent_.empty() || particles_ > 0) && settings.view == DebugView::Lit;
    {
        ORANGE_PROFILE("render graph");
        buildGraph(!selected.empty(), hasTransparent);
    }

    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &frame.set, 0, nullptr);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &frame.set, 0, nullptr);
    const VkImageLayout readOnly = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkImageLayout depthRead = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;
    const VkImageLayout general = VK_IMAGE_LAYOUT_GENERAL;
    const auto groups = [](std::uint32_t v) { return (v + 7) / 8; };

    // Draws one instance without going through the culled lists.
    const auto drawDirect = [&](std::uint32_t slot, std::uint32_t lod) {
        const std::uint32_t m = meshOf(instances_[slot].mesh);
        const MeshLod& l = meshes[m].lods[std::min<std::size_t>(lod, meshes[m].lods.size() - 1)];
        Push p;
        p.direct = slot + 1;
        push(cmd, p);
        vkCmdDrawIndexed(cmd, l.indexCount, 1, meshSlots_[m].firstIndex + l.firstIndex, meshSlots_[m].vertexOffset, 0);
    };
    const auto drawGrass = [&](PipelineId pipe) {
        bind(cmd, pipe);
        for (std::uint32_t level = 0; level < 3; ++level) {
            Push p;
            p.mode = 4u >> level;  // Segments.
            push(cmd, p);
            vkCmdDrawIndirect(cmd, shared_[GrassArgs].handle, level * sizeof(VkDrawIndirectCommand), 1, 0);
        }
    };
    const auto depthPass = [&](bool first, std::uint32_t pass) {
        beginPass(cmd, width_, height_, VK_NULL_HANDLE, false, images_[Depth].view, first, true);
        bindGeometry(cmd);
        push(cmd, Push{});
        drawBatches(cmd, DepthPipe, SkinDepthPipe, ThinDepthPipe, pass, 1, 0);
        if (!first && grassJobs_ > 0) drawGrass(GrassDepthPipe);
        vkCmdEndRendering(cmd);
    };

    executors_.clear();
    executors_["prepare"] = [&](VkCommandBuffer) {
        const VkBufferCopy copy{0, 0, argsBytes};
        vkCmdCopyBuffer(cmd, frame.buffers[ArgsTemplate].handle, shared_[DrawArgs].handle, 1, &copy);
        vkCmdFillBuffer(cmd, shared_[Stats].handle, 0, VK_WHOLE_SIZE, 0);
        if (resetVisibility_) vkCmdFillBuffer(cmd, shared_[Visibility].handle, 0, VK_WHOLE_SIZE, 0);
        resetVisibility_ = false;
    };
    executors_["cull_early"] = [&](VkCommandBuffer) {
        bind(cmd, CullPipe);
        pushImages(cmd, true, {{0, images_[HiZ].view, readOnly, nearestClamp_}});
        dispatchCull(cmd, 0, 0, 0);
    };
    executors_["depth_early"] = [&](VkCommandBuffer) { depthPass(true, 0); };
    executors_["depth_pyramid"] = [&](VkCommandBuffer) {
        bind(cmd, HizPipe);
        for (std::uint32_t m = 0; m < images_[HiZ].mips; ++m) {
            if (m == 0) {
                pushImages(cmd, true, {{0, images_[Depth].view, depthRead, nearestClamp_}}, images_[HiZ].mipViews[0]);
            } else {
                memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
                pushImages(cmd, true, {{0, images_[HiZ].mipViews[m - 1], general, nearestClamp_}}, images_[HiZ].mipViews[m]);
            }
            vkCmdDispatch(cmd, groups(std::max(1u, images_[HiZ].width >> m)), groups(std::max(1u, images_[HiZ].height >> m)), 1);
        }
    };
    executors_["cull_late"] = [&](VkCommandBuffer) {
        bind(cmd, CullPipe);
        pushImages(cmd, true, {{0, images_[HiZ].view, readOnly, nearestClamp_}});
        dispatchCull(cmd, 1, 0, 1);
        for (std::uint32_t c = 0; c < kCascades; ++c) {
            if (cascades_[c].draw) dispatchCull(cmd, 2, c, 2 + c);
        }
        if (bounce_.draw) dispatchCull(cmd, 2, kCascades, kSunViewPass);
        if ((temporal_ || lens_) && !movers_.empty()) {
            memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
            dispatchCull(cmd, 4, 0, kVelocityPass);
        }
        for (std::size_t u = 0; u < shadowUpdates_.size(); ++u) dispatchCull(cmd, 3, static_cast<std::uint32_t>(shadowUpdates_[u]), kLocalPass + static_cast<std::uint32_t>(u));
    };
    executors_["grass"] = [&](VkCommandBuffer) {
        const VkBufferCopy copy{0, 0, 3 * sizeof(VkDrawIndirectCommand)};
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        vkCmdCopyBuffer(cmd, frame.buffers[GrassArgsTemplate].handle, shared_[GrassArgs].handle, 1, &copy);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
        bind(cmd, GrassPlacePipe);
        pushImages(cmd, true, {{0, images_[HiZ].view, readOnly, nearestClamp_}});
        push(cmd, Push{});
        vkCmdDispatch(cmd, grassJobs_, 1, 1);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
        Push count;
        count.mode = 1;
        push(cmd, count);
        vkCmdDispatch(cmd, 1, 1, 1);
    };
    executors_["particles"] = [&](VkCommandBuffer) {
        bind(cmd, ParticlePlacePipe);
        const auto run = [&](std::uint32_t mode, std::uint32_t size, std::uint32_t threads) {
            Push p;
            p.mode = mode;
            p.pass = static_cast<std::uint32_t>(births_.size());
            p.argsBase = size;
            p.direct = sortParticles_ ? 1 : 0;
            push(cmd, p);
            vkCmdDispatch(cmd, (threads + 255) / 256, 1, 1);
        };
        const auto wait = [&] { memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT); };
        run(0, particles_, sortParticles_ ? slots : particles_);
        if (!sortParticles_) return;
        // Bitonic: blocks first, then ever larger pieces are merged.
        wait();
        run(1, 0, slots / 2);
        for (std::uint32_t size = 1024; size <= slots; size *= 2) {
            wait();
            run(3, size, slots / 2);
            for (std::uint32_t part = size / 2; part > 512; part /= 2) {
                wait();
                run(4, part, slots / 2);
            }
            wait();
            run(2, 0, slots / 2);
        }
    };
    executors_["depth_late"] = [&](VkCommandBuffer) { depthPass(false, 1); };
    executors_["shadows"] = [&](VkCommandBuffer) {
        for (std::uint32_t c = 0; c < kCascades; ++c) {
            if (!cascades_[c].draw) continue;
            beginPass(cmd, images_[Shadow].width, images_[Shadow].height, VK_NULL_HANDLE, false, images_[Shadow].layerViews[c], true, true, false);
            bindGeometry(cmd);
            Push p;
            p.pass = c;
            push(cmd, p);
            drawBatches(cmd, ShadowPipe, SkinShadowPipe, ThinShadowPipe, 2 + c, 1, 1);
            vkCmdEndRendering(cmd);
        }
    };
    executors_["local_shadows"] = [&](VkCommandBuffer) {
        for (std::size_t u = 0; u < shadowUpdates_.size(); ++u) {
            const std::uint32_t t = static_cast<std::uint32_t>(shadowUpdates_[u]);
            const std::uint32_t across = kAtlasSize / kTileSize;
            const VkRect2D area{{static_cast<std::int32_t>(t % across * kTileSize), static_cast<std::int32_t>(t / across * kTileSize)}, {kTileSize, kTileSize}};
            VkRenderingAttachmentInfo d{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            d.imageView = images_[ShadowAtlas].view;
            d.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            d.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            d.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            d.clearValue.depthStencil.depth = 1.0f;
            VkRenderingInfo r{VK_STRUCTURE_TYPE_RENDERING_INFO};
            r.renderArea = area;
            r.layerCount = 1;
            r.pDepthAttachment = &d;
            vkCmdBeginRendering(cmd, &r);
            const VkViewport vp{static_cast<float>(area.offset.x), static_cast<float>(area.offset.y) + static_cast<float>(kTileSize), static_cast<float>(kTileSize), -static_cast<float>(kTileSize), 0, 1};
            vkCmdSetViewport(cmd, 0, 1, &vp);
            vkCmdSetScissor(cmd, 0, 1, &area);
            bindGeometry(cmd);
            Push p;
            p.pass = t;
            push(cmd, p);
            drawBatches(cmd, LocalShadowPipe, SkinLocalShadowPipe, ThinLocalShadowPipe, kLocalPass + static_cast<std::uint32_t>(u), 1, 2);
            vkCmdEndRendering(cmd);
        }
    };
    executors_["light_clusters"] = [&](VkCommandBuffer) {
        bind(cmd, ClusterPipe);
        vkCmdDispatch(cmd, 2, 2, 6);
    };
    const auto occlusionPass = [&](std::uint32_t mode, ImageId target) {
        bind(cmd, SsaoPipe);
        Push p;
        p.mode = mode;
        push(cmd, p);
        pushImages(cmd, true, {{0, images_[Depth].view, depthRead, nearestClamp_}, {1, images_[AoRaw].view, mode == 1 ? readOnly : general, nearestClamp_}, {2, images_[History].view, readOnly, linearClamp_}}, images_[target].view);
        vkCmdDispatch(cmd, groups(images_[target].width), groups(images_[target].height), 1);
    };
    executors_["ambient_occlusion"] = [&](VkCommandBuffer) { occlusionPass(0, AoRaw); };
    executors_["occlusion_blur"] = [&](VkCommandBuffer) { occlusionPass(1, Ao); };
    const auto bindLightingInputs = [&] {
        pushImages(cmd, false, {{0, images_[Shadow].view, depthRead, shadowSampler_}, {1, images_[Ao].view, readOnly, linearClamp_}, {2, images_[Depth].view, depthRead, nearestClamp_}, {3, images_[ShadowAtlas].view, depthRead, shadowSampler_}, {5, images_[BounceVolume].view, readOnly, linearClamp_}, {6, images_[History].view, readOnly, linearClamp_}, {7, images_[air_ ? AirSum : BounceVolume].view, readOnly, linearClamp_}});
    };
    executors_["air_light"] = [&](VkCommandBuffer) {
        bind(cmd, AirPipe);
        pushImages(cmd, true, {{0, images_[Shadow].view, depthRead, shadowSampler_}, {1, images_[AirPast].view, readOnly, linearClamp_}, {3, images_[ShadowAtlas].view, depthRead, shadowSampler_}, {7, images_[BounceVolume].view, readOnly, linearClamp_}}, images_[AirNow].view);
        Push p;
        const float i = static_cast<float>(frameNumber_ % 64);
        p.data[0] = std::fmod(0.5f + i * 0.7548777f, 1.0f);
        p.data[1] = std::fmod(0.5f + i * 0.5698403f, 1.0f);
        p.data[2] = std::fmod(i * 0.6180340f, 1.0f);
        p.data[3] = airValid_ ? 1.0f : 0.0f;
        push(cmd, p);
        vkCmdDispatch(cmd, kAirX / 4, (kAirY + 3) / 4, kAirZ / 4);
    };
    executors_["air_sum"] = [&](VkCommandBuffer) {
        bind(cmd, AirSumPipe);
        pushImages(cmd, true, {{1, images_[AirNow].view, readOnly, nearestClamp_}}, images_[AirSum].view);
        push(cmd, Push{});
        vkCmdDispatch(cmd, groups(kAirX), groups(kAirY), 1);
    };
    executors_["lighting"] = [&](VkCommandBuffer) {
        if (vk_->pipelineStatistics) vkCmdBeginQuery(cmd, frame.pixelQuery, 0, 0);
        beginPass(cmd, width_, height_, images_[Hdr].view, true, images_[Depth].view, false, false);
        bindLightingInputs();
        bindGeometry(cmd);
        push(cmd, Push{});
        const bool lamps = !shadowLights_.empty();
        if (overdraw) drawBatches(cmd, OverdrawPipe, OverdrawPipe, OverdrawPipe, 0, 2);
        else drawBatches(cmd, lamps ? LampLightingPipe : LightingPipe, lamps ? SkinLampLightingPipe : SkinLightingPipe, lamps ? ThinLampLightingPipe : ThinLightingPipe, 0, 2, lamps ? 4 : 3);
        if (!overdraw && grassJobs_ > 0) drawGrass(lamps ? GrassLampPipe : GrassPipe);
        if (!overdraw) {
            bind(cmd, SkyPipe);
            vkCmdDraw(cmd, 3, 1, 0, 0);
        }
        vkCmdEndRendering(cmd);
        if (vk_->pipelineStatistics) {
            vkCmdEndQuery(cmd, frame.pixelQuery, 0);
            frame.pixelsPending = true;
        }
    };
    executors_["water_behind"] = [&](VkCommandBuffer) {
        VkImageCopy copy{};
        copy.srcSubresource = copy.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.extent = {width_, height_, 1};
        vkCmdCopyImage(cmd, images_[Hdr].handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, images_[Behind].handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    };
    executors_["water"] = [&](VkCommandBuffer) {
        beginPass(cmd, width_, height_, images_[Hdr].view, false, images_[Depth].view, false, false);
        bindLightingInputs();
        pushImages(cmd, false, {{1, images_[Behind].view, readOnly, linearClamp_}});
        bind(cmd, WaterPipe);
        for (std::uint32_t i = 0; i < waters_; ++i) {
            Push p;
            p.mode = i;
            push(cmd, p);
            vkCmdDraw(cmd, 144 * 224 * 6, 1, 0, 0);
        }
        vkCmdEndRendering(cmd);
    };
    executors_["transparent"] = [&](VkCommandBuffer) {
        beginPass(cmd, width_, height_, images_[Hdr].view, false, images_[Depth].view, false, false);
        bindLightingInputs();
        if (!transparent_.empty()) {
            const auto distance = [&](std::uint32_t s) {
                const float* r = instances_[s].rows;
                return distanceSquared(Vec3{r[3], r[7], r[11]}, view.camera.position);
            };
            std::vector<std::uint32_t> sorted = transparent_;
            std::sort(sorted.begin(), sorted.end(), [&](std::uint32_t a, std::uint32_t b) { return distance(a) > distance(b); });
            bindGeometry(cmd);
            VkPipeline bound = VK_NULL_HANDLE;
            for (const std::uint32_t slot : sorted) {
                // The far side first, as it shows through the near one.
                const bool both = (instances_[slot].flags & kThin) != 0;
                const int shader = materialShaders_[instances_[slot].material];
                const VkPipeline needed = shader >= 0 ? nodesPipe(shader, 5) : pipelines_[both ? ThinTransparentPipe : TransparentPipe];
                if (bound != needed) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, needed);
                bound = needed;
                if (shader >= 0 && !both) vkCmdSetCullMode(cmd, VK_CULL_MODE_BACK_BIT);
                if (both) {
                    vkCmdSetCullMode(cmd, VK_CULL_MODE_FRONT_BIT);
                    drawDirect(slot, 0);
                    vkCmdSetCullMode(cmd, VK_CULL_MODE_BACK_BIT);
                }
                drawDirect(slot, 0);
            }
        }
        if (particles_ > 0) {
            bind(cmd, ParticlePipe);
            Push p;
            p.mode = sortParticles_ ? 1 : 0;
            push(cmd, p);
            vkCmdDraw(cmd, 6, particles_, 0, 0);
        }
        vkCmdEndRendering(cmd);
    };
    // Voxels: base color, light, sums of light (6) and glow (3), light direction, glow. Then masks, probes, and lamps. The
    // sums and the base color have to start at zero.
    executors_["sun_view"] = [&](VkCommandBuffer) {
        constexpr std::uint32_t kVoxels = kVoxelCells * kVoxelCells * kVoxelCells;
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        vkCmdFillBuffer(cmd, shared_[BounceCells].handle, 0, VkDeviceSize{kVoxels} * 11 * 4, 0);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
        bindGeometry(cmd);
        beginPass(cmd, kSunViewSize, kSunViewSize, images_[SunView].view, true, images_[SunViewDepth].view, true, true, false);
        Push p;
        p.pass = kCascades;
        push(cmd, p);
        if (lengthSquared(bounce_.toSun) > 0.5f) drawBatches(cmd, SunViewPipe, SkinSunViewPipe, ThinSunViewPipe, kSunViewPass);
        vkCmdEndRendering(cmd);
        beginPass(cmd, kVoxelCells * 4, kVoxelCells * 4, VK_NULL_HANDLE, false, VK_NULL_HANDLE, false, false);
        for (std::uint32_t axis = 0; axis < 3; ++axis) {
            p.mode = axis;
            push(cmd, p);
            drawBatches(cmd, VoxelPipe, SkinVoxelPipe, SkinVoxelPipe, kSunViewPass);
        }
        vkCmdEndRendering(cmd);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
    };
    const auto bounce = [&](std::uint32_t mode, std::uint32_t count, const Vec4& data, const Vec4& data2) {
        Push p;
        p.mode = mode;
        std::memcpy(p.data, &data, sizeof p.data);
        std::memcpy(p.data2, &data2, sizeof p.data2);
        push(cmd, p);
        vkCmdDispatch(cmd, count / 64, 1, 1);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
    };
    executors_["bounce_gather"] = [&, bounce](VkCommandBuffer) {
        constexpr std::uint32_t kProbes = kBounceCells * kBounceCells * kBounceCells;
        Bounce& b = bounce_;
        bind(cmd, BouncePipe);
        pushImages(cmd, true, {{0, images_[SunView].view, readOnly, nearestClamp_}, {5, images_[BounceVolume].view, readOnly, linearClamp_}});
        if (b.draw) {
            bounce(0, kSunViewSize * kSunViewSize, {}, {});
            bounce(1, kVoxelCells * kVoxelCells * kVoxelCells / 64, {}, {});
        }
        if (b.relight) bounce(4, kVoxelCells * kVoxelCells * kVoxelCells, Vec4{static_cast<float>(b.lamps), 0, 0, 0}, {});
        const Vec4 before{b.published.x, b.published.y, b.published.z, b.usable ? 1.0f : 0.0f};
        if (b.fresh) bounce(2, kProbes, before, Vec4{1, 0, 0, 1});
        // React quickly with fixed directions, which cannot flicker. Then average over many directions.
        const bool settle = b.sweep >= kBounceSettle;
        const float blend = settle ? 1.0f / static_cast<float>(b.sweep - kBounceSettle + 3) : (b.sweep < 4 ? 0.3f : 0.5f);
        const float turn = settle ? std::fmod(static_cast<float>(b.sweep) * 2.618034f, 6.2f) + 0.01f : 0.0f;
        bounce(2, kProbes / 8, before, Vec4{blend, turn, static_cast<float>(b.phase), 0});
        if (++b.phase == 8) {
            b.phase = 0;
            ++b.sweep;
        }
    };
    executors_["bounce_light"] = [&, bounce](VkCommandBuffer) {
        bind(cmd, BouncePublishPipe);
        pushImages(cmd, true, {}, images_[BounceVolume].view);
        bounce(3, kBounceCells * kBounceCells * kBounceCells * 3, {}, {});
        bounce_.published = bounce_.corner;
        bounce_.usable = true;
    };
    executors_["velocity"] = [&](VkCommandBuffer) {
        beginPass(cmd, width_, height_, images_[Velocity].view, true, images_[Depth].view, false, false, true, 100.0f);
        bindGeometry(cmd);
        push(cmd, Push{});
        drawBatches(cmd, VelocityPipe, SkinVelocityPipe, ThinVelocityPipe, kVelocityPass);
        vkCmdEndRendering(cmd);
    };
    executors_["temporal"] = [&](VkCommandBuffer) {
        bind(cmd, TemporalPipe);
        pushImages(cmd, true, {{0, images_[Hdr].view, readOnly, nearestClamp_}, {1, images_[Depth].view, depthRead, nearestClamp_}, {2, images_[History].view, readOnly, linearClamp_}, {3, images_[Velocity].view, readOnly, nearestClamp_}}, images_[Resolved].view);
        Push p;
        p.data[0] = historyValid_ ? 1.0f : 0.0f;
        p.data[1] = movers_.empty() ? 0.0f : 1.0f;
        push(cmd, p);
        vkCmdDispatch(cmd, groups(images_[Resolved].width), groups(images_[Resolved].height), 1);
    };
    const VkImageView sharp = temporal_ ? images_[Resolved].view : images_[Hdr].view;
    const VkImageView picture = lens_ ? images_[Lens].view : sharp;
    executors_["lens"] = [&](VkCommandBuffer) {
        bind(cmd, LensPipe);
        Push p;
        p.data[0] = temporal_ ? 1.0f : 0.0f;
        p.data[1] = view.camera.focus;
        p.data[2] = view.camera.focusBlur * 0.01f;
        p.data[3] = view.camera.motionBlur;
        p.data2[0] = movers_.empty() ? 0.0f : 1.0f;
        // The helpers stay in the general layout.
        const auto step = [&](std::uint32_t mode, ImageId to) {
            p.mode = mode;
            push(cmd, p);
            const bool half = mode == 2;
            pushImages(cmd, true, {{0, half ? images_[LensHalf].view : sharp, half ? general : readOnly, linearClamp_}, {1, images_[Depth].view, depthRead, nearestClamp_}, {2, half ? images_[LensMotion].view : images_[Velocity].view, half ? general : readOnly, nearestClamp_},
                                   {3, mode == 3 ? images_[LensSoft].view : images_[Velocity].view, mode == 3 ? general : readOnly, mode == 3 ? linearClamp_ : nearestClamp_}}, images_[to].view);
            vkCmdDispatch(cmd, groups(images_[to].width), groups(images_[to].height), 1);
        };
        const auto wait = [&] { memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT); };
        wait();
        step(0, LensHalf);
        if (view.camera.motionBlur > 0) step(1, LensMotion);
        wait();
        step(2, LensSoft);
        wait();
        step(3, Lens);
    };
    executors_["exposure"] = [&](VkCommandBuffer) {
        bind(cmd, ExposurePipe);
        pushImages(cmd, true, {{0, images_[Bloom].view, readOnly, nearestClamp_}});
        Push p;
        p.data[0] = world.scene.environment.eyeAdaptation;
        const double passed = std::min(std::fabs(world.time - adaptedAt_), 0.1);
        p.data[1] = !adapted_ ? 0.0f : (passed > 0 ? static_cast<float>(passed) : 1.0f / 60.0f);
        p.data[2] = world.scene.environment.eyeSpeed;
        adaptedAt_ = world.time;
        push(cmd, p);
        vkCmdDispatch(cmd, 1, 1, 1);
    };
    executors_["bloom"] = [&](VkCommandBuffer) {
        bind(cmd, BloomPipe);
        const GpuImage& b = images_[Bloom];
        const auto step = [&](std::uint32_t mode, VkImageView from, VkImageLayout layout, std::uint32_t mip) {
            Push p;
            p.mode = mode;
            p.data[0] = mode == 0 && temporal_ ? 1.0f : 0.0f;
            push(cmd, p);
            pushImages(cmd, true, {{0, from, layout, linearClamp_}}, b.mipViews[mip]);
            vkCmdDispatch(cmd, groups(std::max(1u, b.width >> mip)), groups(std::max(1u, b.height >> mip)), 1);
            memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
        };
        step(0, picture, readOnly, 0);
        for (std::uint32_t m = 1; m < b.mips; ++m) step(1, b.mipViews[m - 1], general, m);
        for (std::uint32_t m = b.mips - 1; m > 0; --m) step(2, b.mipViews[m], general, m - 1);
    };
    executors_["selection"] = [&](VkCommandBuffer) {
        beginPass(cmd, images_[Ldr].width, images_[Ldr].height, images_[Selection].view, true, VK_NULL_HANDLE, false, false);
        bind(cmd, MaskPipe);
        bindGeometry(cmd);
        for (const std::uint32_t slot : selected) drawDirect(slot, 1);
        vkCmdEndRendering(cmd);
    };
    executors_["post"] = [&](VkCommandBuffer) {
        beginPass(cmd, images_[Ldr].width, images_[Ldr].height, images_[Ldr].view, true, VK_NULL_HANDLE, false, false);
        bind(cmd, PostPipe);
        pushImages(cmd, false, {{0, picture, readOnly, linearClamp_}, {1, images_[Bloom].view, readOnly, linearClamp_}, {2, images_[Selection].view, readOnly, linearClamp_}});
        Push p;
        p.data[0] = settings.antialiasing && !temporal_ ? 1.0f : 0.0f;
        p.data[2] = temporal_ ? 1.0f : 0.0f;
        p.data[1] = selected.empty() ? 0.0f : 1.0f;
        p.data[3] = adapts_ ? 1.0f : 0.0f;
        push(cmd, p);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
    };
    executors_["overlay"] = [&](VkCommandBuffer) {
        if (!view.grid && lineCount_ == 0) return;
        beginPass(cmd, images_[Ldr].width, images_[Ldr].height, images_[Ldr].view, false, VK_NULL_HANDLE, false, false);
        pushImages(cmd, false, {{2, images_[Depth].view, depthRead, nearestClamp_}});
        if (view.grid) {
            bind(cmd, GridPipe);
            vkCmdDraw(cmd, 3, 1, 0, 0);
        }
        if (lineCount_ > 0) {
            const VkDeviceSize zero = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &frame.buffers[Lines].handle, &zero);
            Push p;
            p.data[0] = 1.0f;
            push(cmd, p);
            bind(cmd, LinePipe);
            vkCmdDraw(cmd, lineCount_, 1, 0, 0);
            if (editorLines > 0) {  // Editor shapes stay faintly visible through geometry.
                p.data[0] = 0.25f;
                p.data[1] = 1.0f;
                push(cmd, p);
                vkCmdDraw(cmd, editorLines, 1, worldLineCount_, 0);
            }
        }
        vkCmdEndRendering(cmd);
    };
    executors_["present"] = [&](VkCommandBuffer) {
        const VkBufferCopy copy{0, 0, statsBytes};
        vkCmdCopyBuffer(cmd, shared_[Stats].handle, frame.buffers[StatsReadback].handle, 1, &copy);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    };

    vkCmdResetQueryPool(cmd, frame.timestamps, 0, kMaxTimestamps);
    if (vk_->pipelineStatistics) vkCmdResetQueryPool(cmd, frame.pixelQuery, 0, 1);
    frame.timedPasses.clear();
    for (const CompiledRenderPass& pass : graph_.compiledPasses()) {
        barriersFor(cmd, pass);
        const std::uint32_t q = static_cast<std::uint32_t>(frame.timedPasses.size()) * 2;
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, frame.timestamps, q);
        executors_[pass.name](cmd);
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, frame.timestamps, q + 1);
        frame.timedPasses.push_back(pass.name);
    }
    if (air_) {
        std::swap(images_[AirNow], images_[AirPast]);
        std::swap(tracks_["air_now"], tracks_["air_past"]);
    }
    airValid_ = air_;
    adapted_ = adapts_;
    if (temporal_) {
        std::swap(images_[Resolved], images_[History]);
        std::swap(tracks_["resolved"], tracks_["history"]);
        historyValid_ = true;
    }
    frame.pending = true;
    frame.screenPixels = static_cast<std::uint64_t>(width_) * height_;

    stats_.instances = static_cast<std::uint32_t>(instances_.size());
    stats_.particles = particles_;
    stats_.sceneTriangles = sceneTriangles_;
    stats_.gpuMemory = vk_->memoryAllocated;
    stats_.waitMs = vk_->fenceWaitMs;
    stats_.recordMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
}

}  // namespace orange
