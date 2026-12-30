#version 460
#include "common.glsl"
#include "lighting.glsl"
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
#ifdef OVERDRAW
    outColor = vec4(1.0 / 12.0, 0, 0, 0);
#else
    Instance inst = instances[inInstance];
    Surface s = evaluateSurface(materials[inst.material], inWorld, inNormal, inUv);
    float ao = 1;
#ifndef TRANSPARENT
    if (g.ao.z > 0) ao = mix(1.0, textureLod(aoMap, gl_FragCoord.xy * g.viewport.zw, 0).r, 1.0);
#endif
    uint count;
    vec3 color = shade(s, inNormal, inWorld, gl_FragCoord.xy, ao, count);
    color = applyFog(color, inWorld);
#ifdef TRANSPARENT
    outColor = vec4(color * s.alpha, s.alpha);
#else
    const vec3 tint[5] = vec3[](vec3(0.9, 0.9, 0.9), vec3(0.3, 0.8, 0.35), vec3(0.95, 0.75, 0.2), vec3(0.95, 0.4, 0.15), vec3(0.8, 0.2, 0.7));
    float form = 0.45 + 0.55 * (dot(s.normal, normalize(vec3(0.4, 0.8, 0.45))) * 0.5 + 0.5);
    switch (g.counts.w) {
        case 1: color = s.albedo; break;
        case 2: color = s.normal * 0.5 + 0.5; break;
        case 3: color = vec3(s.roughness, s.metallic, 0); break;
        case 4: color = vec3(ao); break;
        case 5: color = heat(float(count) / 16.0) * form; break;
        case 6: color = tint[min(cascadeFor(inWorld), 4)] * (0.3 + 0.7 * sunShadow(inWorld, normalize(inNormal))) * form; break;
        case 7: color = tint[min(inLod, 4u)] * form; break;
        case 9: color = mix(skyLight(s.normal), probeLight(probeNear(inWorld, s.normal), s.normal), probeWeight(inWorld)); break;
        default: break;
    }
    outColor = vec4(color, 1);
#endif
#endif
}
