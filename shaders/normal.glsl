#ifndef NORMAL_GLSL
#define NORMAL_GLSL
// Tilts a normal by one from a normal map, without tangents in the mesh.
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
#endif
