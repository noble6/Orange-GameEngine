#version 460
#include "common.glsl"
layout(location = 0) in vec4 inNow;
layout(location = 1) in vec4 inBefore;
layout(location = 0) out vec2 outMotion;
void main() {
    outMotion = (inNow.xy / inNow.w - inBefore.xy / inBefore.w) * vec2(0.5, -0.5);
}
