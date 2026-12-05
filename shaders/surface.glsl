// Shared by the shaders that draw meshes (mesh.frag, prepass.frag): the
// material (descriptor set 1), the inputs from mesh.vert, and normal mapping.

#include "material.glsl"

layout(location = 0) in vec3 v_world_position;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec4 v_color;
layout(location = 4) in vec4 v_tangent;

// The material's texture in `slot`, at this fragment. scene.ao.w is a mip
// bias: 0, except with TAA upscaling (taa.h). The picture is then rendered
// smaller than the screen, and the GPU would pick each texture's mip for the
// small picture's pixels, blurrier than the screen's. TAA rebuilds the
// screen's detail from many frames' samples, but only if each sample shows
// it: the bias, log2(render width / screen width) (-1 at half size), reads
// the mip the screen's pixels would. (The probe bake's SceneData leaves it 0.)
vec4 material_texture(sampler2D t, uint slot) { return texture(t, material_uv(slot, v_uv), scene.ao.w); }

// Shading normal: the interpolated vertex normal, perturbed by the normal map.
vec3 shading_normal() {
    vec3 ng = normalize(v_normal);
    if ((material.flags & MATERIAL_FLAG_NORMAL_MAP) == 0u) return ng;

    // Build the tangent frame (TBN) and re-orthogonalize it after interpolation.
    vec3 t = v_tangent.xyz - ng * dot(ng, v_tangent.xyz);
    if (dot(t, t) < 1e-12) return ng;
    t = normalize(t);
    vec3 b = cross(ng, t) * (v_tangent.w < 0.0 ? -1.0 : 1.0);

    vec3 stored = material_texture(normal_texture, SLOT_NORMAL).xyz;
    vec3 tn = stored * 2.0 - 1.0;
    // A compressed normal map keeps only x and y, and its blue reads 0 (see
    // texture_compress.h): the normal has unit length, so z follows. An RGBA8
    // one has blue at 0.5 or more (z >= 0), so it keeps its own z.
    if (stored.z == 0.0) tn.z = sqrt(max(1.0 - dot(tn.xy, tn.xy), 0.0));
    tn.xy *= material.pbr.z;
    return normalize(mat3(t, b, ng) * tn);
}
