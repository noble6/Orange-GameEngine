#version 460
#include "common.glsl"
#include "lighting.glsl"
#include "decals.glsl"
#ifdef NODES
#include "graph.glsl"

Surface graphSurface(Material m, Instance inst, vec3 world, vec3 normal, vec2 uv) {
    vec3 n = normalize(normal);
    graphResult = GraphResult(m.baseColor.rgb, m.emissive.rgb, n, m.params.x, m.params.y, m.baseColor.a, m.grassColor.z);
    runGraph(uint(m.grassColor.x), inst, world, n, uv);
    GraphResult r = graphResult;
    return Surface(r.color, r.normal, r.glow, r.metallic, clamp(r.roughness, 0.045, 1), r.alpha, r.shade);
}
#endif
#ifdef GRASS
#include "grass.glsl"
#endif
layout(location = 0) in vec3 inWorld;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) flat in uint inInstance;
layout(location = 4) flat in uint inLod;
layout(location = 0) out vec4 outColor;

vec3 heat(float t) {
    t = clamp(t, 0, 1);
    return clamp(vec3(min(4 * t - 1.5, 4.5 - 4 * t), min(4 * t - 0.5, 3.5 - 4 * t), min(4 * t + 0.5, 2.5 - 4 * t)), 0, 1);
}

void main() {
#ifdef TWO_SIDED
    vec3 normal = gl_FrontFacing ? inNormal : -inNormal;
#else
    vec3 normal = inNormal;
#endif
#ifdef OVERDRAW
    outColor = vec4(1.0 / 12.0, 0, 0, 0);
#else
    vec4 nearby = vec4(0, 0, 0, 1);
#ifdef GRASS
    Material m = materials[inInstance];
    vec3 root = m.baseColor.rgb * textureLod(textures[nonuniformEXT(m.albedoMap)], inWorld.xz * m.params.w, 5).rgb;
    Surface s;
    // From afar a field takes on the color of the ground that is drawn beyond it.
    float far = clamp(length(inWorld - g.eye.xyz) / form.w, 0, 1);
    s.albedo = mix(root * 0.6, mix(m.grassColor.rgb * inUv.y, root * 1.15, far * 0.85), smoothstep(0.0, 0.9, inUv.x));
    s.normal = normalize(normal);
    s.emissive = vec3(0);
    s.roughness = 0.62;
    s.metallic = 0;
    s.occlusion = mix(mix(0.45, 0.85, far), 1.0, inUv.x);
    s.alpha = 1;
#else
    Instance inst = instances[inInstance];
#ifdef NODES
    Surface s = graphSurface(materials[inst.material], inst, inWorld, normal, inUv);
#else
    Surface s = evaluateSurface(materials[inst.material], inWorld, normal, inUv);
#endif
#ifndef TRANSPARENT
    if (g.more.x > 0 && (inst.flags & FLAG_NO_DECALS) == 0) applyDecals(s, inWorld, normal, gl_FragCoord.xy);
#endif
#endif
#ifndef TRANSPARENT
    if (g.ao.z > 0) nearby = textureLod(aoMap, gl_FragCoord.xy * g.viewport.zw, 0);
#endif
    uint count;
    vec3 color = shade(s, normal, inWorld, gl_FragCoord.xy, nearby, count);
#ifdef GRASS
    // Leaves let light through when the sun is behind them.
    if (g.sunDirection.w > 0) {
        float through = pow(max(dot(normalize(inWorld - g.eye.xyz), g.sunDirection.xyz), 0), 4) * inUv.x * 0.16;
        if (through > 0.01) color += s.albedo * g.sunColor.rgb * through * sunShadow(inWorld, s.normal);
    }
#endif
    color = throughAir(color, inWorld, gl_FragCoord.xy * g.viewport.zw);
#ifdef TRANSPARENT
    outColor = vec4(color * s.alpha, s.alpha);
#else
    const vec3 tint[5] = vec3[](vec3(0.9, 0.9, 0.9), vec3(0.3, 0.8, 0.35), vec3(0.95, 0.75, 0.2), vec3(0.95, 0.4, 0.15), vec3(0.8, 0.2, 0.7));
    float form = 0.45 + 0.55 * (dot(s.normal, normalize(vec3(0.4, 0.8, 0.45))) * 0.5 + 0.5);
    switch (g.counts.w) {
        case 1: color = s.albedo; break;
        case 2: color = s.normal * 0.5 + 0.5; break;
        case 3: color = vec3(s.roughness, s.metallic, 0); break;
        case 4: color = vec3(nearby.a); break;
        case 5: color = heat(float(count) / 16.0) * form; break;
        case 6: color = tint[min(cascadeFor(inWorld), 4)] * (0.3 + 0.7 * sunShadow(inWorld, normalize(normal))) * form; break;
        case 7: color = tint[min(inLod, 4u)] * form; break;
        case 9: color = mix(skyLight(s.normal), probeLight(probeNear(inWorld, s.normal), s.normal), probeWeight(inWorld)) * nearby.a + nearby.rgb; break;
        default: break;
    }
    outColor = vec4(color, 1);
#endif
#endif
}
