#extension GL_EXT_nonuniform_qualifier : require
layout(set = 0, binding = 11) uniform sampler2D textures[];
layout(set = 1, binding = 1) uniform sampler2D aoMap;
#include "shadows.glsl"
#include "air.glsl"

const float PI = 3.14159265;

vec3 perturbNormal(vec3 n, vec3 world, vec2 uv, vec3 t) {
    vec3 dp1 = dFdx(world), dp2 = dFdy(world);
    vec2 du1 = dFdx(uv), du2 = dFdy(uv);
    vec3 p2 = cross(dp2, n), p1 = cross(n, dp1);
    vec3 T = p2 * du1.x + p1 * du2.x;
    vec3 B = p2 * du1.y + p1 * du2.y;
    float m = max(dot(T, T), dot(B, B));
    if (m < 1e-20) return n;
    float k = inversesqrt(m);
    return normalize(T * (k * t.x) - B * (k * t.y) + n * t.z);
}

vec3 brdf(vec3 n, vec3 v, vec3 l, vec3 albedo, vec3 f0, float rough) {
    vec3 h = normalize(v + l);
    float nl = max(dot(n, l), 0), nv = max(dot(n, v), 1e-4), nh = max(dot(n, h), 0), vh = max(dot(v, h), 0);
    float a = rough * rough, a2 = a * a;
    float d = nh * nh * (a2 - 1) + 1;
    float D = a2 / (PI * d * d);
    float V = 0.5 / max(nl * sqrt(nv * nv * (1 - a2) + a2) + nv * sqrt(nl * nl * (1 - a2) + a2), 1e-5);
    vec3 F = f0 + (1 - f0) * pow(1 - vh, 5);
    return (albedo / PI * (1 - F) + D * V * F) * nl;
}

struct Surface {
    vec3 albedo;
    vec3 normal;
    vec3 emissive;
    float metallic, roughness, alpha, occlusion;
};

#include "terrain.glsl"

float valueNoise(vec2 p) {
    vec2 i = floor(p), f = p - i;
    f = f * f * (3 - 2 * f);
    vec4 h = fract(sin(vec4(dot(i, vec2(12.99, 78.23)), dot(i + vec2(1, 0), vec2(12.99, 78.23)), dot(i + vec2(0, 1), vec2(12.99, 78.23)), dot(i + vec2(1, 1), vec2(12.99, 78.23)))) * 43758.5453);
    return mix(mix(h.x, h.y, f.x), mix(h.z, h.w, f.x), f.y);
}

Surface terrainSurface(Material m, vec3 world, vec3 n) {
    vec4 w = terrainWeights(m, world);
    // The branches below differ between neighbouring pixels, so take the derivatives here.
    float bias = exp2(g.jitter.z);
    vec3 dx = dFdx(world) * bias, dy = dFdy(world) * bias;
    vec3 a = abs(n);
    uint plane = a.y > 0.72 ? 0 : (a.x > a.z ? 1 : 2);
    vec2 uv = plane == 0 ? world.xz : (plane == 1 ? world.zy : world.xy);
    vec2 ux = plane == 0 ? dx.xz : (plane == 1 ? dx.zy : dx.xy);
    vec2 uy = plane == 0 ? dy.xz : (plane == 1 ? dy.zy : dy.xy);
    // Large soft patches, so that the repetition of the textures does not show from above.
    float patches = 0.8 + 0.4 * (0.65 * valueNoise(world.xz / 31.0) + 0.35 * valueNoise(world.xz / 7.3));
    Surface s = Surface(vec3(0), vec3(0), vec3(0), 0, 0, 1, 0);
    vec2 tilt = vec2(0);
    float sum = 0;
    for (int i = 0; i < 4; ++i) {
        if (w[i] < 0.01) continue;
        Material l = materials[uint(m.params[i])];
        float k = l.params.w;
        vec3 color = l.baseColor.rgb;
        vec3 texel = textureGrad(textures[nonuniformEXT(l.albedoMap)], uv * k, ux * k, uy * k).rgb;
        vec3 orm = l.ormMap != 0 ? textureGrad(textures[nonuniformEXT(l.ormMap)], uv * k, ux * k, uy * k).rgb : vec3(1);
        // Where two layers meet, the brighter grains of each come through first.
        float weight = w[i] * w[i] * (0.15 + dot(texel, vec3(0.33)));
        s.albedo += weight * color * texel * patches;
        s.occlusion += weight * orm.r;
        s.roughness += weight * l.params.y * orm.g;
        s.metallic += weight * l.params.x * orm.b;
        s.emissive += weight * l.emissive.rgb;
        if (l.normalMap != 1) tilt += weight * l.params.z * (textureGrad(textures[nonuniformEXT(l.normalMap)], uv * k, ux * k, uy * k).xy * 2 - 1);
        sum += weight;
    }
    sum = 1 / max(sum, 1e-5);
    s.albedo *= sum;
    s.occlusion *= sum;
    s.roughness = clamp(s.roughness * sum, 0.045, 1);
    s.metallic *= sum;
    s.emissive *= sum;
    tilt *= sum;
    s.normal = normalize(n + (plane == 0 ? vec3(tilt.x, 0, tilt.y) : (plane == 1 ? vec3(0, tilt.y, tilt.x) : vec3(tilt.x, tilt.y, 0))));
    return s;
}

