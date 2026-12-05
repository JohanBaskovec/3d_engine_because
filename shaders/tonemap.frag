#version 450

// Maps the linear HDR image, plus bloom, to displayable colours. Writes
// sRGB-encoded colour with its luma in alpha, which is what FXAA (fxaa.frag)
// works on. With auto exposure, the scene's adapted average luminance
// (auto_exposure.comp) is pulled part of the way towards a fixed "key": a
// dark interior gets brighter and a sunny square darker, but each still
// looks darker or brighter than the other, as it does to our eyes. Scenes
// lit very differently (lights in physical units: a sun of 100000 lux) are
// corrected fully beyond the first few stops, so they stay viewable.

layout(set = 0, binding = 0) uniform sampler2D hdr_image;
layout(set = 0, binding = 1) uniform sampler2D ao_image;
layout(set = 0, binding = 2) uniform sampler2D bloom_image; // half size, bilinear
layout(set = 0, binding = 3) readonly buffer Exposure { float adapted_luminance; } auto_exposure;
layout(push_constant) uniform Push {
    float exposure;       // multiplier (with auto exposure: compensation on top of it)
    uint view;            // 0 = normal, 1 = show ambient occlusion
    float bloom_strength; // 0 = no bloom
    float bloom_scale;    // 1 / number of mips summed into bloom_image
    float key;            // auto exposure: luminance that needs no correction; 0 = off
    float adaptation;     // fraction of the difference from the key corrected, in stops...
    float partial_stops;  // ...for the first this many stops; all of it beyond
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

vec3 linear_to_srgb(vec3 c) {
    return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c));
}

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec3 color;
    if (pc.view == 1u) {
        // (At the render resolution; the picture may be bigger: TAA upscales.)
        color = vec3(texelFetch(ao_image, p * textureSize(ao_image, 0) / textureSize(hdr_image, 0), 0).r);
    } else {
        color = texelFetch(hdr_image, p, 0).rgb;
        if (pc.bloom_strength > 0.0) {
            // Energy-preserving: a little of the image is replaced by its glow.
            vec2 uv = gl_FragCoord.xy / vec2(textureSize(hdr_image, 0));
            vec3 bloom = textureLod(bloom_image, uv, 0.0).rgb * pc.bloom_scale;
            color = mix(color, bloom, pc.bloom_strength);
        }
        float exposure = pc.exposure;
        if (pc.key > 0.0) {
            float stops = log2(pc.key / max(auto_exposure.adapted_luminance, 1e-6));
            float a = abs(stops);
            exposure *= exp2(sign(stops) * (pc.adaptation * min(a, pc.partial_stops) + max(a - pc.partial_stops, 0.0)));
        }
        color = tone_map_pbr_neutral(color * exposure);
    }
    vec3 encoded = linear_to_srgb(clamp(color, 0.0, 1.0));
    out_color = vec4(encoded, dot(encoded, vec3(0.299, 0.587, 0.114)));
}
