#version 450
#extension GL_GOOGLE_include_directive : require

// Physically based shading following the glTF 2.0 metallic-roughness model
// (glTF spec, Appendix B): a Lambert diffuse lobe plus a GGX / Smith /
// Schlick-Fresnel specular lobe, lit by an optional directional "sun" and by
// image-based lighting from the environment, then tone mapped for display.

#include "scene.glsl"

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

    // --- Image-based lighting from the environment ------------------------
    // Diffuse: the irradiance map holds, per normal direction, the cosine-
    // weighted average of all incoming light.
    vec3 irradiance = texture(irradiance_map, n).rgb;
    // Specular ("split sum"): incoming light pre-blurred for this roughness,
    // times the BRDF integrated over the hemisphere (a scale and bias on F0).
    vec3 reflected = reflect(-v, n);
    vec3 prefiltered = textureLod(prefiltered_map, reflected, roughness * scene.environment.y).rgb;
    vec2 brdf = texture(brdf_lut, vec2(n_dot_v, roughness)).rg;
    vec3 ambient = diffuse_color * irradiance + prefiltered * (f0 * brdf.x + brdf.y);
    // Occlusion only darkens environment light (direct light would need shadows).
    float occlusion = 1.0 + material.pbr.w * (texture(occlusion_texture, v_uv).r - 1.0);
    color += ambient * occlusion * scene.environment.x;

    // --- Emission ----------------------------------------------------------
    color += texture(emissive_texture, v_uv).rgb * material.emissive_factor.rgb;

    color = tone_map_pbr_neutral(color * scene.camera_position.w);
    out_color = vec4(color, base.a);
}