Surface evaluateSurface(Material m, vec3 world, vec3 normal, vec2 uv) {
    vec3 n = normalize(normal);
    if ((m.flags & 2u) != 0) return terrainSurface(m, world, n);
    if ((m.flags & 1u) != 0) {
        vec3 a = abs(n);
        uv = a.y > max(a.x, a.z) ? world.xz * vec2(1, 1) : (a.x > a.z ? vec2(world.z * -sign(n.x), -world.y) : vec2(world.x * sign(n.z), -world.y));
    }
    uv *= m.params.w;
    Surface s;
    vec4 base = m.baseColor * texture(textures[nonuniformEXT(m.albedoMap)], uv, g.jitter.z);
    vec3 orm = texture(textures[nonuniformEXT(m.ormMap)], uv, g.jitter.z).rgb;
    s.albedo = base.rgb;
    s.alpha = base.a;
    s.occlusion = orm.r;
    s.roughness = clamp(m.params.y * orm.g, 0.045, 1);
    s.metallic = m.params.x * orm.b;
    s.emissive = m.emissive.rgb;
    if (m.emissive.w > 0) s.emissive *= texture(textures[nonuniformEXT(uint(m.emissive.w))], uv, g.jitter.z).rgb;
    s.normal = n;
    if (m.normalMap != 1) {
        vec3 t = vec3(texture(textures[nonuniformEXT(m.normalMap)], uv, g.jitter.z).xy * 2 - 1, 0);
        t.z = sqrt(max(1 - dot(t.xy, t.xy), 0.0));
        t.xy *= m.params.z;
        s.normal = perturbNormal(n, world, uv, normalize(t));
    }
    return s;
}

#include "bounce.glsl"
layout(set = 1, binding = 5) uniform sampler3D bounceVolume;

layout(set = 1, binding = 6) uniform sampler2D lastPicture;
#ifndef SCENE_DEPTH
layout(set = 1, binding = 2) uniform sampler2D sceneDepth;
#endif

// Follows a mirrored ray through the depth of this frame and takes the color from the last one. That needs no
// extra targets, and only surfaces smooth enough to show it pay. The last value tells how far to trust the hit.
vec4 screenReflection(vec3 world, vec3 n, vec3 r, vec2 frag, float rough) {
    float near = g.lod.z;
    float away = distance(world, g.eye.xyz);
    vec3 from = world + n * (0.01 + away * 0.002);
    vec4 a = g.viewProj * vec4(from, 1), b = g.viewProj * vec4(r, 0);
    // Stop before the ray passes the camera, and where it leaves the screen.
    float reach = 60;
    if (b.w < 0) reach = min(reach, (a.w - near) / -b.w * 0.95);
    if (reach <= 0) return vec4(0);
    vec3 p0 = a.xyz / a.w, p1 = (a + b * reach).xyz / (a.w + b.w * reach);
    vec3 along = p1 - p0;
    vec2 room = (sign(along.xy) - p0.xy) / (abs(along.xy) + 1e-6) * sign(along.xy);
    float end = min(1, min(room.x, room.y));
    const int STEPS = 16;
    vec2 seed = frag + g.jitter.xy * g.viewport.xy * 61;
    float t = 0, last = 0, noise = fract(52.9829189 * fract(dot(seed, vec2(0.06711056, 0.00583715))));
    for (int i = 0; i < STEPS; ++i) {
        t = end * pow((float(i) + 0.3 + 0.7 * noise) / STEPS, 1.4);
        vec3 p = p0 + along * t;
        float d = textureLod(sceneDepth, vec2(p.x, -p.y) * 0.5 + 0.5, 0).r;
        if (d > p.z) {
            for (int k = 0; k < 4; ++k) {
                float mid = (last + t) * 0.5;
                p = p0 + along * mid;
                if (textureLod(sceneDepth, vec2(p.x, -p.y) * 0.5 + 0.5, 0).r > p.z) t = mid;
                else last = mid;
            }
            p = p0 + along * t;
            vec2 uv = vec2(p.x, -p.y) * 0.5 + 0.5;
            d = textureLod(sceneDepth, uv, 0).r;
            float behind = near / p.z - near / d;  // Meters between the ray and what is seen there.
            if (behind > 0.25 + near / d * 0.03) {
                last = t;  // Went behind something. It may come out again.
                continue;
            }
            vec4 hit = g.invViewProj * vec4(p.xy, d, 1);
            vec4 before = g.previousViewProj * vec4(hit.xyz / hit.w, 1);
            vec2 old = vec2(before.x, -before.y) / before.w * 0.5 + 0.5;
            vec2 edge = min(min(uv, old), 1 - max(uv, old));
            float trust = clamp(min(edge.x, edge.y) * 12, 0, 1) * (1 - smoothstep(0.25, 0.4, rough));
            if (trust <= 0) return vec4(0);
            vec3 c = textureLod(lastPicture, old, 0).rgb;
            return vec4(c / max(1 - max(c.r, max(c.g, c.b)), 0.02), trust);
        }
        last = t;
    }
    return vec4(0);
}

