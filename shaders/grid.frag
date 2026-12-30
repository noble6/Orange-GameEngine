#version 460
#include "common.glsl"
layout(location = 0) in vec2 inUv;
layout(location = 0) out vec4 outColor;
layout(set = 1, binding = 2) uniform sampler2D depthMap;

float lines(vec2 p, float cell, vec2 w) {
    vec2 q = abs(fract(p / cell - 0.5) - 0.5) * cell / w;
    return 1 - min(min(q.x, q.y), 1);
}

void main() {
    vec4 h = g.invCleanViewProj * vec4(inUv.x * 2 - 1, 1 - inUv.y * 2, 1, 1);
    vec3 d = h.xyz / h.w - g.eye.xyz;
    float t = -g.eye.y / d.y;
    vec3 p = g.eye.xyz + d * t;
    vec2 w = fwidth(p.xz) * 1.2;
    float size = max(w.x, w.y);
    if (t <= 0 || isnan(size)) discard;
    vec4 clip = g.cleanViewProj * vec4(p, 1);
    if (clip.z / clip.w * 1.0002 < textureLod(depthMap, inUv + g.jitter.xy, 0).r) discard;
    float fade = exp(-length(p - g.eye.xyz) * 0.012);
    float fine = lines(p.xz, 1, w) * (1 - smoothstep(0.08, 0.35, size)) * 0.22;
    float coarse = lines(p.xz, 10, w) * (1 - smoothstep(0.8, 3.5, size)) * 0.42;
    vec4 c = vec4(vec3(0.75), max(fine, coarse) * fade);
    if (abs(p.z) < w.y) c = vec4(0.95, 0.28, 0.25, 0.8 * fade);
    if (abs(p.x) < w.x) c = vec4(0.28, 0.5, 0.98, 0.8 * fade);
    if (c.a < 0.004) discard;
    outColor = c;
}
