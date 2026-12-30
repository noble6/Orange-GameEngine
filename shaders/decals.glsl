// Pictures laid over surfaces. They change the surface before it is lit, so light and shadow treat them as part of
// it. Every part of the view knows which ones reach it, in the same grid as the lamps.
void applyDecals(inout Surface s, vec3 world, vec3 geometric, vec2 frag) {
    float bias = exp2(g.jitter.z);
    vec3 dx = dFdx(world) * bias, dy = dFdy(world) * bias;
    vec3 n = normalize(geometric);
    uint at = decalCell(clusterIndex(frag, -(g.view * vec4(world, 1)).z));
    uint count = clusters[at];
    for (uint i = 0; i < count; ++i) {
        Decal d = decals[clusters[at + 1 + i]];
        vec3 p = vec3(dot(d.row0, vec4(world, 1)), dot(d.row1, vec4(world, 1)), dot(d.row2, vec4(world, 1)));
        if (any(greaterThan(abs(p), vec3(0.5)))) continue;
        float facing = smoothstep(d.params.y, d.params.y + 0.15, dot(n, d.normal.xyz));
        float a = d.params.x * facing * clamp((0.5 - abs(p.y)) * 8, 0, 1);
        if (a <= 0) continue;
        Material m = materials[d.material];
        float k = m.params.w;
        vec2 uv = (p.xz + 0.5) * k;
        vec2 ux = vec2(dot(d.row0.xyz, dx), dot(d.row2.xyz, dx)) * k, uy = vec2(dot(d.row0.xyz, dy), dot(d.row2.xyz, dy)) * k;
        vec4 base = m.baseColor * textureGrad(textures[nonuniformEXT(m.albedoMap)], uv, ux, uy);
        a *= base.a;
        if (a < 0.004) continue;
        vec3 orm = m.ormMap != 0 ? textureGrad(textures[nonuniformEXT(m.ormMap)], uv, ux, uy).rgb : vec3(1);
        s.albedo = mix(s.albedo, base.rgb, a);
        s.roughness = mix(s.roughness, clamp(m.params.y * orm.g, 0.045, 1), a);
        s.metallic = mix(s.metallic, m.params.x * orm.b, a);
        s.occlusion *= mix(1, orm.r, a);
        s.emissive = mix(s.emissive, m.emissive.rgb, a);
        if (m.normalMap != 1) {
            vec2 t = textureGrad(textures[nonuniformEXT(m.normalMap)], uv, ux, uy).xy * 2 - 1;
            t *= m.params.z * a;
            s.normal = normalize(s.normal + normalize(d.row0.xyz) * t.x - normalize(d.row2.xyz) * t.y);
        }
    }
}
