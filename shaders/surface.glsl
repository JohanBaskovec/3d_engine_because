// Shared by the shaders that draw meshes (mesh.frag, prepass.frag): the
// material (descriptor set 1), the inputs from mesh.vert, and normal mapping.

#include "material.glsl"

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

    vec3 tn = texture(normal_texture, material_uv(SLOT_NORMAL, v_uv)).xyz * 2.0 - 1.0;
    tn.xy *= material.pbr.z;
    return normalize(mat3(t, b, ng) * tn);
}
