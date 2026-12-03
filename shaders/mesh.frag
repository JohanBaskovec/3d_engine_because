#version 450

// Physically based shading following the glTF 2.0 metallic-roughness model
// (glTF spec, Appendix B): a Lambert diffuse lobe plus a GGX / Smith /
// Schlick-Fresnel specular lobe, lit by one directional "sun" and a simple
// sky/ground ambient, then tone mapped for display.

layout(set = 0, binding = 0) uniform SceneData {
    mat4 view;
    mat4 proj;
    mat4 view_proj;
    vec4 camera_position; // xyz; w = exposure
    vec4 sun_direction;   // xyz, towards the sun
    vec4 sun_color;       // rgb * intensity
    vec4 sky_color;       // rgb * ambient intensity
    vec4 ground_color;    // rgb * ambient intensity
} scene;

// Per-material data (set 1).
layout(set = 1, binding = 0) uniform sampler2D base_color_texture;         // sRGB
layout(set = 1, binding = 1) uniform sampler2D metallic_roughness_texture; // g = roughness, b = metallic
layout(set = 1, binding = 2) uniform sampler2D normal_texture;             // tangent space
layout(set = 1, binding = 3) uniform sampler2D occlusion_texture;          // r = occlusion
layout(set = 1, binding = 4) uniform sampler2D emissive_texture;           // sRGB
layout(set = 1, binding = 5) uniform MaterialData {
    vec4 base_color_factor;
    vec4 emissive_factor; // rgb
    vec4 pbr;             // x: metallic, y: roughness, z: normal scale, w: occlusion strength
    float alpha_cutoff;   // 0 = no alpha test
    uint flags;
} material;

const uint MATERIAL_FLAG_NORMAL_MAP = 1u;
const float PI = 3.14159265359;

layout(location = 0) in vec3 v_world_position;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec4 v_color;
layout(location = 4) in vec4 v_tangent;

layout(location = 0) out vec4 out_color;

// Shading normal: the interpolated vertex normal, perturbed by the normal map.
vec3 shading_normal() {
    vec3 ng = normalize(v_normal);
    if ((material.flags & MATERIAL_FLAG_NORMAL_MAP) == 0u) return ng;

    // Build the tangent frame (TBN) and re-orthogonalize it after interpolation.
    vec3 t = v_tangent.xyz - ng * dot(ng, v_tangent.xyz);
    if (dot(t, t) < 1e-12) return ng;
    t = normalize(t);
    vec3 b = cross(ng, t) * (v_tangent.w < 0.0 ? -1.0 : 1.0);

    vec3 tn = texture(normal_texture, v_uv).xyz * 2.0 - 1.0;
    tn.xy *= material.pbr.z;
    return normalize(mat3(t, b, ng) * tn);
}

// Ambient light arriving from direction `dir`: blend between ground and sky.
vec3 ambient_light(vec3 dir) {
    return mix(scene.ground_color.rgb, scene.sky_color.rgb, clamp(dir.y * 0.5 + 0.5, 0.0, 1.0));
}

// Analytic fit of the pre-integrated specular BRDF (Karis, "Physically Based
// Shading on Mobile", 2014). Returns the scale and bias to apply to F0.
vec2 env_brdf_approx(float roughness, float n_dot_v) {
    const vec4 c0 = vec4(-1.0, -0.0275, -0.572, 0.022);
    const vec4 c1 = vec4(1.0, 0.0425, 1.04, -0.04);
    vec4 r = roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * n_dot_v)) * r.x + r.y;
    return vec2(-1.04, 1.04) * a004 + r.zw;
}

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
    vec4 base = texture(base_color_texture, v_uv) * material.base_color_factor * v_color;
    if (base.a < material.alpha_cutoff) discard;

    vec3 n = shading_normal();
    // Light the back of double-sided surfaces as if it were the front.
    if (!gl_FrontFacing) n = -n;

    vec4 mr = texture(metallic_roughness_texture, v_uv);
    float metallic = clamp(material.pbr.x * mr.b, 0.0, 1.0);
    // Very low roughness makes the sun's highlight a sub-pixel point; clamp a little.
    float roughness = clamp(material.pbr.y * mr.g, 0.04, 1.0);
    float alpha = roughness * roughness;
    float alpha2 = alpha * alpha;

    // Metals have no diffuse colour; their base colour tints the reflection
    // instead. Dielectrics reflect ~4% of light at normal incidence.
    vec3 diffuse_color = base.rgb * (1.0 - metallic);
    vec3 f0 = mix(vec3(0.04), base.rgb, metallic);

    vec3 v = normalize(scene.camera_position.xyz - v_world_position);
    vec3 l = normalize(scene.sun_direction.xyz);
    vec3 h = normalize(l + v);
    float n_dot_l = clamp(dot(n, l), 0.0, 1.0);
    float n_dot_v = clamp(abs(dot(n, v)), 1e-4, 1.0);
    float n_dot_h = clamp(dot(n, h), 0.0, 1.0);
    float v_dot_h = clamp(dot(v, h), 0.0, 1.0);

    // --- Direct light from the sun -----------------------------------------
    // Fresnel (Schlick): reflection gets stronger at grazing angles.
    vec3 F = f0 + (1.0 - f0) * pow(1.0 - v_dot_h, 5.0);
    // Normal distribution (GGX / Trowbridge-Reitz): how many microfacets face h.
    float dd = n_dot_h * n_dot_h * (alpha2 - 1.0) + 1.0;
    float D = alpha2 / (PI * dd * dd);
    // Visibility (height-correlated Smith-GGX, with the 1 / (4 NdotL NdotV) folded in).
    float vis_denom = n_dot_l * sqrt(n_dot_v * n_dot_v * (1.0 - alpha2) + alpha2) +
                      n_dot_v * sqrt(n_dot_l * n_dot_l * (1.0 - alpha2) + alpha2);
    float Vis = vis_denom > 0.0 ? 0.5 / vis_denom : 0.0;

    vec3 diffuse = (1.0 - F) * diffuse_color / PI;
    vec3 specular = F * D * Vis;
    vec3 color = (diffuse + specular) * scene.sun_color.rgb * n_dot_l;

    // --- Ambient light from the sky and ground -----------------------------
    // Rough surfaces reflect a blurrier, more normal-aligned view of their
    // surroundings, so bend the reflection direction towards the normal.
    vec3 reflected = reflect(-v, n);
    vec3 specular_dir = normalize(mix(reflected, n, alpha));
    vec2 env = env_brdf_approx(roughness, n_dot_v);
    vec3 ambient = diffuse_color * ambient_light(n) + (f0 * env.x + env.y) * ambient_light(specular_dir);
    // Occlusion only darkens ambient light (direct light would need shadows).
    float occlusion = 1.0 + material.pbr.w * (texture(occlusion_texture, v_uv).r - 1.0);
    color += ambient * occlusion;

    // --- Emission ----------------------------------------------------------
    color += texture(emissive_texture, v_uv).rgb * material.emissive_factor.rgb;

    color = tone_map_pbr_neutral(color * scene.camera_position.w);
    out_color = vec4(color, base.a);
}
