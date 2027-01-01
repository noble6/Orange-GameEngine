// Materials made of nodes. See MaterialGraph.cpp, where the steps are explained and which does the same on the CPU.
// Expects textures[] to be declared.
//
// There are two ways to run a program. Right after a change its steps are read one by one from a buffer. Meanwhile
// GraphLinker.cpp takes the same shader compiled with LINKED and fills in graphLinked(), which calls the function of each
// step directly. What the numbers are is read from the buffer in both cases.
#include "normal.glsl"
layout(set = 0, binding = 29, std430) readonly buffer Programs { uvec4 programs[]; };

struct GraphResult {
    vec3 color, glow, normal;
    float metallic, roughness, alpha, shade;
};

uint graphHash(ivec3 p) {
    uint h = uint(p.x) * 0x8da6b343u ^ uint(p.y) * 0xd8163841u ^ uint(p.z) * 0xcb1ab31fu;
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    return h ^ h >> 15;
}
float graphUnit(uint h) { return float(h & 0xFFFFFFu) / 16777215.0; }

float graphNoise(vec3 p) {
    ivec3 i = ivec3(floor(p));
    vec3 f = fract(p);
    f = f * f * f * (f * (f * 6 - 15) + 10);
    vec4 near = vec4(graphUnit(graphHash(i)), graphUnit(graphHash(i + ivec3(1, 0, 0))), graphUnit(graphHash(i + ivec3(0, 1, 0))), graphUnit(graphHash(i + ivec3(1, 1, 0))));
    vec4 far = vec4(graphUnit(graphHash(i + ivec3(0, 0, 1))), graphUnit(graphHash(i + ivec3(1, 0, 1))), graphUnit(graphHash(i + ivec3(0, 1, 1))), graphUnit(graphHash(i + ivec3(1, 1, 1))));
    vec4 v = mix(near, far, f.z);
    vec2 w = mix(v.xz, v.yw, f.x);
    return mix(w.x, w.y, f.y);
}

vec2 graphCells(vec3 p) {
    ivec3 at = ivec3(floor(p));
    vec3 f = fract(p);
    float best = 9;
    float id = 0;
    for (int n = 0; n < 27; ++n) {
        ivec3 o = ivec3(n % 3, n / 3 % 3, n / 9) - 1;
        uint h = graphHash(at + o);
        vec3 to = vec3(o) + vec3(h & 1023u, h >> 10 & 1023u, h >> 20 & 1023u) / 1023.0 - f;
        float d = dot(to, to);
        if (d < best) {
            best = d;
            id = graphUnit(h * 0x9E3779B1u >> 4);
        }
    }
    return vec2(sqrt(best), id);
}

// What the steps know about the point they are run for.
vec3 graphWorld, graphNormal;
Instance graphInstance;
GraphResult graphResult;
vec4 graphSeeds[4];
uint graphStart, graphNumbers;

// From the world into the space of the object.
vec3 graphPlace(vec3 world) {
    Instance i = graphInstance;
    vec3 p = world - vec3(i.row0.w, i.row1.w, i.row2.w);
    vec3 x = vec3(i.row0.x, i.row1.x, i.row2.x), y = vec3(i.row0.y, i.row1.y, i.row2.y), z = vec3(i.row0.z, i.row1.z, i.row2.z);
    vec3 yz = cross(y, z);
    float d = dot(x, yz);
    return vec3(dot(p, yz), dot(p, cross(z, x)), dot(p, cross(x, y))) / (abs(d) < 1e-12 ? 1e-12 : d);
}

