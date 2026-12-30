#version 460
#include "common.glsl"
layout(location = 0) in vec2 inUv;
layout(location = 1) in vec4 inColor;
layout(location = 2) in float inZ;
layout(location = 0) out vec4 outColor;
layout(set = 1, binding = 2) uniform sampler2D depthMap;
void main() {
    float r = dot(inUv, inUv);
    if (r > 1) discard;
    float behind = g.lod.z / max(texelFetch(depthMap, ivec2(gl_FragCoord.xy), 0).r, 1e-7);
    float soft = clamp((behind - inZ) * 3, 0, 1);  // Fade out where the sprite cuts into geometry.
    outColor = inColor * (1 - r) * (1 - r) * soft;
}
