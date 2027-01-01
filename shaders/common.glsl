#extension GL_GOOGLE_include_directive : require

#define LOD_COUNT 5
#define CASCADES 4
#define SUN_VIEWS 5        // The cascades and the view that bounce light starts from.
#define BOUNCE_CELLS 32
#define CLUSTER_X 16
#define CLUSTER_Y 9
#define CLUSTER_Z 24
#define CLUSTER_STRIDE 64
#define DECAL_STRIDE 16

#define FLAG_CAST_SHADOWS 1u
#define FLAG_TRANSPARENT 2u
#define FLAG_MOVED 4u
#define FLAG_NO_DECALS 8u
#define FLAG_SHAPED 64u    // Its palette starts with the shares of its shape keys.
#define FLAG_THIN 32u      // Has holes or two sides, and is drawn on its own.

struct Instance {
    vec4 row0, row1, row2;
    uint mesh;
    uint material;
    uint flags;
    uint palette;  // 1 based first joint matrix, 0 for rigid meshes.
};

struct Lod {
    uint firstIndex;
    uint indexCount;
    float error;
    float uvDensity;  // Of the mesh, in the first one: texture repeats per meter.
};

struct Mesh {
    vec4 sphere;
    uint lodCount;
    int vertexOffset;
    int skinDelta;
    uint skinned;
    int shapeDelta;    // Added to a vertex index to find what the first shape key does to it.
    uint vertexCount;
    uint pad0, pad1;
    Lod lods[LOD_COUNT];
};

struct Material {
    vec4 baseColor;
    vec4 emissive;   // rgb already multiplied by strength, w: its texture or 0
    vec4 params;     // metallic, roughness, normal strength, uv scale
    uint albedoMap, normalMap, ormMap, flags;  // flags: 1 = world space UV, 2 = terrain, see terrain.glsl
    vec4 grassColor;  // w: alpha below which there is a hole
};

struct GpuLight {
    vec4 positionRange;
    vec4 color;      // w: 0 = point, 1 = spot
    vec4 direction;  // w: cos outer
    vec4 params;     // x: cos inner, y: 1 based first shadow view or 0
};

struct Decal {
    vec4 row0, row1, row2;  // From the world into a box of size 1 around the origin.
    vec4 sphere;
    vec4 normal;
    vec4 params;            // x: opacity, y: cosine of the steepest angle
    uint material, pad0, pad1, pad2;
};

// One cached shadow map view of a point or spot light.
struct ShadowView {
    mat4 viewProj;
    vec4 rect;    // Offset and size in the atlas.
    vec4 params;  // x: world size of a texel one meter away, y: one texel in tile space
};

layout(set = 0, binding = 0, std140) uniform Globals {
    mat4 view, proj, viewProj, invViewProj;
    vec4 frustum[6];
    mat4 cascade[SUN_VIEWS];
    vec4 cascadeScale[SUN_VIEWS];   // clip units per world unit on x, y, z; w: world size of one texel
    vec4 cascadeSplits;
    vec4 eye;                      // w: time
    vec4 viewport;                 // size, 1 / size
    vec4 sunDirection;             // towards the sun, w: 1 if there is one
    vec4 sunColor;                 // w: 1 if shadowed
    vec4 skyTop;                   // w: sky intensity
    vec4 skyHorizon;               // w: ambient
    vec4 ground;
    vec4 fogColor;                 // w: density
    vec4 fogParams;                // x: height falloff, y: reach of the air volume or 0, z: how much light fog scatters
    vec4 post;                     // exposure, bloom, vignette, saturation
    vec4 ao;                       // strength, radius, enabled, strength of light from nearby
    vec4 lod;                      // projection scale, pixel error, near plane, forced lod or -1
    vec4 cluster;                  // log scale, log bias, near, far
    vec4 hiz;                      // width, height, mips, occlusion enabled
    mat4 cleanViewProj, previousViewProj, invCleanViewProj;  // Without the sub-pixel offset. previous: last frame.
    vec4 jitter;                   // xy: offset of this frame in uv, z: texture detail bias
    vec4 target;                   // output size, 1 / size
    mat4 bounceInverse;            // From the sun view back to the world.
    vec4 bounceGrid;               // corner, cell size
    vec4 bounceParams;             // strength, 1 if ready, area of one sample, 1 with screen reflections
    uvec4 counts;                  // instances, lights, meshes, debug mode
    uvec4 more;                    // decals, first draw of thin objects or 0
} g;

layout(set = 0, binding = 1, std430) readonly buffer Instances { Instance instances[]; };
layout(set = 0, binding = 2, std430) readonly buffer Meshes { Mesh meshes[]; };
layout(set = 0, binding = 3, std430) readonly buffer Materials { Material materials[]; };
layout(set = 0, binding = 4, std430) readonly buffer Lights { GpuLight lights[]; };
layout(set = 0, binding = 14, std430) readonly buffer ShadowViews { ShadowView shadowViews[]; };

layout(set = 0, binding = 23, std430) readonly buffer Decals { Decal decals[]; };

// Lists of decals follow the lists of lamps, for the same parts of the view.
uint decalCell(uint cluster) { return CLUSTER_X * CLUSTER_Y * CLUSTER_Z * CLUSTER_STRIDE + cluster / CLUSTER_STRIDE * DECAL_STRIDE; }

layout(push_constant) uniform Push {
    uint mode;
    uint pass;
    uint argsBase;
    uint direct;   // instance index + 1 for direct draws, 0 when reading the visible list
    vec4 data;
    vec4 data2;
} pc;

vec3 transformPoint(Instance i, vec3 p) {
    vec4 h = vec4(p, 1);
    return vec3(dot(i.row0, h), dot(i.row1, h), dot(i.row2, h));
}

vec3 skyColor(vec3 d) {
    float up = clamp(d.y, 0, 1);
    vec3 c = mix(g.skyHorizon.rgb, g.skyTop.rgb, 1 - pow(1 - up, 3));
    c = mix(c, g.ground.rgb, smoothstep(0.0, -0.18, d.y));
    if (g.sunDirection.w > 0) {
        float s = max(dot(d, g.sunDirection.xyz), 0);
        c += g.sunColor.rgb * (0.06 * pow(s, 24) + 0.02 * pow(s, 4)) * smoothstep(-0.2, 0.05, d.y);
    }
    return c * g.skyTop.w;
}

// Exponential height fog, integrated analytically so it needs no pass of its own.
// How much of the sun the fog sends on, by the angle between the view and the sun.
float airLobe(float towards) { return g.fogParams.z * (0.03 + 0.13 * pow(max(towards, 0), 6)); }

// Fog between two points on a line of sight.
vec3 applyFog(vec3 color, vec3 from, vec3 to) {
    float density = g.fogColor.w;
    if (density <= 0) return color;
    vec3 ray = to - from;
    float dist = length(ray);
    float k = max(g.fogParams.x, 1e-4);
    float h = clamp(ray.y * k, -40.0, 40.0);
    float line = abs(h) > 1e-3 ? (1 - exp(-h)) / h : 1.0;
    float amount = density * dist * exp(-clamp(from.y * k, -10.0, 40.0)) * line;
    vec3 fog = g.fogColor.rgb * g.skyTop.w;
    if (g.sunDirection.w > 0) fog += g.sunColor.rgb * airLobe(dot(ray / max(dist, 1e-3), g.sunDirection.xyz));
    return mix(fog, color, exp(-max(amount, 0)));
}