#define STEP(name) vec4 name(const vec4 a, const vec4 b, const vec4 c, const uint z)
STEP(graphStep0) { return a + b; }
STEP(graphStep1) { return a - b; }
STEP(graphStep2) { return a * b; }
STEP(graphStep3) { return mix(a / mix(b, vec4(1), lessThan(abs(b), vec4(1e-6))), vec4(0), lessThan(abs(b), vec4(1e-6))); }
STEP(graphStep4) { return pow(max(a, vec4(1e-6)), b); }
STEP(graphStep5) { return min(a, b); }
STEP(graphStep6) { return max(a, b); }
STEP(graphStep7) { return mix(a, b, c); }
STEP(graphStep8) {
    vec4 r = vec4(0);
    vec4 d = c - b;
    vec4 t = clamp((a - b) / mix(d, vec4(1e-5), lessThan(abs(d), vec4(1e-5))), 0, 1);
    r = t * t * (3 - 2 * t);
    return r;
}
STEP(graphStep9) { return sin(a); }
STEP(graphStep10) { return fract(a); }
STEP(graphStep11) { return floor(a); }
STEP(graphStep12) { return abs(a); }
STEP(graphStep13) { return vec4(dot(a.xyz, b.xyz)); }
STEP(graphStep14) { return vec4(length(a.xyz)); }
STEP(graphStep15) {
    vec4 r = vec4(0);
    float l = length(a.xyz);
    r = l > 1e-12 ? vec4(a.xyz / l, 0) : vec4(0);
    return r;
}
STEP(graphStep16) { return vec4(a.x, b.x, c.x, 0); }
STEP(graphStep17) { return vec4(z == 0 ? a.x : (z == 1 ? a.y : (z == 2 ? a.z : a.w))); }
STEP(graphStep18) {
    vec4 r = vec4(0);
    vec3 p = a.xyz;
    float sum = 0, share = 0.5, whole = 0;
    for (uint k = 0; k < z; ++k) {
        sum += graphNoise(p) * share;
        whole += share;
        share *= 0.5;
        p = p * 2 + vec3(17.3, 9.1, 31.7);
    }
    r = vec4(sum / max(whole, 1e-6));
    return r;
}
STEP(graphStep19) { return vec4(graphCells(a.xyz), 0, 0); }
STEP(graphStep20) { return vec4(graphUnit(graphHash(ivec3(floor(a.xyz))))); }
STEP(graphStep21) { return texture(textures[nonuniformEXT(z)], a.xy, g.jitter.z); }
STEP(graphStep22) {
    vec4 r = vec4(0);
    vec3 t = vec3(texture(textures[nonuniformEXT(z)], a.xy, g.jitter.z).xy * 2 - 1, 0);
    t.z = sqrt(max(1 - dot(t.xy, t.xy), 0.0));
    t.xy *= b.x;
    r = vec4(perturbNormal(graphNormal, graphWorld, a.xy, normalize(t)), 0);
    return r;
}
// From how the height changes towards the next pixels.
STEP(graphStep23) {
    vec4 r = vec4(0);
    vec3 dx = dFdx(graphWorld), dy = dFdy(graphWorld);
    vec3 r1 = cross(dy, graphNormal), r2 = cross(graphNormal, dx);
    float d = dot(dx, r1);
    vec3 slope = sign(d) * (dFdx(a.x) * r1 + dFdy(a.x) * r2);
    vec3 n = abs(d) * graphNormal - b.x * slope;
    r = vec4(dot(n, n) > 1e-24 ? normalize(n) : graphNormal, 0);
    return r;
}
STEP(graphStep24) {
    vec4 r = vec4(0);
    vec3 n = abs(b.xyz);
    r.xy = n.y > max(n.x, n.z) ? a.xz : (n.x > n.z ? vec2(b.x > 0 ? -a.z : a.z, -a.y) : vec2(b.z > 0 ? a.x : -a.x, -a.y));
    return r;
}
STEP(graphStep25) {
    vec4 r = vec4(0);
    float s = sin(b.x), k = cos(b.x);
    vec2 p = a.xy - 0.5;
    r.xy = vec2(p.x * k - p.y * s, p.x * s + p.y * k) + 0.5;
    return r;
}
STEP(graphStep26) { return vec4(graphPlace(a.xyz), 0); }
STEP(graphStep27) { return clamp(a, 0, 1); }

void graphOut(const uint op, const vec4 a) {
    switch (op) {
        case 28: graphResult.color = max(a.rgb, vec3(0)); break;
        case 29: graphResult.metallic = clamp(a.x, 0, 1); break;
        case 30: graphResult.roughness = a.x; break;
        case 31: graphResult.glow = max(a.rgb, vec3(0)); break;
        case 32: graphResult.alpha = clamp(a.x, 0, 1); break;
        case 33: graphResult.normal = dot(a.xyz, a.xyz) > 1e-12 ? normalize(a.xyz) : graphNormal; break;
        case 34: graphResult.shade = clamp(a.x, 0, 1); break;
    }
}

