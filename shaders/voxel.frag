#version 460
#extension GL_EXT_nonuniform_qualifier : require
#include "common.glsl"
#include "bounce.glsl"
// Marks the voxels a surface passes through. The scene is drawn along each axis, and every triangle is used in
// the direction it faces most.
layout(location = 0) in vec3 inWorld;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) flat in uint inInstance;
layout(set = 0, binding = 11) uniform sampler2D textures[];
layout(set = 0, binding = 17, std430) buffer Cells { int cells[]; };

void main() {
    vec3 a = abs(cross(dFdx(inWorld), dFdy(inWorld)));
    uint axis = a.x > max(a.y, a.z) ? 0 : (a.y > a.z ? 1 : 2);
    if (axis != pc.mode) discard;
    vec3 n = normalize(inNormal);  // Not gl_FrontFacing: the view along y is mirrored.
    float size = g.bounceGrid.w * BOUNCE_CELLS / VOXEL_CELLS;
    ivec3 c = ivec3(floor((inWorld - g.bounceGrid.xyz) / size - n * 0.3));
    if (any(lessThan(c, ivec3(0))) || any(greaterThanEqual(c, ivec3(VOXEL_CELLS)))) discard;
    Material m = materials[instances[inInstance].material];
    vec2 uv = inUv;
    if ((m.flags & 1u) != 0) {
        vec3 b = abs(n);
        uv = b.y > max(b.x, b.z) ? inWorld.xz : (b.x > b.z ? inWorld.zy : inWorld.xy);
    }
    vec3 albedo = m.baseColor.rgb * textureLod(textures[nonuniformEXT(m.albedoMap)], uv * m.params.w, 6).rgb * (1 - 0.5 * m.params.x);
    int at = c.x + VOXEL_CELLS * (c.y + VOXEL_CELLS * c.z);
    // Max instead of a plain write, so the result does not depend on the order triangles arrive in.
    atomicMax(cells[at], int(packUnorm4x8(vec4(clamp(albedo, 0, 1), 0)) | 1u << 24));
    // Glow adds up by covered area, a voxel face is 4x4 pixels here. A small spark must not shine like a wall.
    if (max(m.emissive.r, max(m.emissive.g, m.emissive.b)) > 0) {
        for (int i = 0; i < 3; ++i) atomicAdd(cells[VOXEL_CELLS * VOXEL_CELLS * VOXEL_CELLS * 8 + at * 3 + i], int(min(m.emissive[i], 1000) * 64));
    }
}
