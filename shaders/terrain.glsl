// Terrain materials blend four others by a weight map. baseColor.xyzw maps world x and z into it, params holds
// the material of each layer. Expects textures[] to be declared.
vec4 terrainWeights(Material m, vec3 world) {
    vec2 at = clamp((world.xz - m.baseColor.xy) * m.baseColor.zw, 0, 1);
    return textureLod(textures[nonuniformEXT(m.albedoMap)], at, 0);
}

// The mip with 16 texels across. Counted from the smallest, as the largest may not be loaded.
float averageLevel(uint map) { return max(float(textureQueryLevels(textures[nonuniformEXT(map)])) - 5, 0); }

// The average color of a surface around a point, without detail. For light that bounces.
vec3 flatAlbedo(Material m, vec3 world, vec3 n, vec2 uv, float metalLoss) {
    vec3 a = abs(n);
    vec2 projected = a.y > max(a.x, a.z) ? world.xz : (a.x > a.z ? world.zy : world.xy);
    if ((m.flags & 2u) == 0) {
        if ((m.flags & 1u) != 0) uv = projected;
        return m.baseColor.rgb * textureLod(textures[nonuniformEXT(m.albedoMap)], uv * m.params.w, averageLevel(m.albedoMap)).rgb * (1 - metalLoss * m.params.x);
    }
    vec4 w = terrainWeights(m, world);
    vec3 sum = vec3(0);
    for (int i = 0; i < 4; ++i) {
        if (w[i] < 0.02) continue;
        Material l = materials[uint(m.params[i])];
        sum += w[i] * l.baseColor.rgb * textureLod(textures[nonuniformEXT(l.albedoMap)], projected * l.params.w, averageLevel(l.albedoMap)).rgb * (1 - metalLoss * l.params.x);
    }
    return sum;
}
