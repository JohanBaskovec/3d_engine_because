// Per-frame data shared by the mesh and skybox shaders (descriptor set 0).

layout(set = 0, binding = 0) uniform SceneData {
    mat4 view;
    mat4 proj;
    mat4 view_proj;
    vec4 camera_position; // xyz; w = exposure
    vec4 sun_direction;   // xyz, towards the sun
    vec4 sun_color;       // rgb * intensity (black = no sun)
    vec4 environment;     // x: environment intensity, y: max LOD of prefiltered_map
    // Sun shadows: cascaded shadow maps (see shadows.c).
    mat4 cascade_view_proj[4]; // world -> each cascade's shadow map
    vec4 cascade_splits;       // view-space distance at which each cascade ends
    vec4 cascade_texel_size;   // world-space size of one shadow map texel, per cascade
    vec4 shadow;               // x: 1 = on, y: 1 / map size, z: cascade blend band, w: 1 = tint cascades
} scene;

// Image-based lighting, baked from the environment (see environment.c).
layout(set = 0, binding = 1) uniform samplerCube irradiance_map;  // diffuse light per normal direction
layout(set = 0, binding = 2) uniform samplerCube prefiltered_map; // reflections, blurrier at higher mips
layout(set = 0, binding = 3) uniform sampler2D brdf_lut;          // split-sum BRDF: (NdotV, roughness) -> scale, bias
layout(set = 0, binding = 4) uniform samplerCube skybox_map;      // the environment itself
layout(set = 0, binding = 5) uniform sampler2DArrayShadow shadow_map; // one layer per cascade, depth compare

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
