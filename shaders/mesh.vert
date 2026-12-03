#version 450

// Per-frame data, shared by every draw (set 0, binding 0).
layout(set = 0, binding = 0) uniform SceneData {
    mat4 view;
    mat4 proj;
    mat4 view_proj;
    vec4 camera_position; // xyz
    vec4 light_direction; // xyz: direction *towards* the light, world space
    vec4 light_color;     // rgb, w = intensity
    vec4 ambient_color;   // rgb
} scene;

// Per-draw data.
layout(push_constant) uniform PushConstants {
    mat4 model;
    mat4 normal_matrix;
} pc;

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec3 in_normal;
layout(location = 2) in vec2 in_uv;
layout(location = 3) in vec4 in_color;

layout(location = 0) out vec3 v_world_position;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out vec2 v_uv;
layout(location = 3) out vec4 v_color;

void main() {
    vec4 world = pc.model * vec4(in_position, 1.0);
    v_world_position = world.xyz;
    v_normal = mat3(pc.normal_matrix) * in_normal;
    v_uv = in_uv;
    v_color = in_color;
    gl_Position = scene.view_proj * world;
}
