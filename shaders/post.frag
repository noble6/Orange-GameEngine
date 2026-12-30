#version 460
#include "common.glsl"
layout(location = 0) in vec2 inUv;
layout(location = 0) out vec4 outColor;
layout(set = 1, binding = 0) uniform sampler2D hdr;
layout(set = 1, binding = 1) uniform sampler2D bloomMap;
layout(set = 1, binding = 2) uniform sampler2D selection;
layout(set = 0, binding = 22, std430) readonly buffer Exposure { float adapted; } eye;

// AgX style display transform: bright saturated light fades to white the way film does, instead of
// clipping one channel at a time and shifting hue. The result is already display encoded.
vec3 displayTransform(vec3 c, float saturation) {
    const mat3 inset = mat3(0.842479062253094, 0.0423282422610123, 0.0423756549057051, 0.0784335999999992, 0.878468636469772, 0.0784336,
                            0.0792237451477643, 0.0791661274605434, 0.879142973793104);
    const mat3 outset = mat3(1.19687900512017, -0.0528968517574562, -0.0529716355144438, -0.0980208811401368, 1.15190312990417, -0.0980434501171241,
                             -0.0990297440797205, -0.0989611768448433, 1.15107367264116);
    c = clamp(log2(max(inset * c, vec3(1e-10))), -12.47393, 4.026069);
    c = (c + 12.47393) / 16.5;
    vec3 c2 = c * c, c4 = c2 * c2;
    c = 15.5 * c4 * c2 - 40.14 * c4 * c + 31.96 * c4 - 6.868 * c2 * c + 0.4298 * c2 + 0.1191 * c - 0.00232;
    c = pow(max(c, vec3(0)), vec3(1.22));  // Punchier than the neutral look.
    c = mix(vec3(dot(c, vec3(0.2126, 0.7152, 0.0722))), c, saturation * 1.28);
    return clamp(outset * c, 0, 1);
}

vec3 encode(vec3 c) {
    return mix(c * 12.92, 1.055 * pow(max(c, vec3(1e-6)), vec3(1 / 2.4)) - 0.055, greaterThan(c, vec3(0.0031308)));
}

vec3 grade(vec2 uv) {
    vec3 c = textureLod(hdr, uv, 0).rgb;
    if (pc.data.z > 0) c /= max(1 - max(c.r, max(c.g, c.b)), 1e-3);  // Undo what temporal.comp stores.
    if (g.post.y > 0) c = mix(c, textureLod(bloomMap, uv, 0).rgb, g.post.y);
    return displayTransform(c * (pc.data.w > 0 ? eye.adapted : 1.0) * g.post.x * 1.25, g.post.w);
}

float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

// Edge blur working directly on graded color. Doing it here saves a full resolution target and pass.
vec3 antialias(vec2 uv) {
    vec2 t = g.target.zw;
    vec3 m = grade(uv);
    if (pc.data.x == 0) return m;
    float lm = luma(m);
    float nw = luma(grade(uv + vec2(-0.5, -0.5) * t)), ne = luma(grade(uv + vec2(0.5, -0.5) * t));
    float sw = luma(grade(uv + vec2(-0.5, 0.5) * t)), se = luma(grade(uv + vec2(0.5, 0.5) * t));
    float lo = min(lm, min(min(nw, ne), min(sw, se))), hi = max(lm, max(max(nw, ne), max(sw, se)));
    if (hi - lo < max(0.035, hi * 0.11)) return m;
    vec2 dir = vec2((sw + se) - (nw + ne), (nw + sw) - (ne + se));
    float reduce = max((nw + ne + sw + se) * 0.03125, 1.0 / 128);
    dir = clamp(dir / (min(abs(dir.x), abs(dir.y)) + reduce), -8.0, 8.0) * t;
    vec3 a = 0.5 * (grade(uv + dir * (1.0 / 3 - 0.5)) + grade(uv + dir * (2.0 / 3 - 0.5)));
    vec3 b = a * 0.5 + 0.25 * (grade(uv - dir * 0.5) + grade(uv + dir * 0.5));
    float lb = luma(b);
    return lb < lo || lb > hi ? a : b;
}

void main() {
    vec3 c;
    if (g.counts.w == 8) {
        float t = textureLod(hdr, inUv, 0).r;
        c = clamp(vec3(min(4 * t - 1.5, 4.5 - 4 * t), min(4 * t - 0.5, 3.5 - 4 * t), min(4 * t + 0.5, 2.5 - 4 * t)), 0, 1) * step(1e-4, t);
        if (t > 1) c = vec3(1);
    } else if (g.counts.w != 0) {
        c = encode(clamp(textureLod(hdr, inUv, 0).rgb, 0, 1));
    } else {
        c = antialias(inUv);
        vec2 q = inUv - 0.5;
        c *= 1 - g.post.z * smoothstep(0.15, 0.75, dot(q, q) * 1.6);
        c += (fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) - 0.5) / 255;
    }
    if (pc.data.y > 0) {
        float here = textureLod(selection, inUv, 0).r, around = 0;
        for (int i = 0; i < 12; ++i) {
            float a = float(i) * 0.5235988;
            around = max(around, textureLod(selection, inUv + vec2(cos(a), sin(a)) * g.target.zw * 2.2, 0).r);
        }
        if (here < 0.5 && around > 0) c = mix(c, vec3(1.0, 0.52, 0.08), 0.95);
    }
    outColor = vec4(c, 1);
}