#ifdef LINKED
vec4 graphSeed(const uint i) { return graphSeeds[i]; }
vec4 graphNumber(const uint i) { return uintBitsToFloat(programs[graphNumbers + i]); }
uint graphPicture(const uint step_) { return programs[graphStart + step_].z; }
// What the linker writes anew. Until then it calls everything once, as what nobody calls is left out of the file.
void graphLinked() {
    const vec4 a = vec4(0);
    graphOut(28, graphStep0(a, a, a, 0) + graphStep1(a, a, a, 0) + graphStep2(a, a, a, 0) + graphStep3(a, a, a, 0) + graphStep4(a, a, a, 0) + graphStep5(a, a, a, 0) + graphStep6(a, a, a, 0) + graphStep7(a, a, a, 0) + graphStep8(a, a, a, 0) + graphStep9(a, a, a, 0) + graphStep10(a, a, a, 0) + graphStep11(a, a, a, 0) + graphStep12(a, a, a, 0) + graphStep13(a, a, a, 0) + graphStep14(a, a, a, 0) + graphStep15(a, a, a, 0) + graphStep16(a, a, a, 0) + graphStep17(a, a, a, 0) + graphStep18(a, a, a, 0) + graphStep19(a, a, a, 0) + graphStep20(a, a, a, 0) + graphStep21(a, a, a, 0) + graphStep22(a, a, a, 0) + graphStep23(a, a, a, 0) + graphStep24(a, a, a, 0) + graphStep25(a, a, a, 0) + graphStep26(a, a, a, 0) + graphStep27(a, a, a, 0) + graphSeed(0) + graphNumber(0) * float(graphPicture(0)));
}
#endif

void runGraph(uint start, Instance inst, vec3 world, vec3 normal, vec2 uv) {
    vec3 toEye = g.eye.xyz - world;
    float away = length(toEye);
    graphWorld = world;
    graphNormal = normal;
    graphInstance = inst;
    graphSeeds[0] = vec4(uv, 0, 0);
    graphSeeds[1] = vec4(world, 0);
    graphSeeds[2] = vec4(normal, 0);
    graphSeeds[3] = vec4(g.eye.w, float(inst.flags >> 16) / 65535.0, clamp(dot(normal, toEye) / max(away, 1e-4), 0, 1), away);
    uint count = programs[start].x;
    graphStart = start;
    graphNumbers = start + count + 1;
#ifdef LINKED
    graphLinked();
#else
    vec4 kept[16];
    for (int i = 0; i < 4; ++i) kept[i] = graphSeeds[i];
#define OPERAND(i) (i < 16 ? kept[i] : uintBitsToFloat(programs[graphNumbers + i - 16]))
    for (uint i = start + 1; i <= start + count; ++i) {
        uvec4 w = programs[i];
        uint op = w.x & 255u, ia = w.x >> 16 & 255u, ib = w.x >> 24, ic = w.y & 255u;
        vec4 a = OPERAND(ia);
        if (op >= 28) {
            graphOut(op, a);
            continue;
        }
        vec4 b = OPERAND(ib);
        vec4 c = OPERAND(ic);
        vec4 r = vec4(0);
        switch (op) {
            case 0: r = graphStep0(a, b, c, w.z); break;
            case 1: r = graphStep1(a, b, c, w.z); break;
            case 2: r = graphStep2(a, b, c, w.z); break;
            case 3: r = graphStep3(a, b, c, w.z); break;
            case 4: r = graphStep4(a, b, c, w.z); break;
            case 5: r = graphStep5(a, b, c, w.z); break;
            case 6: r = graphStep6(a, b, c, w.z); break;
            case 7: r = graphStep7(a, b, c, w.z); break;
            case 8: r = graphStep8(a, b, c, w.z); break;
            case 9: r = graphStep9(a, b, c, w.z); break;
            case 10: r = graphStep10(a, b, c, w.z); break;
            case 11: r = graphStep11(a, b, c, w.z); break;
            case 12: r = graphStep12(a, b, c, w.z); break;
            case 13: r = graphStep13(a, b, c, w.z); break;
            case 14: r = graphStep14(a, b, c, w.z); break;
            case 15: r = graphStep15(a, b, c, w.z); break;
            case 16: r = graphStep16(a, b, c, w.z); break;
            case 17: r = graphStep17(a, b, c, w.z); break;
            case 18: r = graphStep18(a, b, c, w.z); break;
            case 19: r = graphStep19(a, b, c, w.z); break;
            case 20: r = graphStep20(a, b, c, w.z); break;
            case 21: r = graphStep21(a, b, c, w.z); break;
            case 22: r = graphStep22(a, b, c, w.z); break;
            case 23: r = graphStep23(a, b, c, w.z); break;
            case 24: r = graphStep24(a, b, c, w.z); break;
            case 25: r = graphStep25(a, b, c, w.z); break;
            case 26: r = graphStep26(a, b, c, w.z); break;
            case 27: r = graphStep27(a, b, c, w.z); break;
        }
        kept[w.x >> 8 & 255u] = r;
    }
#endif
}
