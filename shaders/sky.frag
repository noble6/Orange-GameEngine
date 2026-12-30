#version 460
#include "common.glsl"
#include "air.glsl"
layout(location = 0) in vec2 inUv;
layout(location = 0) out vec4 outColor;
void main() {
    vec4 h = g.invViewProj * vec4(inUv.x * 2 - 1, 1 - inUv.y * 2, 1, 1);
    vec3 d = normalize(h.xyz / h.w - g.eye.xyz);
    vec3 c = skyColor(d);
    if (g.sunDirection.w > 0) c += g.sunColor.rgb * 40 * smoothstep(0.99985, 0.99997, dot(d, g.sunDirection.xyz)) * step(0, d.y);
    c = throughAir(c, g.eye.xyz + d * 900.0, inUv);
    if (g.counts.w != 0) c = vec3(0.02);
    outColor = vec4(c, 1);
}
