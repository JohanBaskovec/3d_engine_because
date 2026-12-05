// Writing into weighted blended OIT's targets (see oit.h): included by the
// fragment shaders that draw transparent things into them (mesh_oit.frag,
// particle_oit.frag). Needs scene.glsl.

// Both targets add up their colour channels and multiply their alpha by
// 1 - the alpha written (see oit.h).
layout(location = 0) out vec4 out_accum;   // rgb: colour * alpha * weight; a: alpha (revealage *= 1 - alpha)
layout(location = 1) out float out_weight; // alpha * weight

// Adds this fragment to the OIT targets (see oit.h).
void write_oit(vec3 color, float alpha) {
    // The weight favours fragments near the camera, which are more likely to
    // be in front (McGuire and Bavoil's equation 9). Distance is measured in
    // units of how far the scene reaches from the camera (scene.oit.x is one
    // over that), so it works at any scale: up to 3000 close by, down to 0.01
    // at the far end.
    float z = (1.0 / gl_FragCoord.w) * scene.oit.x; // 1 / w is the view depth
    float z2 = z * z;
    float weight = alpha * clamp(0.03 / (1e-5 + z2 * z2), 1e-2, 3e3);
    // Squeeze HDR colour into 0..1 before summing, so a bright surface times a
    // large weight can't overflow the 16-bit floats (65504); the composite
    // undoes it. For a single layer this is exact; for several it leans a
    // little towards the darker ones.
    color /= 1.0 + max(color.r, max(color.g, color.b));
    out_accum = vec4(color * alpha * weight, alpha);
    out_weight = alpha * weight;
}
