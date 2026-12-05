#version 450
#extension GL_GOOGLE_include_directive : require

// Shadow map pass for alpha-masked materials (leaves, fences...): discard
// the cut-out parts so they don't cast shadows. Opaque materials skip the
// fragment shader entirely.

#include "material.glsl"

layout(location = 0) in vec2 v_uv;

void main() {
    float alpha = texture(base_color_texture, material_uv(SLOT_BASE_COLOR, v_uv)).a * material.base_color_factor.a;
    if (alpha < material.alpha_cutoff) discard;
}
