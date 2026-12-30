#version 460
#include "common.glsl"
#include "grass.glsl"
layout(set = 0, binding = 20, std430) readonly buffer Blades { Blade blades[]; };

#ifndef DEPTH_ONLY
layout(location = 0) out vec3 outWorld;
layout(location = 1) out vec3 outNormal;
layout(location = 2) out vec2 outUv;  // Along the blade, tint.
layout(location = 3) flat out uint outInstance;  // The material here.
layout(location = 4) flat out uint outLod;
#endif
invariant gl_Position;

// A blade is a bent strip: 9 vertices near, 5 further away, then a single triangle.
void main() {
    Blade b = blades[gl_InstanceIndex];
    vec2 size = unpackHalf2x16(b.size), lean = unpackHalf2x16(b.lean);
    int segments = int(pc.mode);
    float t = float(gl_VertexIndex >> 1) / float(segments);
    float side = gl_VertexIndex == segments * 2 ? 0.0 : float(gl_VertexIndex & 1) * 2 - 1;

    vec3 facing = vec3(cos(lean.x), 0, sin(lean.x));
    vec3 across = vec3(-facing.z, 0, facing.x);
    // Gusts roll over the field, and each blade trembles a little on its own.
    float time = wind.w;
    float along = dot(b.root.xz, wind.xy);
    float gust = 0.5 + 0.5 * sin(along * 0.18 - time * 1.3 + 1.7 * sin(dot(b.root.xz, vec2(-wind.y, wind.x)) * 0.09 + time * 0.31));
    gust = gust * gust * 0.8 + 0.2;
    float tremble = sin(time * 5.1 + b.root.x * 7.1 + b.root.z * 9.7 + lean.x) * 0.12 * wind.z;
    vec3 blow = vec3(wind.x, 0, wind.y) * (gust * wind.z) + across * tremble;
    vec3 tip = vec3(0, sqrt(max(1 - lean.y * lean.y, 0.1)), 0) + facing * lean.y + blow * 0.75;
    for (uint i = 0; i < grassCounts.x; ++i) {
        vec3 away = b.root - benders[i].xyz;
        float push = clamp(1 - length(away) / benders[i].w, 0, 1);
        if (push > 0) tip += (normalize(vec3(away.x, 0, away.z) + 1e-4) * 2.2 - vec3(0, 0.7, 0)) * push;
    }
    tip.y = max(tip.y, 0.12);
    tip = normalize(tip) * size.x;
    vec3 knee = vec3(0, size.x * 0.55, 0) + tip * 0.12;
    vec3 center = b.root + 2 * t * (1 - t) * knee + t * t * tip;
    vec3 tangent = normalize(2 * (1 - 2 * t) * knee + 2 * t * tip);

    // Never much thinner than a pixel, or it flickers.
    float width = max(size.y * (1 - t * t * 0.75), length(center - g.eye.xyz) / g.lod.x * 0.75);
    vec3 world = center + across * (side * width * 0.5);
    gl_Position = g.viewProj * vec4(world, 1);
#ifndef DEPTH_ONLY
    vec3 n = normalize(cross(across, tangent));
    if (dot(n, g.eye.xyz - center) < 0) n = -n;
    n = normalize(n + across * (side * 0.45));
    vec2 ground = unpackHalf2x16(b.normal);
    // Mostly the light of the ground it stands on, so that a field reads as one surface.
    outNormal = normalize(mix(vec3(ground.x, sqrt(max(1 - dot(ground, ground), 0)), ground.y), n, 0.4));
    outWorld = world;
    outUv = vec2(t, b.tint);
    outInstance = b.material;
    outLod = uint(4 - segments);
#endif
}
