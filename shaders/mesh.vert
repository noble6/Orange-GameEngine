#version 460
#include "common.glsl"
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec2 inNormal;
layout(location = 2) in vec2 inUv;
layout(set = 0, binding = 5, std430) readonly buffer VisibleList { uint visible[]; };

#ifdef SKINNED  // Its own variant, so rigid meshes do not pay for it.
struct SkinVertex { uint joints01, joints23, weights; };
struct Palette { vec4 row0, row1, row2; };
layout(set = 0, binding = 12, std430) readonly buffer Skins { SkinVertex skins[]; };
layout(set = 0, binding = 13, std430) readonly buffer Palettes { Palette palettes[]; };
struct ShapeDelta { float x, y, z; uint normal; };
layout(set = 0, binding = 28, std430) readonly buffer Shapes { ShapeDelta shapes[]; };

// Shape keys: pairs of number and share, after how many there are and where the joint matrices begin.
#define SHAPE(table, start, place, turn) {                                                                                                            \
    int count = int(table[start].row0.x);                                                                                                             \
    for (int i = 0; i < count; ++i) {                                                                                                                 \
        int at = 2 + i * 2;                                                                                                                           \
        Palette p = table[start + at / 12];                                                                                                           \
        vec4 row = at % 12 < 4 ? p.row0 : (at % 12 < 8 ? p.row1 : p.row2);                                                                            \
        ShapeDelta d = shapes[gl_VertexIndex + meshes[inst.mesh].shapeDelta + int(row[at % 4]) * int(meshes[inst.mesh].vertexCount)];                 \
        place += vec3(d.x, d.y, d.z) * row[at % 4 + 1];                                                                                               \
        turn += vec3(ivec3(d.normal << 22, d.normal << 12, d.normal << 2) >> 22) / 255.5 * row[at % 4 + 1];                                           \
    }                                                                                                                                                 \
}
#endif

#ifdef VELOCITY
struct PastRows { vec4 row0, row1, row2; };
layout(set = 0, binding = 15, std430) readonly buffer Past { PastRows past[]; };
#ifdef SKINNED
layout(set = 0, binding = 16, std430) readonly buffer PastPalettes { Palette pastPalettes[]; };
#endif
layout(location = 0) out vec4 outNow;
layout(location = 1) out vec4 outBefore;
#elif defined(CUT)
layout(location = 0) out vec2 outUv;
layout(location = 1) flat out uint outInstance;
#ifdef NODES
layout(location = 2) out vec3 outWorld;
#endif
#else
layout(location = 0) out vec3 outWorld;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec2 outUv;
layout(location = 3) flat out uint outInstance;
layout(location = 4) flat out uint outLod;
#endif
invariant gl_Position;

