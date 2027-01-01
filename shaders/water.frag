#version 460
#define LOCAL_SHADOWS
#include "common.glsl"
#include "lighting.glsl"
#include "water.glsl"
layout(location = 0) in vec3 inWorld;
layout(location = 1) in vec2 inStart;
layout(location = 2) in float inCrest;
layout(location = 0) out vec4 outColor;
#define behind aoMap  // The picture without water takes the place that ambient occlusion has elsewhere.

float floorDepth(vec2 uv) { return g.lod.z / max(textureLod(sceneDepth, uv, 0).r, 1e-6); }

void main() {
    Water w = waters[pc.mode];
    vec2 local = vec2(dot(w.rowX.xy, inWorld.xz) + w.rowX.w, dot(w.rowZ.xy, inWorld.xz) + w.rowZ.w);
    if (any(greaterThan(abs(local), vec2(1)))) discard;
    vec2 uv = gl_FragCoord.xy * g.viewport.zw;
    vec3 ray = inWorld - g.eye.xyz;
    float dist = length(ray), z = -(g.view * vec4(inWorld, 1)).z;
    vec3 v = -ray / dist;
    bool below = w.reach.z > 0;

    // The normal of all waves, fading out the ones that are smaller than a pixel. What fades makes it rougher.
    float pixel = dist / g.lod.x * mix(1.0, 4.0, 1 - abs(v.y));
    vec2 slope = vec2(0);
    float lost = 0;
    for (int i = 0; i < WAVES; ++i) {
        vec4 o = w.waves[i];
        float k = length(o.xy), seen = smoothstep(2.0, 6.0, 6.2831853 / k / pixel);
        slope += o.xy * cos(dot(o.xy, inStart) - o.w) * o.z * seen;
        lost += k * k * o.z * o.z * (1 - seen) * 0.5;
    }
    uint bumps = uint(w.reach.w);
    float t = w.more.z;
    vec2 wind = normalize(w.waves[0].xy + vec2(1e-6, 0));
    vec2 small = texture(textures[nonuniformEXT(bumps)], inStart * 0.21 + wind * t * 0.035, g.jitter.z).xy + texture(textures[nonuniformEXT(bumps)], inStart.yx * 0.47 - wind.yx * t * 0.05, g.jitter.z).xy - 1.0;
    float fine = clamp(1 - pixel * 6, 0, 1);
    slope += small * w.shape.w * fine;
    lost += w.shape.w * w.shape.w * 0.02 * (1 - fine);
    vec3 n = normalize(vec3(-slope.x, 1, -slope.y));
    if (below) n = -n;
    if (dot(n, v) < 0.02) n = normalize(n + v * (0.02 - dot(n, v)));

    // What lies below, bent by the waves.
    float bottom = floorDepth(uv);
    float thick = max(bottom - z, 0) * dist / z;
    vec2 bend = (mat3(g.view) * vec3(n.x, 0, n.z)).xy * vec2(g.proj[0][0], -abs(g.proj[1][1])) * 0.5 * min(thick, 3.0) * 0.33 / z;
    vec2 seen = clamp(uv + bend, g.viewport.zw, 1 - g.viewport.zw);
    float other = floorDepth(seen);
    if (other < z) seen = uv;
    else bottom = other;
    thick = below ? 0 : max(bottom - z, 0) * dist / z;
    vec3 ground = g.eye.xyz + ray * (bottom / z);
    float deep = max(inWorld.y - ground.y, 0);
    vec3 color = textureLod(behind, seen, 0).rgb;

    vec3 sun = g.sunDirection.w > 0 ? g.sunColor.rgb * sunShadow(inWorld, vec3(0, 1, 0)) * max(g.sunDirection.y, 0) : vec3(0);
    if (!below) {
        // Sunlight that the waves focus on the ground.
        uint noise = uint(w.more.y);
        if (w.more.x > 0 && g.sunDirection.w > 0 && bottom < 400) {
            vec2 at = ground.xz + g.sunDirection.xz / max(g.sunDirection.y, 0.2) * deep;
            float a = textureLod(textures[nonuniformEXT(noise)], at * 0.13 + wind * t * 0.02, 1).r, b = textureLod(textures[nonuniformEXT(noise)], at.yx * 0.151 - wind * t * 0.023, 1).r;
            float net = pow(clamp(1 - abs(a - b) * 9, 0, 1), 3);
            color *= 1 + w.more.x * (net * 2.4 - 0.45) * clamp(deep * 2, 0, 1) * exp(-deep / max(w.color.w, 0.1)) * clamp(sun.g / max(g.sunColor.g, 1e-3), 0, 1);
        }
        vec3 left = pow(clamp(w.color.rgb, vec3(0.004), vec3(0.999)), vec3(thick / max(w.color.w, 0.01)));
        vec3 glow = w.color.rgb * (sun + skyLight(vec3(0, 1, 0)) * PI) * 0.055;
        color = color * left + glow * (1 - left);
    }

    // Foam where it gets shallow, and on the steepest crests.
    float foam = 0;
    if (w.shape.z > 0 && !below) {
        uint noise = uint(w.more.y);
        float grain = textureLod(textures[nonuniformEXT(noise)], inStart * 0.4 + wind * t * 0.03, log2(max(pixel * 200, 1))).r * 0.6 + textureLod(textures[nonuniformEXT(noise)], inStart.yx * 1.3 - wind * t * 0.05, log2(max(pixel * 650, 1))).r * 0.4;
        float shore = 1 - clamp(deep / (0.45 * w.shape.z), 0, 1);
        shore *= 0.55 + 0.45 * sin(deep * 14 / w.shape.z + t * 1.3);
        float crest = smoothstep(0.28, 0.75, inCrest);
        foam = clamp((max(shore, crest * w.shape.z) + grain - 1.0) * 3.2, 0, 1) * 0.85;
    }

    Surface s;
    s.albedo = vec3(0.8) * foam;
    s.normal = normalize(mix(n, vec3(0, below ? -1 : 1, 0), foam * 0.5));
    s.emissive = vec3(0);
    s.metallic = 0;
    s.roughness = mix(clamp(sqrt(w.more.w * w.more.w + sqrt(lost) * 0.35), 0.045, 0.37), 0.9, foam);
    s.alpha = 1;
    s.occlusion = 1;
    float nv = max(dot(n, v), 0);
    float bounce = 0.02 + 0.98 * pow(1 - nv, 5) * (1 - s.roughness);
    if (below) {
        // Past a certain angle no light gets out, and the surface is a mirror of the deep.
        float sine = 1.33 * sqrt(max(1 - nv * nv, 0));
        bounce = sine >= 1 ? 1 : 0.02 + 0.98 * pow(1 - sqrt(1 - sine * sine), 5);
        vec3 deepColor = g.fogColor.rgb * g.skyTop.w;
        color = mix(color, deepColor, bounce);
    } else {
        uint count;
        vec3 lit = shade(s, vec3(0, 1, 0), inWorld, gl_FragCoord.xy, vec4(0, 0, 0, 1), count);
        color = color * (1 - bounce) * (1 - foam) + lit;
    }
    // The picture behind already went through the air.
    outColor = vec4(mix(color, throughAir(color, inWorld, uv), below ? 1.0 : clamp(bounce + foam + 0.35, 0, 1)), 1);
}
