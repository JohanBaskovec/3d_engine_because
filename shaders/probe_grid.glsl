// Shading with the light probe grid (see probes.h): included by mesh.glsl,
// prepass_extra.frag, particles.comp and probe_sh.comp. Needs scene.glsl.

// Below the irradiance texels, the grid image keeps what each probe can see
// (probes.h): per probe a block of PROBE_VIS_BLOCK x PROBE_VIS_BLOCK texels,
// PROBE_VIS_PER_ROW blocks to a row, starting at row PROBE_VIS_TOP. A
// block's PROBE_VIS_SIZE x PROBE_VIS_SIZE inside holds, per direction, the
// mean distance to the nearest surface and its square; around it, a border
// of copies lets bilinear filtering wrap across the octahedron's edges.
const int PROBE_VIS_SIZE = 16;    // probes.h
const int PROBE_VIS_BLOCK = 18;
const int PROBE_VIS_PER_ROW = 16;
const int PROBE_VIS_TOP = 256;    // PROBE_GRID_MAX * PROBE_GRID_MAX

// Directions are laid out on a square by the octahedral mapping: fold the
// sphere onto an octahedron (|x| + |y| + |z| = 1), unfold its lower half
// outward over the corners. Both ends of every edge of the square meet on
// the sphere, which is what the border copies rely on. -1..1 both ways.
vec2 octahedral_encode(vec3 d) {
    d /= abs(d.x) + abs(d.y) + abs(d.z);
    vec2 p = d.xy;
    if (d.z < 0.0) p = (1.0 - abs(p.yx)) * vec2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
    return p;
}

vec3 octahedral_decode(vec2 p) {
    vec3 d = vec3(p, 1.0 - abs(p.x) - abs(p.y));
    if (d.z < 0.0) d.xy = (1.0 - abs(d.yx)) * vec2(d.x >= 0.0 ? 1.0 : -1.0, d.y >= 0.0 ? 1.0 : -1.0);
    return normalize(d);
}

// The unit distances are measured in: the grid's largest spacing.
float probe_distance_unit() {
    return max(scene.probe_cell.x, max(scene.probe_cell.y, scene.probe_cell.z));
}

// The first texel of probe `index`'s visibility block (its border).
ivec2 probe_vis_block(int index) {
    return ivec2(0, PROBE_VIS_TOP) + ivec2(index % PROBE_VIS_PER_ROW, index / PROBE_VIS_PER_ROW) * PROBE_VIS_BLOCK;
}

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
//   it is left out;
// - by whether it can see the point: one on the far side of a wall, too
//   close to the wall for the facing weight to catch it, would let its light
//   leak through ("visibility", as in DDGI: Majercik et al., 2019).
//
// Visibility works like variance shadow maps. Looking from the probe towards
// the point, the bake kept the mean distance m1 to the nearest surface in
// that direction and the mean of its square m2, averaged over the texel's
// small cone. A point closer than m1 is in view. A point further away is
// probably behind something: Chebyshev's inequality bounds the chance that
// the distance there is still beyond the point by
//
//   variance / (variance + (r - m1)^2),   variance = m2 - m1^2,
//
// which is 1 at the surface and falls off behind it: steeply where the probe
// saw one flat wall (small variance), gently at the silhouette of a column,
// where its cone saw both near and far. Cubing it darkens the falloff.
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

        // Visibility, measured from the probe to the shifted point p: shifting
        // it off the surface keeps a probe from being hidden by the very
        // surface being shaded (which lies right at the distance it saw).
        vec3 from_probe = p - (scene.probe_origin.xyz + vec3(c) * cell);
        float len = length(from_probe);
        float reach = len / probe_distance_unit();
        ivec2 block = probe_vis_block(c.x + dims.x * (c.y + dims.y * c.z));
        vec2 oct = octahedral_encode(len > 1e-6 ? from_probe / len : vec3(0.0, 0.0, 1.0)) * 0.5 + 0.5;
        // Bilinear between the texels around the direction: inside the
        // block, the border wraps it across the octahedron's edges.
        vec2 uv = (vec2(block) + 1.0 + oct * float(PROBE_VIS_SIZE)) / vec2(textureSize(probe_grid, 0));
        vec2 moments = textureLod(probe_grid, uv, 0.0).xy;
        if (reach > moments.x) {
            // A floor on the variance: the 16-bit moments are coarse, and a
            // perfectly flat wall would otherwise cut off like a knife.
            float variance = abs(moments.y - moments.x * moments.x) + 0.002;
            float behind = reach - moments.x;
            float visible = variance / (variance + behind * behind);
            w *= max(visible * visible * visible, 1e-3); // never quite 0
        }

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
