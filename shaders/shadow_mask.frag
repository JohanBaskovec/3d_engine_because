#version 450

// Shadow map pass for alpha-masked materials (leaves, fences...): discard
// the cut-out parts so they don't cast shadows. Opaque materials skip the
// fragment shader entirely.

layout(set = 1, binding = 0) uniform sampler2D base_color_texture;
layout(set = 1, binding = 5) uniform MaterialData {
    vec4 base_color_factor;
    vec4 emissive_factor;
    vec4 pbr;
    float alpha_cutoff;
    uint flags;
} material;

layout(location = 0) in vec2 v_uv;

void main() {
    float alpha = texture(base_color_texture, v_uv).a * material.base_color_factor.a;
    if (alpha < material.alpha_cutoff) discard;
}
