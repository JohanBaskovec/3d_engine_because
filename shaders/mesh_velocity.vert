#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene.glsl"

// mesh.vert for the prepass with TAA or SSR on: the same outputs, plus where the
// vertex is on the image this frame and where it was last frame, for motion
// vectors (prepass_extra.frag).

layout(push_constant) uniform PushConstants {
    mat4 model;    // this frame's: the vertices' space -> world
    mat4 previous; // last frame's model -> its view_proj, with this frame's jitter
} pc;

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec4 in_color;
layout(location = 4) in vec4 in_tangent;
// Last frame's position of this vertex: a skinned mesh's posed vertices of
// last frame, or the same vertices again (only the matrices moved).
layout(location = 5) in vec3 in_previous_position;

layout(location = 0) out vec3 v_world_position;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out vec2 v_uv;
layout(location = 3) out vec4 v_color;
layout(location = 4) out vec4 v_tangent;
layout(location = 5) out vec4 v_clip;
layout(location = 6) out vec4 v_previous_clip;

// Exactly mesh.vert's depth: the lighting pass tests against it with LESS_OR_EQUAL.
invariant gl_Position;

void main() {
    vec4 world = pc.model * vec4(in_position, 1.0);
    v_world_position = world.xyz;
    // There is no room left in the push constants (128 bytes are all a
    // device has to offer) for mesh.vert's normal matrix: build it here. Its
    // rows are the cofactors of the model matrix's rows (see
    // mat4_normal_matrix); dividing by the determinant only scales, except
    // for its sign, which keeps the normal outside a mirrored model.
    mat3 m = mat3(pc.model);
    vec3 r0 = vec3(m[0][0], m[1][0], m[2][0]);
    vec3 r1 = vec3(m[0][1], m[1][1], m[2][1]);
    vec3 r2 = vec3(m[0][2], m[1][2], m[2][2]);
    vec3 c0 = cross(r1, r2), c1 = cross(r2, r0), c2 = cross(r0, r1);
    float handedness = dot(r0, c0) < 0.0 ? -1.0 : 1.0;
    v_normal = vec3(dot(c0, in_normal), dot(c1, in_normal), dot(c2, in_normal)) * handedness;
    v_tangent = vec4(m * in_tangent.xyz, in_tangent.w * handedness);
    v_uv = in_uv;
    v_color = in_color;
    gl_Position = scene.view_proj * world;
    v_clip = gl_Position;
    v_previous_clip = pc.previous * vec4(in_previous_position, 1.0);
}
