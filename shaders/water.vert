#version 460
#include "common.glsl"
#include "water.glsl"
// Rings around the camera, further apart with distance, so detail follows what can be seen. Drawn from the outside
// in: a wave covers the ones behind it without writing depth.
layout(location = 0) out vec3 outWorld;
layout(location = 1) out vec2 outStart;
layout(location = 2) out float outCrest;

void main() {
    Water w = waters[pc.mode];
    int quad = gl_VertexIndex / 6, corner = gl_VertexIndex % 6;
    int ring = WATER_RINGS - 1 - quad / WATER_SIDES, side = quad % WATER_SIDES;
    const ivec2 at[6] = ivec2[](ivec2(0, 0), ivec2(0, 1), ivec2(1, 0), ivec2(1, 0), ivec2(0, 1), ivec2(1, 1));
    ring += at[corner].x;
    float turn = 6.2831853 * float((side + at[corner].y) % WATER_SIDES) / float(WATER_SIDES);
    // r = first * (growth ^ ring - 1), reaching the full radius at the last ring.
    float grow = log(w.reach.x / w.reach.y + 1) / float(WATER_RINGS);
    float r = w.reach.y * (exp(grow * float(ring)) - 1);
    float gap = max(r * 6.2831853 / float(WATER_SIDES), (r + w.reach.y) * grow);
    vec2 p = g.eye.xz + vec2(cos(turn), sin(turn)) * r;
    vec3 world = vec3(p.x, w.shape.x, p.y);
    float squeeze = 0;
    for (int i = 0; i < WAVES; ++i) {
        vec4 o = w.waves[i];
        float k = length(o.xy);
        float seen = smoothstep(2.0, 4.0, 6.2831853 / k / gap);  // Too short for the grid out here.
        if (seen <= 0) continue;
        float a = dot(o.xy, p) - o.w;
        world.y += sin(a) * o.z * seen;
        world.xz += o.xy / k * cos(a) * o.z * w.shape.y * seen;
        squeeze += sin(a) * o.z * k * w.shape.y * seen;
    }
    outWorld = world;
    outStart = p;
    outCrest = squeeze;
    gl_Position = g.viewProj * vec4(world, 1);
}
