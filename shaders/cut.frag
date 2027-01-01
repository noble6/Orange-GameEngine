#version 460
#extension GL_EXT_nonuniform_qualifier : require
#include "common.glsl"
// Depth of surfaces with holes.
layout(location = 0) in vec2 inUv;
layout(location = 1) flat in uint inInstance;
layout(set = 0, binding = 11) uniform sampler2D textures[];
#ifdef NODES
layout(location = 2) in vec3 inWorld;
#include "graph.glsl"
void main() {
    Instance inst = instances[inInstance];
    Material m = materials[inst.material];
    graphResult.alpha = m.baseColor.a;
    if (m.grassColor.y >= 0) runGraph(uint(m.grassColor.y), inst, inWorld, normalize(cross(dFdx(inWorld), dFdy(inWorld))), inUv);
    if (graphResult.alpha < m.grassColor.w) discard;
}
#else
#include "cut.glsl"
void main() {
    if (isHole(materials[instances[inInstance].material], inUv, g.jitter.z)) discard;
}
#endif
