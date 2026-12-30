// The air between the eye and everything else, from the volume that air.comp fills. Fog without shadows and lamps
// follows from a formula, which is also what lies beyond the volume.
layout(set = 1, binding = 7) uniform sampler3D airMap;

#define AIR_NEAR 0.4

float airSlice(float z) { return log(max(z, AIR_NEAR) / AIR_NEAR) / log(g.fogParams.y / AIR_NEAR); }
float airDepth(float slice) { return AIR_NEAR * pow(g.fogParams.y / AIR_NEAR, slice); }

vec3 throughAir(vec3 color, vec3 world, vec2 uv) {
    if (g.fogColor.w <= 0) return color;
    if (g.fogParams.y <= 0) return applyFog(color, g.eye.xyz, world);
    float z = -(g.view * vec4(world, 1)).z;
    if (z > g.fogParams.y) color = applyFog(color, mix(g.eye.xyz, world, g.fogParams.y / z), world);
    vec4 air = textureLod(airMap, vec3(uv, airSlice(min(z, g.fogParams.y)) - 0.5 / 64), 0);
    air = mix(vec4(0, 0, 0, 1), air, clamp(z / AIR_NEAR, 0, 1));
    return color * air.a + air.rgb;
}
