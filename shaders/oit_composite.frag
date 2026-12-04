#version 450

// Weighted blended OIT's composite (see oit.h), drawn over the opaque
// picture with "over" blending: out.rgb * out.a + behind * (1 - out.a).

layout(set = 0, binding = 0) uniform sampler2D oit_accum;  // rgb: sum of colour * alpha * weight; a: revealage
layout(set = 0, binding = 1) uniform sampler2D oit_weight; // sum of alpha * weight

layout(location = 0) out vec4 out_color;

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec4 accum = texelFetch(oit_accum, p, 0);
    float reveal = accum.a; // how much of what's behind still shows
    if (reveal >= 1.0) discard; // nothing transparent here
    // The layers' weighted average colour, still squeezed into 0..1...
    vec3 color = accum.rgb / max(texelFetch(oit_weight, p, 0).r, 1e-5);
    // ...unsqueezed: c / (1 + max(c)) undone (see write_oit in mesh.glsl).
    color /= max(1.0 - max(color.r, max(color.g, color.b)), 1e-4);
    out_color = vec4(color, 1.0 - reveal);
}
