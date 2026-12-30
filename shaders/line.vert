#version 460
#include "common.glsl"
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec4 inColor;
layout(location = 0) out vec4 outColor;
void main() {
    gl_Position = g.cleanViewProj * vec4(inPosition, 1);
    outColor = vec4(inColor.rgb, inColor.a * pc.data.x);
}
