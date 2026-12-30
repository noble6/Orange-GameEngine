#version 460
#include "common.glsl"
layout(location = 0) in vec4 inColor;
layout(location = 0) out vec4 outColor;
layout(set = 1, binding = 2) uniform sampler2D depthMap;
void main() {
    // Tested by hand, because the scene depth may have a different size than the output.
    float scene = textureLod(depthMap, gl_FragCoord.xy * g.target.zw + g.jitter.xy, 0).r;
    if ((gl_FragCoord.z >= scene) == (pc.data.y > 0)) discard;
    outColor = inColor;
}
