// Which lights reach a point: cached shadow maps and the lists of lamps by part of the view.
layout(set = 0, binding = 8, std430) readonly buffer Clusters { uint clusters[]; };
layout(set = 1, binding = 0) uniform sampler2DArrayShadow shadowMap;
#ifdef LOCAL_SHADOWS
layout(set = 1, binding = 3) uniform sampler2DShadow localShadowMap;
#endif

int cascadeFor(vec3 world) {
    float z = -(g.view * vec4(world, 1)).z;
    for (int i = 0; i < CASCADES; ++i) if (z < g.cascadeSplits[i]) return i;
    return CASCADES;
}

float sampleCascade(vec3 world, vec3 n, int c) {
    float texel = g.cascadeScale[c].w;
    float slope = 1 - max(dot(n, g.sunDirection.xyz), 0);
    vec3 p = (g.cascade[c] * vec4(world + n * texel * (1.0 + 2.0 * slope), 1)).xyz;
    vec2 uv = p.xy * vec2(0.5, -0.5) + 0.5;
    if (p.z >= 1) return 1;
    vec2 t = 1.0 / vec2(textureSize(shadowMap, 0).xy);
#ifdef ONE_TAP
    return texture(shadowMap, vec4(uv, c, p.z));
#endif
    float s = 0;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) s += texture(shadowMap, vec4(uv + vec2(x, y) * t * 1.1, c, p.z));
    return s / 9;
}

float sunShadow(vec3 world, vec3 n) {
    if (g.sunColor.w == 0) return 1;
    int c = cascadeFor(world);
    if (c >= CASCADES) return 1;
    float s = sampleCascade(world, n, c);
    // Blend into the next cascade near the edge so the seam does not show.
    float z = -(g.view * vec4(world, 1)).z;
    float start = c == 0 ? 0 : g.cascadeSplits[c - 1];
    float t = (z - start) / (g.cascadeSplits[c] - start);
    if (t > 0.88) {
        float next = c + 1 < CASCADES ? sampleCascade(world, n, c + 1) : 1.0;
        s = mix(s, next, (t - 0.88) / 0.12);
    }
    return s;
}

#ifdef LOCAL_SHADOWS
// d points from the surface to the light.
float localShadow(GpuLight light, vec3 world, vec3 n, vec3 d) {
    uint view = uint(light.params.y) - 1;
    if (light.color.w == 0) {
        vec3 a = abs(d);
        view += a.x >= max(a.y, a.z) ? (d.x < 0 ? 0 : 1) : (a.y >= a.z ? (d.y < 0 ? 2 : 3) : (d.z < 0 ? 4 : 5));
    }
    ShadowView s = shadowViews[view];
    float dist = length(d);
    float slope = 1 - max(dot(n, d) / dist, 0);
    vec4 p = s.viewProj * vec4(world + n * (s.params.x * dist * (1.0 + 2.5 * slope)), 1);
    if (p.w <= 0) return 1;
    p.xyz /= p.w;
    vec2 uv = p.xy * vec2(0.5, -0.5) + 0.5;
    float t = s.params.y, sum = 0;
#ifdef ONE_TAP
    return texture(localShadowMap, vec3(s.rect.xy + clamp(uv, vec2(t), vec2(1 - t)) * s.rect.zw, min(p.z, 1.0)));
#endif
    for (int i = 0; i < 4; ++i) {
        vec2 o = vec2(i & 1, i >> 1) * 1.6 - 0.8;
        vec2 at = clamp(uv + o * t, vec2(t), vec2(1 - t));
        sum += texture(localShadowMap, vec3(s.rect.xy + at * s.rect.zw, min(p.z, 1.0)));
    }
    return sum * 0.25;
}
#endif

uint clusterIndex(vec2 frag, float z) {
    uint slice = uint(clamp(log2(max(z, 1e-4)) * g.cluster.x + g.cluster.y, 0, CLUSTER_Z - 1));
    uvec2 tile = uvec2(clamp(frag * g.viewport.zw, 0.0, 0.9999) * vec2(CLUSTER_X, CLUSTER_Y));
    return (tile.x + tile.y * CLUSTER_X + slice * CLUSTER_X * CLUSTER_Y) * CLUSTER_STRIDE;
}
