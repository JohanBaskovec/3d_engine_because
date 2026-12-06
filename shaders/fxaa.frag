#version 450

// Final pass: anti-aliasing with FXAA (after Timothy Lottes' FXAA 3.11), then
// output to the sRGB swapchain (or to an image the final pass scales up). FXAA finds pixels on a high-contrast edge,
// works out the edge's direction and how far it runs, and blends each pixel
// with its neighbour across the edge by how far it is from the edge's ends.
// That turns staircases into smooth gradients without rendering more samples.

// 32-bit by default (stated, or the compiler warns); values marked mediump
// below opt out (see "Cost matters").
precision highp float;
precision highp int;

layout(set = 0, binding = 0) uniform sampler2D ldr_image; // sRGB-encoded rgb, luma in alpha; bilinear
layout(push_constant) uniform Push {
    vec2 texel;        // 1 / image size
    vec2 output_texel; // 1 / the size drawn at (the swapchain's, larger when the scene is rendered smaller)
    uint flags;        // FLAG_* (FINAL_* in postfx.c)
} pc;

const uint FLAG_FXAA = 1u;      // anti-alias, else copy
const uint FLAG_KEEP_SRGB = 2u; // drawing into an RGBA8 image that the final pass will scale up

layout(location = 0) out vec4 out_color;

const float EDGE_THRESHOLD_MIN = 0.0312; // ignore contrast below this (dark areas)
const float EDGE_THRESHOLD_REL = 0.125;  // ...or below this fraction of the local maximum
const float SUBPIXEL_QUALITY = 0.75;     // how much to soften single-pixel details

// Cost matters here more than anywhere: this runs once per pixel, over the
// whole picture (when the scene is rendered smaller than the screen, at the
// render size, before the final pass scales it up: see postfx_record), and
// on a phone GPU every texture read counts. Hence:
// - The luma (brightness) values are "mediump": 16-bit floats are plenty for
//   brightness between 0 and 1, and mobile GPUs run them twice as fast and
//   fit more pixels in flight. Desktop GPUs ignore the hint. Coordinates stay
//   32-bit: a 16-bit float can't tell neighbouring pixels apart across a
//   2400-pixel screen.
// - The 3x3 neighbourhood is read with textureGather, which returns one
//   channel of a 2x2 block of texels in a single read: two gathers cover 8 of
//   the 9 lumas, instead of 9 separate reads.
// - The edge search is unrolled with a fixed step per iteration, rather than
//   a loop over a table of steps: some mobile compilers copy a table indexed
//   by a loop variable into memory for every pixel, before the shader even
//   knows whether the pixel is on an edge.

mediump float luma_at(vec2 uv) { return textureLod(ldr_image, uv, 0.0).a; }

