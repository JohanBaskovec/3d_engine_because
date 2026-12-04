#version 450

// Final pass: anti-aliasing with FXAA (after Timothy Lottes' FXAA 3.11), then
// output to the sRGB swapchain. FXAA finds pixels on a high-contrast edge,
// works out the edge's direction and how far it runs, and blends each pixel
// with its neighbour across the edge by how far it is from the edge's ends.
// That turns staircases into smooth gradients without rendering more samples.

layout(set = 0, binding = 0) uniform sampler2D ldr_image; // sRGB-encoded rgb, luma in alpha; bilinear
layout(push_constant) uniform Push {
    vec2 texel;        // 1 / image size
    vec2 output_texel; // 1 / swapchain size (larger when the scene is rendered at a lower resolution)
    uint enabled;
} pc;

layout(location = 0) out vec4 out_color;

const float EDGE_THRESHOLD_MIN = 0.0312; // ignore contrast below this (dark areas)
const float EDGE_THRESHOLD_REL = 0.125;  // ...or below this fraction of the local maximum
const float SUBPIXEL_QUALITY = 0.75;     // how much to soften single-pixel details
const int SEARCH_STEPS = 12;
const float SEARCH_STEP_SIZE[SEARCH_STEPS] = float[](1.0, 1.0, 1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0);

float luma_at(vec2 uv) { return textureLod(ldr_image, uv, 0.0).a; }

vec3 fxaa(vec2 uv) {
    vec2 px = pc.texel;
    vec4 center = textureLod(ldr_image, uv, 0.0);
    float l_m = center.a;
    float l_n = luma_at(uv + vec2(0.0, -px.y)); // up (Vulkan: -y)
    float l_s = luma_at(uv + vec2(0.0, px.y));
    float l_e = luma_at(uv + vec2(px.x, 0.0));
    float l_w = luma_at(uv + vec2(-px.x, 0.0));
    float l_max = max(l_m, max(max(l_n, l_s), max(l_e, l_w)));
    float l_min = min(l_m, min(min(l_n, l_s), min(l_e, l_w)));
    float range = l_max - l_min;
    if (range < max(EDGE_THRESHOLD_MIN, l_max * EDGE_THRESHOLD_REL)) return center.rgb; // not on an edge

    float l_nw = luma_at(uv + vec2(-px.x, -px.y));
    float l_ne = luma_at(uv + vec2(px.x, -px.y));
    float l_sw = luma_at(uv + vec2(-px.x, px.y));
    float l_se = luma_at(uv + vec2(px.x, px.y));

    // Is the edge horizontal or vertical? Compare second differences.
    float l_ns = l_n + l_s, l_we = l_w + l_e;
    float left = l_nw + l_sw, right = l_ne + l_se, top = l_nw + l_ne, bottom = l_sw + l_se;
    float edge_h = abs(-2.0 * l_w + left) + abs(-2.0 * l_m + l_ns) * 2.0 + abs(-2.0 * l_e + right);
    float edge_v = abs(-2.0 * l_n + top) + abs(-2.0 * l_m + l_we) * 2.0 + abs(-2.0 * l_s + bottom);
    bool horizontal = edge_h >= edge_v;

    // Which side of this pixel is the edge on? The one with the bigger step.
    float l_neg = horizontal ? l_n : l_w;
    float l_pos = horizontal ? l_s : l_e;
    float g_neg = abs(l_neg - l_m), g_pos = abs(l_pos - l_m);
    float step_length = horizontal ? px.y : px.x;
    float l_edge;
    if (g_neg >= g_pos) {
        step_length = -step_length;
        l_edge = 0.5 * (l_neg + l_m);
    } else {
        l_edge = 0.5 * (l_pos + l_m);
    }
    float gradient = 0.25 * max(g_neg, g_pos);

    // Walk along the edge, half a pixel towards it, in both directions until
    // the luma no longer matches the edge's: those are its ends.
    vec2 start = uv;
    if (horizontal) start.y += 0.5 * step_length; else start.x += 0.5 * step_length;
    vec2 dir = horizontal ? vec2(px.x, 0.0) : vec2(0.0, px.y);
    vec2 uv1 = start - dir, uv2 = start + dir;
    float d1 = luma_at(uv1) - l_edge, d2 = luma_at(uv2) - l_edge;
    bool done1 = abs(d1) >= gradient, done2 = abs(d2) >= gradient;
    for (int i = 1; i < SEARCH_STEPS && !(done1 && done2); ++i) {
        if (!done1) {
            uv1 -= dir * SEARCH_STEP_SIZE[i];
            d1 = luma_at(uv1) - l_edge;
            done1 = abs(d1) >= gradient;
        }
        if (!done2) {
            uv2 += dir * SEARCH_STEP_SIZE[i];
            d2 = luma_at(uv2) - l_edge;
            done2 = abs(d2) >= gradient;
        }
    }
    float dist1 = horizontal ? uv.x - uv1.x : uv.y - uv1.y;
    float dist2 = horizontal ? uv2.x - uv.x : uv2.y - uv.y;
    bool nearer1 = dist1 < dist2;
    float edge_offset = 0.5 - min(dist1, dist2) / (dist1 + dist2);
    // Only blend if the nearer end shows the edge bending the way that makes
    // this pixel part of the staircase step.
    bool center_darker = l_m < l_edge;
    bool valid = ((nearer1 ? d1 : d2) < 0.0) != center_darker;
    edge_offset = valid ? edge_offset : 0.0;

    // Single-pixel features (thin lines, specks) get softened too.
    float l_avg = (2.0 * (l_ns + l_we) + left + right) / 12.0;
    float sub = clamp(abs(l_avg - l_m) / range, 0.0, 1.0);
    sub = (-2.0 * sub + 3.0) * sub * sub;
    edge_offset = max(edge_offset, sub * sub * SUBPIXEL_QUALITY);

    vec2 final_uv = uv;
    if (horizontal) final_uv.y += edge_offset * step_length; else final_uv.x += edge_offset * step_length;
    return textureLod(ldr_image, final_uv, 0.0).rgb;
}

vec3 srgb_to_linear(vec3 c) {
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}

void main() {
    vec2 uv = gl_FragCoord.xy * pc.output_texel;
    vec3 color = pc.enabled != 0u ? fxaa(uv) : textureLod(ldr_image, uv, 0.0).rgb;
    // The swapchain is sRGB: give it linear values and let the hardware encode.
    out_color = vec4(srgb_to_linear(color), 1.0);
}
