#version 460
#include "common.glsl"
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec2 inNormal;
layout(location = 2) in vec2 inUv;
layout(set = 0, binding = 5, std430) readonly buffer VisibleList { uint visible[]; };

layout(location = 0) out vec3 outWorld;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec2 outUv;
layout(location = 3) flat out uint outInstance;
layout(location = 4) flat out uint outLod;
invariant gl_Position;

void main() {
    uint id = pc.direct != 0 ? pc.direct - 1 : visible[gl_InstanceIndex];
    Instance inst = instances[id];
    vec3 world = transformPoint(inst, inPosition);
#ifdef SHADOW
    gl_Position = g.cascade[pc.pass] * vec4(world, 1);
#else
    gl_Position = g.viewProj * vec4(world, 1);
#ifndef DEPTH_ONLY
    vec3 n = vec3(inNormal, 1 - abs(inNormal.x) - abs(inNormal.y));
    if (n.z < 0) n.xy = (1 - abs(n.yx)) * mix(vec2(-1), vec2(1), greaterThanEqual(n.xy, vec2(0)));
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
}
