#version 450

// Per-frame data, shared by every draw (set 0, binding 0). See mesh.frag.
layout(set = 0, binding = 0) uniform SceneData {
    mat4 view;
    mat4 proj;
    mat4 view_proj;
    vec4 camera_position;
    vec4 sun_direction;
    vec4 sun_color;
    vec4 sky_color;
    vec4 ground_color;
} scene;

// Per-draw data.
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

void main() {
    vec4 world = pc.model * vec4(in_position, 1.0);
    v_world_position = world.xyz;
    v_normal = mat3(pc.normal_matrix) * in_normal;
    // Tangents lie in the surface, so they transform like positions (not like
    // normals). A mirroring transform flips the bitangent's handedness.
    v_tangent = vec4(mat3(pc.model) * in_tangent.xyz, in_tangent.w * pc.normal_matrix[3][3]);
    v_uv = in_uv;
    v_color = in_color;
    gl_Position = scene.view_proj * world;
}
