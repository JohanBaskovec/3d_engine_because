// Shading with the light probe grid (see probes.h): included by mesh.glsl
// and particles.comp. Needs scene.glsl.

// Light arriving at `world_pos` on a surface facing `n`, from the probe grid
// (see probes.h): the same quantity as the irradiance map holds, the
// cosine-weighted average of the light from every direction. `ng` is the
// geometric normal.
//
// Each probe stores four texels in probe_grid: (a, validity), then per colour
// channel a vector b, so that a surface facing n gets a + dot(b, n) (see
// probe_sh.comp). The eight probes around the point are blended, weighted
// by how close each is (as hardware trilinear filtering would), and also:
// - by whether the probe is in front of the surface: one behind it, maybe
//   on the far side of a wall, saw different light;
// - by its validity: a probe inside a wall or a column saw its inside, so
//   it is left out.
vec3 probe_irradiance(vec3 world_pos, vec3 n, vec3 ng) {
    vec3 cell = scene.probe_cell.xyz;
    ivec3 dims = ivec3(scene.probe_dims.xyz);
    int rows = int(scene.probe_dims.w);
    // Looked up a little off the surface, on its side: points on a floor
    // then blend the probes above it more than those level with it.
    vec3 p = world_pos + ng * (0.25 * min(cell.x, min(cell.y, cell.z)));
    vec3 g = (p - scene.probe_origin.xyz) / cell;
    ivec3 base = clamp(ivec3(floor(g)), ivec3(0), dims - 2);
    vec3 f = clamp(g - vec3(base), 0.0, 1.0);
    vec3 sum = vec3(0.0), sum_any = vec3(0.0);
    float total = 0.0, total_any = 0.0;
    for (int i = 0; i < 8; ++i) {
        ivec3 corner = ivec3(i & 1, (i >> 1) & 1, i >> 2);
        ivec3 c = base + corner;
        vec3 t = mix(1.0 - f, f, vec3(corner));
        float w = t.x * t.y * t.z;
        vec3 to_probe = scene.probe_origin.xyz + vec3(c) * cell - world_pos;
        float facing = 0.5 * (dot(to_probe, ng) * inversesqrt(max(dot(to_probe, to_probe), 1e-8)) + 1.0);
        w *= facing * facing + 0.05; // never quite 0: some probe must count

        ivec2 texel = ivec2(c.x * 4, c.y + c.z * rows);
        vec4 a = texelFetch(probe_grid, texel, 0);
        vec3 r = texelFetch(probe_grid, texel + ivec2(1, 0), 0).xyz;
        vec3 gr = texelFetch(probe_grid, texel + ivec2(2, 0), 0).xyz;
        vec3 b = texelFetch(probe_grid, texel + ivec2(3, 0), 0).xyz;
        // First-order harmonics can dip below zero opposite a bright spot.
        vec3 e = max(a.rgb + vec3(dot(r, n), dot(gr, n), dot(b, n)), 0.0);
        sum += e * (w * a.a);
        total += w * a.a;
        sum_any += e * w;
        total_any += w;
    }
    // If every probe around is inside something, they're all there is.
    return total > 1e-4 ? sum / total : sum_any / total_any;
}
