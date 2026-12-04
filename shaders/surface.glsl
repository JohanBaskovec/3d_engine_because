// Shared by the shaders that draw meshes (mesh.frag, prepass.frag): the
// material (descriptor set 1), the inputs from mesh.vert, and normal mapping.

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
const uint MATERIAL_FLAG_BLEND = 2u;

layout(location = 0) in vec3 v_world_position;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec4 v_color;
layout(location = 4) in vec4 v_tangent;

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