void main() {
    uint id = pc.direct != 0 ? pc.direct - 1 : visible[gl_InstanceIndex];
    Instance inst = instances[id];
    vec3 position = inPosition;
#ifdef VELOCITY
    vec3 before = inPosition;
#endif
#ifdef SKINNED
    vec4 s0 = vec4(1, 0, 0, 0), s1 = vec4(0, 1, 0, 0), s2 = vec4(0, 0, 1, 0);
    vec3 turned = vec3(0);
    if ((inst.flags & FLAG_SHAPED) != 0) {
        uint first = inst.palette - 1;
        SHAPE(palettes, first, position, turned)
        inst.palette = uint(palettes[first].row0.y);
#ifdef VELOCITY
        vec3 unused = vec3(0);
        SHAPE(pastPalettes, first, before, unused)
#endif
    }
#ifdef VELOCITY
    vec3 beforeBent = before;
#endif
    if (inst.palette != 0) {
        vec3 inShape = position;
        SkinVertex v = skins[gl_VertexIndex + meshes[inst.mesh].skinDelta];
        uvec4 joint = uvec4(v.joints01 & 0xFFFFu, v.joints01 >> 16, v.joints23 & 0xFFFFu, v.joints23 >> 16) + (inst.palette - 1);
        vec4 weight = unpackUnorm4x8(v.weights);
        s0 = s1 = s2 = vec4(0);
#ifdef VELOCITY
        vec4 b0 = vec4(0), b1 = vec4(0), b2 = vec4(0);
#endif
        for (int i = 0; i < 4; ++i) {
            Palette p = palettes[joint[i]];
            s0 += p.row0 * weight[i];
            s1 += p.row1 * weight[i];
            s2 += p.row2 * weight[i];
#ifdef VELOCITY
            Palette q = pastPalettes[joint[i]];
            b0 += q.row0 * weight[i];
            b1 += q.row1 * weight[i];
            b2 += q.row2 * weight[i];
#endif
        }
#ifdef VELOCITY
        before = vec3(dot(b0, vec4(beforeBent, 1)), dot(b1, vec4(beforeBent, 1)), dot(b2, vec4(beforeBent, 1)));
#endif
        position = vec3(dot(s0, vec4(inShape, 1)), dot(s1, vec4(inShape, 1)), dot(s2, vec4(inShape, 1)));
    }
#endif
    vec3 world = transformPoint(inst, position);
#ifdef SHADOW
    gl_Position = g.cascade[pc.pass] * vec4(world, 1);
#elif defined(LOCAL_SHADOW)
    gl_Position = shadowViews[pc.pass].viewProj * vec4(world, 1);
#elif defined(CLEAN)
    gl_Position = g.cleanViewProj * vec4(world, 1);
#else
#ifdef VOXEL
    // The grid seen along one axis, without perspective.
    vec3 q = (world - g.bounceGrid.xyz) / (g.bounceGrid.w * BOUNCE_CELLS);
    q = pc.mode == 0 ? q.yzx : (pc.mode == 1 ? q.xzy : q);
    gl_Position = vec4(q.xy * 2 - 1, q.z, 1);
#elif defined(SUNVIEW)
    gl_Position = g.cascade[pc.pass] * vec4(world, 1);
#else
    gl_Position = g.viewProj * vec4(world, 1);
    // One corner that is not a number drops the whole triangle, also from the depth that hides other things.
    float clearView = float((inst.flags >> 8) & 0xFFu) / 8;
    if (clearView > 0 && distance(world, g.eye.xyz) < clearView) gl_Position = vec4(uintBitsToFloat(0x7FC00000u));
#endif
#ifdef VELOCITY
    PastRows was = past[id];
    vec4 h = vec4(before, 1);
    outNow = g.cleanViewProj * vec4(world, 1);
    outBefore = g.previousViewProj * vec4(dot(was.row0, h), dot(was.row1, h), dot(was.row2, h), 1);
#endif
#if !defined(DEPTH_ONLY) && !defined(CUT)
    vec3 n = vec3(inNormal, 1 - abs(inNormal.x) - abs(inNormal.y));
    if (n.z < 0) n.xy = (1 - abs(n.yx)) * mix(vec2(-1), vec2(1), greaterThanEqual(n.xy, vec2(0)));
#ifdef SKINNED
    n += turned * length(n);
    if (inst.palette != 0) n = vec3(dot(s0.xyz, n), dot(s1.xyz, n), dot(s2.xyz, n));
#endif
    // Cofactor matrix: correct for non uniform and mirrored scale without an inverse.
    vec3 cx = vec3(inst.row0.x, inst.row1.x, inst.row2.x);
    vec3 cy = vec3(inst.row0.y, inst.row1.y, inst.row2.y);
    vec3 cz = vec3(inst.row0.z, inst.row1.z, inst.row2.z);
    float side = dot(cross(cx, cy), cz) < 0 ? -1.0 : 1.0;
    outNormal = normalize(side * (cross(cy, cz) * n.x + cross(cz, cx) * n.y + cross(cx, cy) * n.z));
    outWorld = world;
    outUv = inUv;
    outInstance = id;
    outLod = uint(gl_DrawID) % LOD_COUNT;
#endif
#endif
#ifdef CUT
    outUv = inUv;
    outInstance = id;
#ifdef NODES
    outWorld = world;
#endif
#endif
}
