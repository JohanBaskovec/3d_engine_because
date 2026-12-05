// The body of particle.frag and particle_oit.frag (GPU particles, see
// particles.h): a soft disc, faded near the surfaces behind it. The second
// defines OIT and writes into weighted blended OIT's targets; the first
// blends over the picture.

#include "scene.glsl"

layout(set = 1, binding = 0) uniform sampler2D depth_buffer; // the prepass's (read only)

layout(location = 0) in vec2 v_corner;
layout(location = 1) in vec4 v_color;
layout(location = 2) flat in vec2 v_noise;
layout(location = 3) in float v_softness;

#ifdef OIT
#include "oit.glsl"
#else
layout(location = 0) out vec4 out_color; // blended "over" the picture
#endif

// Value noise: random numbers at the corners of a grid (an integer hash),
// blended smoothly in between. Two sizes of it make a cheap puff of smoke.
float lattice(ivec2 q) {
    uint h = uint(q.x) * 0x8DA6B343u ^ uint(q.y) * 0xD8163841u;
    h = (h ^ (h >> 15u)) * 0x2C1B3C6Du;
    h ^= h >> 12u;
    return float(h & 0xFFFFu) * (1.0 / 65535.0);
}
float value_noise(vec2 p) {
    vec2 cell = floor(p);
    vec2 f = p - cell;
    f = f * f * (3.0 - 2.0 * f); // smooth, so the grid doesn't show
    ivec2 q = ivec2(cell);
    float a = mix(lattice(q), lattice(q + ivec2(1, 0)), f.x);
    float b = mix(lattice(q + ivec2(0, 1)), lattice(q + ivec2(1, 1)), f.x);
    return mix(a, b, f.y);
}

void main() {
    float r2 = dot(v_corner, v_corner);
    if (r2 >= 1.0) discard;
    float shape = (1.0 - r2) * (1.0 - r2); // densest in the middle, nothing at the rim
    if (v_noise.x > 0.0) {
        // Each puff a different part of the noise (its random number).
        vec2 p = v_corner * 2.0 + v_noise.y * 61.0;
        float n = 0.65 * value_noise(p) + 0.35 * value_noise(p * 2.3 + 17.0);
        shape *= clamp(n * 1.6 - 0.15, 0.0, 1.0);
    }

    // Soft particles: fade out over v_softness in front of the surface
    // behind, instead of a hard line where the sprite cuts into it. Both are
    // distances from the camera plane: the surface's from the depth buffer
    // (undoing the projection, see view_position_from_depth), the
    // fragment's is 1 / w.
    float depth = texelFetch(depth_buffer, ivec2(gl_FragCoord.xy), 0).r;
    float surface_distance = scene.proj[3][2] / (depth + scene.proj[2][2]);
    float fade = clamp((surface_distance - 1.0 / gl_FragCoord.w) / v_softness, 0.0, 1.0);

    float alpha = v_color.a * shape * fade;
    if (alpha < 1.0 / 512.0) discard;
#ifdef OIT
    write_oit(v_color.rgb, alpha);
#else
    out_color = vec4(v_color.rgb, alpha);
#endif
}
