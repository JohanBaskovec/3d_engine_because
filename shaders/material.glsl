// A mesh's material: descriptor set 1 (see MaterialTextureSlot in model.h).
// Shared by every shader that reads materials.

layout(set = 1, binding = 0) uniform sampler2D base_color_texture;         // sRGB
layout(set = 1, binding = 1) uniform sampler2D metallic_roughness_texture; // g = roughness, b = metallic
layout(set = 1, binding = 2) uniform sampler2D normal_texture;             // tangent space
layout(set = 1, binding = 3) uniform sampler2D occlusion_texture;          // r = occlusion
layout(set = 1, binding = 4) uniform sampler2D emissive_texture;           // sRGB
// The material extensions' maps, packed by the loader: r = clearcoat,
// g = clearcoat roughness, b = transmission, a = thickness; the iridescence
// maps (how much film, how thick) in r, g or b, a where those are free.
layout(set = 1, binding = 5) uniform sampler2D layers_texture;
// sRGB colour, a = roughness; or, for a material without a sheen, the
// anisotropy map (linear: rg = direction, b = strength).
layout(set = 1, binding = 6) uniform sampler2D sheen_texture;
layout(set = 1, binding = 7) uniform MaterialData {
    vec4 base_color_factor;
    vec4 emissive_factor; // rgb
    vec4 pbr;             // x: metallic, y: roughness, z: normal scale, w: occlusion strength
    float alpha_cutoff;   // 0 = no alpha test
    uint flags;
    float f0;             // a dielectric's reflectance at normal incidence (0.04 for an IOR of 1.5)
    float ior;
    vec4 clearcoat;       // x: factor, y: roughness
    vec4 sheen;           // rgb: colour, a: roughness
    vec4 transmission;    // x: factor, y: thickness, z: 1 / attenuation distance (0: none)
    vec4 attenuation;     // rgb: attenuation colour
    vec4 iridescence;     // x: factor, y: the film's IOR, z, w: its thickness range (nm)
    vec4 anisotropy;      // x: strength, y, z: cos and sin of the direction's rotation
    vec4 uv_transform[14]; // two rows per texture slot (KHR_texture_transform)
} material;

const uint MATERIAL_FLAG_NORMAL_MAP = 1u;
const uint MATERIAL_FLAG_BLEND = 2u;
const uint MATERIAL_FLAG_CLEARCOAT = 4u;
const uint MATERIAL_FLAG_SHEEN = 8u;
const uint MATERIAL_FLAG_TRANSMISSION = 16u;
const uint MATERIAL_FLAG_CLEARCOAT_NORMAL_MAP = 32u; // the coat shares the base's normal map
const uint MATERIAL_FLAG_IRIDESCENCE = 64u;
const uint MATERIAL_FLAG_IRIDESCENCE_MAPS_RG = 128u; // its maps in layers_texture's r, g
const uint MATERIAL_FLAG_IRIDESCENCE_MAPS_BA = 256u; // ...or b, a
const uint MATERIAL_FLAG_ANISOTROPY = 512u;
const uint MATERIAL_FLAG_ANISOTROPY_MAP = 1024u;     // its map in sheen_texture

// Whether this pipeline handles the material extensions (a specialization
// constant, fixed when the pipeline is made: see mesh_pipeline in
// renderer.c). Plain materials are drawn with it off, which compiles the
// extensions' code out. A phone GPU reserves the registers a shader needs on
// its heaviest path for every pixel, even pixels that skip that path, and
// the fewer registers a shader needs, the more pixels it shades at once.
layout(constant_id = 0) const bool MATERIAL_EXTENSIONS = true;

// Texture slots, for material_uv.
const uint SLOT_BASE_COLOR = 0u;
const uint SLOT_METALLIC_ROUGHNESS = 1u;
const uint SLOT_NORMAL = 2u;
const uint SLOT_OCCLUSION = 3u;
const uint SLOT_EMISSIVE = 4u;
const uint SLOT_LAYERS = 5u;
const uint SLOT_SHEEN = 6u;

// Where a texture slot is sampled: the mesh's texture coordinates, moved,
// turned and scaled by the slot's KHR_texture_transform (a 2x3 matrix; the
// identity, exactly, for textures without one). Always called with a
// constant slot, so the array index is constant too.
vec2 material_uv(uint slot, vec2 uv) {
    if (!MATERIAL_EXTENSIONS) return uv; // only materials with extensions have transforms
    vec3 p = vec3(uv, 1.0);
    return vec2(dot(material.uv_transform[slot * 2u].xyz, p), dot(material.uv_transform[slot * 2u + 1u].xyz, p));
}
