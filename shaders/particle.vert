#version 460
#include "common.glsl"
struct Particle { vec4 positionSize; vec4 color; };
layout(set = 0, binding = 10, std430) readonly buffer Particles { Particle particles[]; };
layout(set = 0, binding = 27, std430) readonly buffer Order { uvec2 order[]; };
layout(location = 0) out vec2 outUv;
layout(location = 1) out vec4 outColor;
layout(location = 2) out float outZ;
void main() {
    Particle p = particles[pc.mode != 0 ? order[gl_InstanceIndex].y : gl_InstanceIndex];
    if (p.positionSize.w <= 0) {  // Gone, or out of view.
        gl_Position = vec4(0, 0, -1, 1);
        return;
    }
    vec2 c = vec2(gl_VertexIndex == 1 || gl_VertexIndex == 2 || gl_VertexIndex == 4 ? 1 : -1,
                  gl_VertexIndex == 2 || gl_VertexIndex == 4 || gl_VertexIndex == 5 ? 1 : -1);
    vec4 v = g.view * vec4(p.positionSize.xyz, 1);
    v.xy += c * p.positionSize.w * 0.5;
    gl_Position = g.proj * v;
    outUv = c;
    outColor = p.color;
    outZ = -v.z;
}
