#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene.glsl"
#include "probe_faces.glsl"

// Baking light probes (see probes.h): mesh.vert's work, seen from one face
// of a probe's cube instead of the camera.

layout(push_constant) uniform PushConstants {
    mat4 model;
    mat4 normal_matrix; // upper 3x3 transforms normals; [3][3] = sign of det(model)
} pc;

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec4 in_color;
layout(location = 4) in vec4 in_tangent;

layout(location = 0) out vec3 v_world_position;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out vec2 v_uv;
layout(location = 3) out vec4 v_color;
layout(location = 4) out vec4 v_tangent;
// The instance number: (probe * 6 + face) * 2, plus 1 for one-sided
// surfaces. Each draw is a single instance, numbered with firstInstance, so
// it costs nothing and needs no buffer.
layout(location = 5) flat out uint v_probe_face;

void main() {
    vec4 world = pc.model * vec4(in_position, 1.0);
    v_world_position = world.xyz;
    v_normal = mat3(pc.normal_matrix) * in_normal;
    v_tangent = vec4(mat3(pc.model) * in_tangent.xyz, in_tangent.w * pc.normal_matrix[3][3]);
    v_uv = in_uv;
    v_color = in_color;
    v_probe_face = uint(gl_InstanceIndex);
    gl_Position = faces.view_proj[gl_InstanceIndex >> 1] * world;
}
