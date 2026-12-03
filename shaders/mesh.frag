#version 450

layout(set = 0, binding = 0) uniform SceneData {
    mat4 view;
    mat4 proj;
    mat4 view_proj;
    vec4 camera_position;
    vec4 light_direction;
    vec4 light_color;
    vec4 ambient_color;
} scene;

layout(location = 0) in vec3 v_world_position;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec3 v_color;

layout(location = 0) out vec4 out_color;

// Blinn-Phong shading with a single directional light.
void main() {
    vec3 n = normalize(v_normal);
    vec3 l = normalize(scene.light_direction.xyz);
    vec3 v = normalize(scene.camera_position.xyz - v_world_position);
    vec3 h = normalize(l + v);

    vec3 light = scene.light_color.rgb * scene.light_color.w;
    float diffuse = max(dot(n, l), 0.0);
    float specular = diffuse > 0.0 ? pow(max(dot(n, h), 0.0), 64.0) : 0.0;

    vec3 color = v_color * (scene.ambient_color.rgb + diffuse * light) + 0.4 * specular * light;
    out_color = vec4(color, 1.0);
}
