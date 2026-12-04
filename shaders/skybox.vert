#version 450
#extension GL_GOOGLE_include_directive : require
#include "scene.glsl"

// Draws the environment behind everything with one triangle that covers the
// whole screen; each pixel looks up the direction its view ray points in.

layout(location = 0) out vec3 v_direction;

void main() {
    // Vertices (-1,-1), (3,-1), (-1,3): a triangle that covers the screen.
    vec2 pos = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2) * 2.0 - 1.0;
    gl_Position = vec4(pos, 0.0, 1.0);
    // Undo the projection to get the view-space ray (the camera looks down -Z),
    // then rotate it into world space with the inverse (= transpose) of the
    // view rotation.
    vec2 ndc = image_to_camera_ndc(pos);
    vec3 view_ray = vec3(ndc.x / scene.proj[0][0], ndc.y / scene.proj[1][1], -1.0);
    v_direction = transpose(mat3(scene.view)) * view_ray;
}