vec3 fxaa(vec2 uv) {
    vec2 px = pc.texel;
    vec4 center = textureLod(ldr_image, uv, 0.0);

    // The centre of the image texel under this pixel: the same point as uv
    // when the image is screen-sized, otherwise the edge analysis below still
    // runs on the image's own texel grid, where the staircases are.
    vec2 c = (floor(uv / px) + 0.5) * px;
    // A gather returns texels (x: bottom left, y: bottom right, z: top right,
    // w: top left) of the 2x2 block whose corner is nearest the coordinate.
    // A quarter texel past the centre, that block is this texel and the ones
    // right of and below it (Vulkan's v points down); three quarters before
    // it, the ones left and above. Not the exact corner: rounding could pick
    // either block.
    mediump vec4 se = textureGather(ldr_image, c + 0.25 * px, 3); // S, SE, E, M
    mediump vec4 nw = textureGather(ldr_image, c - 0.75 * px, 3); // W, M, N, NW
    mediump float l_m = se.w;
    mediump float l_n = nw.z; // up (Vulkan: -y)
    mediump float l_s = se.x;
    mediump float l_e = se.z;
    mediump float l_w = nw.x;
    mediump float l_max = max(l_m, max(max(l_n, l_s), max(l_e, l_w)));
    mediump float l_min = min(l_m, min(min(l_n, l_s), min(l_e, l_w)));
    mediump float range = l_max - l_min;
    if (range < max(EDGE_THRESHOLD_MIN, l_max * EDGE_THRESHOLD_REL)) return center.rgb; // not on an edge

    mediump float l_nw = nw.w;
    mediump float l_se = se.y;
    mediump float l_ne = luma_at(c + vec2(px.x, -px.y));
    mediump float l_sw = luma_at(c + vec2(-px.x, px.y));

    // Is the edge horizontal or vertical? Compare second differences.
    mediump float l_ns = l_n + l_s, l_we = l_w + l_e;
    mediump float left = l_nw + l_sw, right = l_ne + l_se, top = l_nw + l_ne, bottom = l_sw + l_se;
    mediump float edge_h = abs(-2.0 * l_w + left) + abs(-2.0 * l_m + l_ns) * 2.0 + abs(-2.0 * l_e + right);
    mediump float edge_v = abs(-2.0 * l_n + top) + abs(-2.0 * l_m + l_we) * 2.0 + abs(-2.0 * l_s + bottom);
    bool horizontal = edge_h >= edge_v;

    // Which side of this pixel is the edge on? The one with the bigger step.
    mediump float l_neg = horizontal ? l_n : l_w;
    mediump float l_pos = horizontal ? l_s : l_e;
    mediump float g_neg = abs(l_neg - l_m), g_pos = abs(l_pos - l_m);
    float step_length = horizontal ? px.y : px.x;
    mediump float l_edge;
    if (g_neg >= g_pos) {
        step_length = -step_length;
        l_edge = 0.5 * (l_neg + l_m);
    } else {
        l_edge = 0.5 * (l_pos + l_m);
    }
    mediump float gradient = 0.25 * max(g_neg, g_pos);

    // Walk along the edge, half a pixel towards it, in both directions until
    // the luma no longer matches the edge's: those are its ends. The steps
    // grow with distance (1, 1, 1, 1, 1, 1.5, 2, 2, 2, 2, 4, 8 texels), so
    // long edges are found in 12 reads each way at most.
    vec2 start = c;
    if (horizontal) start.y += 0.5 * step_length; else start.x += 0.5 * step_length;
    vec2 dir = horizontal ? vec2(px.x, 0.0) : vec2(0.0, px.y);
    vec2 uv1 = start - dir, uv2 = start + dir;
    mediump float d1 = luma_at(uv1) - l_edge, d2 = luma_at(uv2) - l_edge;
    bool done1 = abs(d1) >= gradient, done2 = abs(d2) >= gradient;
#define FXAA_SEARCH_STEP(size)                  \
    if (!(done1 && done2)) {                    \
        if (!done1) {                           \
            uv1 -= dir * (size);                \
            d1 = luma_at(uv1) - l_edge;         \
            done1 = abs(d1) >= gradient;        \
        }                                       \
        if (!done2) {                           \
            uv2 += dir * (size);                \
            d2 = luma_at(uv2) - l_edge;         \
            done2 = abs(d2) >= gradient;        \
        }                                       \
    }
    FXAA_SEARCH_STEP(1.0) FXAA_SEARCH_STEP(1.0) FXAA_SEARCH_STEP(1.0) FXAA_SEARCH_STEP(1.0)
    FXAA_SEARCH_STEP(1.5) FXAA_SEARCH_STEP(2.0) FXAA_SEARCH_STEP(2.0) FXAA_SEARCH_STEP(2.0)
    FXAA_SEARCH_STEP(2.0) FXAA_SEARCH_STEP(4.0) FXAA_SEARCH_STEP(8.0)
#undef FXAA_SEARCH_STEP
    float dist1 = horizontal ? c.x - uv1.x : c.y - uv1.y;
    float dist2 = horizontal ? uv2.x - c.x : uv2.y - c.y;
    bool nearer1 = dist1 < dist2;
    float edge_offset = 0.5 - min(dist1, dist2) / (dist1 + dist2);
    // Only blend if the nearer end shows the edge bending the way that makes
    // this pixel part of the staircase step.
    bool center_darker = l_m < l_edge;
    bool valid = ((nearer1 ? d1 : d2) < 0.0) != center_darker;
    edge_offset = valid ? edge_offset : 0.0;

    // Single-pixel features (thin lines, specks) get softened too.
    mediump float l_avg = (2.0 * (l_ns + l_we) + left + right) / 12.0;
    mediump float sub = clamp(abs(l_avg - l_m) / range, 0.0, 1.0);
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
    vec3 color = (pc.flags & FLAG_FXAA) != 0u ? fxaa(uv) : textureLod(ldr_image, uv, 0.0).rgb;
    // The swapchain is sRGB: give it linear values and let the hardware
    // encode. An image the final pass reads again keeps the encoding: 8 bits
    // spent evenly on perceived brightness, as in the LDR image.
    out_color = vec4((pc.flags & FLAG_KEEP_SRGB) != 0u ? color : srgb_to_linear(color), 1.0);
}
