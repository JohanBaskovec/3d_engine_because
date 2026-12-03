#version 450

// Final pass: maps the linear HDR image to displayable colours. The
// swapchain is sRGB, so the hardware applies the sRGB curve on write.

layout(set = 0, binding = 0) uniform sampler2D hdr_image;
layout(set = 0, binding = 1) uniform sampler2D ao_image;
layout(push_constant) uniform Push {
    float exposure;
    uint view; // 0 = normal, 1 = show ambient occlusion
} pc;

layout(location = 0) out vec4 out_color;

// Khronos PBR Neutral tone mapper: keeps base colours faithful (a white
// surface under a white light of intensity 1 stays white) and compresses
// highlights smoothly instead of clipping them.
vec3 tone_map_pbr_neutral(vec3 color) {
    const float start_compression = 0.8 - 0.04;
    const float desaturation = 0.15;
    float x = min(color.r, min(color.g, color.b));
    float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    color -= offset;
    float peak = max(color.r, max(color.g, color.b));
    if (peak < start_compression) return color;
    const float d = 1.0 - start_compression;
    float new_peak = 1.0 - d * d / (peak + d - start_compression);
    color *= new_peak / peak;
    float g = 1.0 - 1.0 / (desaturation * (peak - new_peak) + 1.0);
    return mix(color, vec3(new_peak), g);
}

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    if (pc.view == 1u) {
        out_color = vec4(vec3(texelFetch(ao_image, p, 0).r), 1.0);
        return;
    }
    vec3 color = texelFetch(hdr_image, p, 0).rgb * pc.exposure;
    out_color = vec4(tone_map_pbr_neutral(color), 1.0);
}
