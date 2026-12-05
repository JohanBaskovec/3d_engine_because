#version 450
#extension GL_GOOGLE_include_directive : require

// Depth prepass: lays down the depth of every opaque surface, so the
// lighting pass shades each pixel once, and writes view-space normals for
// screen-space ambient occlusion (ssao.comp). Uses mesh.vert.

#include "scene.glsl"
#include "surface.glsl"

layout(location = 0) out vec4 out_normal; // view space, packed into 0..1

void main() {
    // Same alpha test as mesh.frag, so both passes agree on what's there.
    float alpha = texture(base_color_texture, material_uv(SLOT_BASE_COLOR, v_uv)).a * material.base_color_factor.a * v_color.a;
    if (alpha < material.alpha_cutoff) discard;

    // The geometric normal: ambient occlusion comes from the shape of the
    // geometry. (Normal-map detail would push samples below the surface.)
    vec3 n = normalize(v_normal) * (gl_FrontFacing ? 1.0 : -1.0);
    out_normal = vec4(normalize(mat3(scene.view) * n) * 0.5 + 0.5, 1.0);
}
