#version 450

// Text and its background for the stats overlay (see overlay.c), positioned
// in pixels on the screen as the user holds it, origin at the top left.

layout(location = 0) in vec2 in_position;
layout(location = 1) in vec4 in_color;

layout(push_constant) uniform Push {
    vec2 to_ndc;   // 2 / screen size
    vec2 rotation; // cos, sin of the pre-rotation drawn into the image
} pc;

layout(location = 0) out vec4 v_color;

void main() {
    // Pixels to -1..1. Vulkan's y already points down, like the pixels'.
    vec2 ndc = in_position * pc.to_ndc - 1.0;
    // Turned like the rest of the picture (camera_to_image_ndc in scene.glsl),
    // so the text reads upright on a phone held sideways.
    vec2 cs = pc.rotation;
    gl_Position = vec4(cs.x * ndc.x - cs.y * ndc.y, cs.y * ndc.x + cs.x * ndc.y, 0.0, 1.0);
    v_color = in_color;
}
