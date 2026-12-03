#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene.glsl"

layout(location = 0) in vec3 v_direction;
layout(location = 0) out vec4 out_color;

void main() {
    vec3 d = normalize(v_direction);
    vec3 color = textureLod(skybox_map, d, 0.0).rgb * scene.environment.x;

    // Disk of the directional sun, so it is visible where its light comes from.
    // (HDR environments that contain their own sun usually run without one.)
    float cos_angle = dot(d, normalize(scene.sun_direction.xyz));
    float disk = smoothstep(cos(radians(0.55)), cos(radians(0.45)), cos_angle);
    color += scene.sun_color.rgb * disk * 50.0;

    out_color = vec4(tone_map_pbr_neutral(color * scene.camera_position.w), 1.0);
}
