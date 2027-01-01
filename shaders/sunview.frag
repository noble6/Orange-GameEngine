#version 460
#extension GL_EXT_nonuniform_qualifier : require
#include "common.glsl"
// What the sun sees, packed into one target: diffuse color, normal and depth. bounce.comp turns it into light.
layout(location = 0) in vec3 inWorld;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) flat in uint inInstance;
layout(location = 0) out uvec4 outPacked;
layout(set = 0, binding = 11) uniform sampler2D textures[];
#include "terrain.glsl"
#include "cut.glsl"
void main() {
    Material m = materials[instances[inInstance].material];
#ifdef CUT
    if (isHole(m, inUv, 0)) discard;
#endif
    vec3 n = normalize(gl_FrontFacing ? inNormal : -inNormal);
    // One light sample covers a large area, so use a small mip.
    vec3 albedo = flatAlbedo(m, inWorld, n, inUv, 1);
    outPacked = uvec4(packUnorm4x8(vec4(clamp(albedo, 0, 1), 1)), packSnorm2x16(n.xy), packSnorm2x16(vec2(n.z, 0)), floatBitsToUint(gl_FragCoord.z));
}
