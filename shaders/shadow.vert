#version 450

// Shadow map pass: positions only (plus UVs for alpha-masked materials),
// transformed straight into one cascade's light space.

layout(push_constant) uniform Push {
    mat4 light_mvp; // cascade view-projection * model
} pc;

layout(location = 0) in vec3 in_position;
layout(location = 2) in vec2 in_uv;

layout(location = 0) out vec2 v_uv;

void main() {
    v_uv = in_uv;
    gl_Position = pc.light_mvp * vec4(in_position, 1.0);
}