// How much the probes count here. Fades to 0 where the grid ends.
float probeWeight(vec3 world) {
    if (g.bounceParams.y == 0) return 0;
    vec3 p = (world - g.bounceGrid.xyz) / g.bounceGrid.w;
    vec3 edge = min(p, BOUNCE_CELLS - p);
    return clamp((min(edge.x, min(edge.y, edge.z)) - 1) / 3, 0, 1);
}

Probe probeNear(vec3 world, vec3 n) { return fetchProbe(bounceVolume, g.bounceGrid.xyz, world + n * g.bounceGrid.w * 0.6); }

vec3 shade(Surface s, vec3 geometric, vec3 world, vec2 frag, float ao, out uint lightCount) {
    vec3 v = normalize(g.eye.xyz - world);
    vec3 n = s.normal;
    vec3 f0 = mix(vec3(0.04), s.albedo, s.metallic);
    vec3 diffuse = s.albedo * (1 - s.metallic);
    vec3 color = s.emissive;

    if (g.sunDirection.w > 0 && dot(n, g.sunDirection.xyz) > 0) {
        float shadow = sunShadow(world, normalize(geometric));
        if (shadow > 0) color += brdf(n, v, g.sunDirection.xyz, diffuse, f0, s.roughness) * g.sunColor.rgb * shadow;
    }

    float z = -(g.view * vec4(world, 1)).z;
    uint at = clusterIndex(frag, z);
    lightCount = clusters[at];
    for (uint i = 0; i < lightCount; ++i) {
        GpuLight light = lights[clusters[at + 1 + i]];
        vec3 d = light.positionRange.xyz - world;
        float d2 = dot(d, d);
        float range = light.positionRange.w;
        if (d2 > range * range) continue;
        vec3 l = d * inversesqrt(max(d2, 1e-6));
        float window = clamp(1 - pow(d2 / (range * range), 2), 0, 1);
        float power = window * window / max(d2, 0.01);
        if (light.color.w > 0) power *= smoothstep(light.direction.w, light.params.x, dot(-l, light.direction.xyz));
#ifdef LOCAL_SHADOWS
        if (power > 0 && light.params.y > 0) power *= localShadow(light, world, normalize(geometric), d);
#endif
        if (power > 0) color += brdf(n, v, l, diffuse, f0, s.roughness) * light.color.rgb * power;
    }

    // Ambient light from the probes near the camera, and from the plain sky further away.
    float occlusion = ao * s.occlusion;
    vec3 irradiance = skyLight(n);
    vec3 r = reflect(-v, n);
    vec3 rough = skyLight(r), mirror = skyColor(r) * g.skyHorizon.w;
    float near = probeWeight(world);
    if (near > 0) {
        Probe probe = probeNear(world, n);
        irradiance = mix(irradiance, probeLight(probe, n), near);
        vec3 along = probeLight(probe, r);
        // The sky is reflected only as far as it can be seen from here.
        const vec3 weight = vec3(0.2126, 0.7152, 0.0722);
        mirror *= mix(1, clamp(dot(along, weight) / max(dot(rough, weight), 1e-4), 0, 1), near);
        rough = mix(rough, along, near);
    }
    float nv = max(dot(n, v), 0);
    vec4 k = s.roughness * vec4(-1, -0.0275, -0.572, 0.022) + vec4(1, 0.0425, 1.04, -0.04);
    float a004 = min(k.x * k.x, exp2(-9.28 * nv)) * k.x + k.y;
    vec2 ab = vec2(-1.04, 1.04) * a004 + k.zw;
    mirror = mix(mirror, rough, s.roughness * (2 - s.roughness));
    if (g.bounceParams.w > 0 && s.roughness < 0.38) {
        vec3 part = f0 * ab.x + ab.y;
        if (max(part.r, max(part.g, part.b)) > 0.05) {
            vec4 hit = screenReflection(world, normalize(geometric), r, frag, s.roughness);
            mirror = mix(mirror, hit.rgb, hit.a);
        }
    }
    float specOcclusion = clamp(pow(nv + occlusion, exp2(-16 * s.roughness - 1)) - 1 + occlusion, 0, 1);
    color += diffuse * irradiance * occlusion + mirror * (f0 * ab.x + ab.y) * specOcclusion;
    return color;
}
