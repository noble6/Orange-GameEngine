// Whether there is a hole. Averages of smaller mips lose alpha, and leaves would vanish with distance without the
// correction.
bool isHole(Material m, vec2 uv, float bias) {
    if (m.grassColor.w <= 0) return false;
    uv *= m.params.w;
    float level = max(textureQueryLod(textures[nonuniformEXT(m.albedoMap)], uv).y + bias, 0);
    float a = m.baseColor.a * texture(textures[nonuniformEXT(m.albedoMap)], uv, bias).a;
    return a * (1 + level * 0.2) < m.grassColor.w;
}
