#version 450
#extension GL_GOOGLE_include_directive : require

// The depth prepass with TAA on: depth and normals (see prepass.glsl), plus
// each pixel's motion since the last frame, for the resolve (taa.comp). Uses
// mesh_velocity.vert.

#include "prepass.glsl"

layout(location = 5) in vec4 v_clip;          // this frame's clip-space position (jittered)
layout(location = 6) in vec4 v_previous_clip; // last frame's, with this frame's jitter

layout(location = 1) out vec2 out_velocity; // image uv now minus image uv last frame

void main() {
    write_prepass();
    // Both positions carry the same jitter, which cancels out: what's left
    // is how the surface moved on the image. Divided by w here, per pixel:
    // interpolating clip-space positions and then dividing is exact, where
    // interpolating the divided ones wouldn't be. Something that was behind
    // the camera last frame has no sensible place there: it gets none.
    vec2 now = v_clip.xy / v_clip.w;
    vec2 velocity = vec2(0.0);
    if (v_previous_clip.w > 1e-5) velocity = (now - v_previous_clip.xy / v_previous_clip.w) * 0.5;
    out_velocity = velocity;
}
