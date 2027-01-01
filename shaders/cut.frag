#version 460
#extension GL_EXT_nonuniform_qualifier : require
#include "common.glsl"
// Depth of surfaces with holes.
layout(location = 0) in vec2 inUv;
layout(location = 1) flat in uint inInstance;
layout(set = 0, binding = 11) uniform sampler2D textures[];
#include "cut.glsl"
void main() {
    if (isHole(materials[instances[inInstance].material], inUv, g.jitter.z)) discard;
}
