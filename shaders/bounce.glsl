// Light probes around the camera. Each color holds the average light arriving at the probe (w) and the average
// of light times direction (xyz). The three colors are stacked along z.
#define VOXEL_CELLS 64

// Light falling on a surface facing n, divided by pi. Exact for even light and for light that fills one half.
float probeLight(vec4 p, vec3 n) { return max(p.w + 2 * dot(p.xyz, n), 0); }

struct Probe { vec4 red, green, blue; };

Probe fetchProbe(sampler3D volume, vec3 corner, vec3 world) {
    vec3 p = (world - corner) / (g.bounceGrid.w * BOUNCE_CELLS);
    float z = clamp(p.z * BOUNCE_CELLS, 0.5, BOUNCE_CELLS - 0.5) / (3.0 * BOUNCE_CELLS);
    return Probe(textureLod(volume, vec3(p.xy, z), 0), textureLod(volume, vec3(p.xy, z + 1.0 / 3), 0), textureLod(volume, vec3(p.xy, z + 2.0 / 3), 0));
}
vec3 probeLight(Probe p, vec3 n) { return vec3(probeLight(p.red, n), probeLight(p.green, n), probeLight(p.blue, n)); }

// The sky as the probes see it. Matches skyLight() exactly when nothing is in the way.
vec3 skyLight(vec3 n) {
    vec3 up = mix(g.skyHorizon.rgb, g.skyTop.rgb, 0.45);
    return mix(g.ground.rgb * 0.6, up, n.y * 0.5 + 0.5) * g.skyTop.w * g.skyHorizon.w;
}
