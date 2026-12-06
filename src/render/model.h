#ifndef ENGINE_MODEL_H
#define ENGINE_MODEL_H

#include "math/vmath.h"
#include "render/gpu_resources.h"
#include "render/light.h"
#include "render/texture.h"

struct Renderer;

typedef struct Vertex {
    float position[3];
    float normal[3];
    float uv[2];
    float color[4];
    /* xyz: direction of increasing u on the surface. w: +1 or -1, the sign of
     * the bitangent (mirrored UVs flip it): bitangent = cross(normal, tangent) * w. */
    float tangent[4];
} Vertex;

#define VERTEX_ATTRIBUTE_COUNT 5

/* Which joints move a skinned vertex, and how much: the vertex follows the
 * weighted sum of the joints' transforms. Joint numbers index the skin's
 * joint list. Matches `SkinVertex` in skin.comp. */
typedef struct SkinVertex {
    uint16_t joints[4];
    float weights[4]; /* sum to 1 */
} SkinVertex;

/* How one morph target moves one vertex (glTF "targets"): added to the
 * vertex, scaled by the target's weight. Matches skin.comp. */
typedef struct MorphDelta {
    float position[3];
    float normal[3];
    float tangent[3];
} MorphDelta;
extern const VkVertexInputBindingDescription k_vertex_binding;
extern const VkVertexInputAttributeDescription k_vertex_attributes[VERTEX_ATTRIBUTE_COUNT];

typedef enum AlphaMode {
    ALPHA_MODE_OPAQUE, /* alpha ignored */
    ALPHA_MODE_MASK,   /* pixels below alpha_cutoff are discarded (foliage, fences) */
    ALPHA_MODE_BLEND,  /* alpha blended, drawn after opaque geometry */
} AlphaMode;

/* The textures of a glTF-style metallic-roughness material, in descriptor
 * binding order. The last two hold the material extensions' maps, packed
 * together by the loader: every texture a shader can see counts against a
 * limit of 16 per shader stage on some phones (maxPerStageDescriptorSamplers),
 * and the scene's set 0 already has 9 (see MATERIAL_SAMPLER_BUDGET). */
typedef enum MaterialTextureSlot {
    MATERIAL_TEXTURE_BASE_COLOR,         /* sRGB: rgb colour, a = alpha */
    MATERIAL_TEXTURE_METALLIC_ROUGHNESS, /* linear: g = roughness, b = metallic */
    MATERIAL_TEXTURE_NORMAL,             /* linear: tangent-space normal */
    MATERIAL_TEXTURE_OCCLUSION,          /* linear: r = ambient occlusion */
    MATERIAL_TEXTURE_EMISSIVE,           /* sRGB: emitted colour */
    /* linear: r = clearcoat, g = clearcoat roughness, b = transmission, a = thickness; the
     * iridescence maps (factor, film thickness) take r, g or b, a when those are free */
    MATERIAL_TEXTURE_LAYERS,
    /* sRGB: rgb = sheen colour; a (linear) = sheen roughness. Without a sheen,
     * linear: the anisotropy map (rg = direction, b = strength). */
    MATERIAL_TEXTURE_SHEEN,
    MATERIAL_TEXTURE_COUNT
} MaterialTextureSlot;

/* Samplers a mesh shader sees, at most: 16 is the smallest
 * maxPerStageDescriptorSamplers Vulkan allows, and some phones have no more.
 * The scene's set 0 has 9 (renderer.c checks the sum). */
#define MATERIAL_SAMPLER_BUDGET 16

typedef struct MaterialTexture {
    int32_t index; /* into the builder's textures, or -1 for none */
    VkSamplerAddressMode wrap_u;
    VkSamplerAddressMode wrap_v;
    /* KHR_texture_transform: uv' = (row 0 . (u, v, 1), row 1 . (u, v, 1)).
     * The identity by default. */
    float uv_transform[2][3];
} MaterialTexture;

/* CPU-side material description, used while building a model. Follows the
 * glTF metallic-roughness model: every factor multiplies its texture. */
typedef struct MaterialDesc {
    Vec4 base_color_factor;  /* also multiplied with the vertex colour */
    float metallic_factor;   /* 0 = dielectric (plastic, wood, stone), 1 = metal */
    float roughness_factor;  /* 0 = mirror-smooth, 1 = fully matte */
    Vec3 emissive_factor;    /* light emitted by the surface, can exceed 1 */
    float normal_scale;      /* strength of the normal map */
    float occlusion_strength;
    MaterialTexture textures[MATERIAL_TEXTURE_COUNT];
    AlphaMode alpha_mode;
    float alpha_cutoff;
    bool double_sided;       /* disables back-face culling */

    /* Material extensions (glTF KHR_materials_*), off by default. Each
     * factor multiplies its channel of MATERIAL_TEXTURE_LAYERS or _SHEEN. */
    float ior;                  /* index of refraction: 1.5 gives dielectrics their 4% reflection */
    float clearcoat;            /* a clear varnish layer over the surface, 0..1 */
    float clearcoat_roughness;
    bool clearcoat_normal_map;  /* the coat follows the base's normal map, else the geometry */
    Vec3 sheen_color;           /* a velvet-like sheen at grazing angles (cloth); black = none */
    float sheen_roughness;
    float transmission;         /* light let through (glass, water), 0..1 */
    float thickness;            /* of the volume behind the surface; 0 = thin-walled */
    Vec3 attenuation_color;     /* colour light turns after attenuation_distance inside */
    float attenuation_distance; /* 0 = no absorption */
    float iridescence;          /* a thin film on top (soap bubbles, oil on water), 0..1 */
    float iridescence_ior;      /* the film's index of refraction */
    float iridescence_thickness_min, iridescence_thickness_max; /* nanometres, across its thickness map */
    uint32_t iridescence_maps;  /* where its maps are in MATERIAL_TEXTURE_LAYERS: 0 none, 1 r and g, 2 b and a */
    float anisotropy;           /* highlights stretched along a direction (brushed metal), 0..1 */
    float anisotropy_rotation;  /* radians, that direction's angle from the tangent */
    bool anisotropy_map;        /* MATERIAL_TEXTURE_SHEEN holds the anisotropy map */
} MaterialDesc;

/* glTF defaults: white, fully metallic and fully rough, no textures, no extensions. */
MaterialDesc material_desc_default(void);
/* No texture, repeating, untransformed. */
MaterialTexture material_texture_none(void);

/* GPU-side material, ready to bind. */
typedef struct Material {
    VkDescriptorSet set;
    /* While the model's textures are compressed in the background, a second
     * set: when a texture is swapped in, the set not in use is rewritten and
     * the two trade places, as a set may not change while a frame in flight
     * uses it (model_texture_replaced). */
    VkDescriptorSet spare;
    uint64_t set_frame; /* the frame `set` was last rewritten in */
    uint32_t index;     /* in the model: its MaterialData slot */
    int32_t textures[MATERIAL_TEXTURE_COUNT]; /* into Model.textures, or -1 */
    VkSampler samplers[MATERIAL_TEXTURE_COUNT];
    AlphaMode alpha_mode;
    bool double_sided;
    /* Drawn in the transmission pass, after everything else, over a copy of
     * the picture behind it (see transmission.h). */
    bool transmissive;
    /* Uses a material extension (a clear coat, a sheen, transmission,
     * iridescence, anisotropy or a texture transform): drawn with the mesh
     * shader variant that has their
     * code (MATERIAL_EXTENSIONS in material.glsl). */
    bool extensions;
} Material;

/* Whether a material hides what's behind it: it is in the depth prepass,
 * casts shadows and is seen by the light probes. Blended and transmissive
 * materials let the things behind them show. */
static inline bool material_is_solid(const Material* m) {
    return m->alpha_mode != ALPHA_MODE_BLEND && !m->transmissive;
}

/* A range of the model's index buffer drawn with one material. */
typedef struct Primitive {
    uint32_t first_index;
    uint32_t index_count;
    int32_t vertex_offset;
    uint32_t vertex_count;
    int32_t first_skin_vertex; /* into the model's skin buffer; -1 = not skinnable */
    /* Morph targets: deltas for vertex v, target t at
     * first_morph_delta + v * morph_target_count + t in the model's morph
     * buffer, and each target's box of position deltas at
     * first_morph_target in the builder's/model's target arrays. */
    uint32_t morph_target_count;
    uint32_t first_morph_delta;
    uint32_t first_morph_target;
    uint32_t material;
    Vec3 bounds_min, bounds_max; /* local space */
} Primitive;

#define MODEL_NO_NODE UINT32_MAX

/* One primitive placed in the model by a node transform. */
typedef struct ModelDraw {
    Mat4 transform;   /* the node's world transform in the rest pose */
    uint32_t primitive;
    uint32_t node;    /* animated transform comes from this node, or MODEL_NO_NODE */
    int32_t skin;     /* deformed by this skin (transform then unused), or -1 */
} ModelDraw;

/* A light carried by the model (glTF KHR_lights_punctual), placed like a draw.
 * In the light's own space it sits at the origin and shines down -Z. */
typedef struct ModelLight {
    Light light;    /* type, colour, intensity, range, cone; position and direction unused */
    Mat4 transform; /* the node's world transform in the rest pose */
    uint32_t node;  /* animated transform comes from this node, or MODEL_NO_NODE */
} ModelLight;

/* ---------------------------------------------------------------------------
 * Animation data (see animation.h for playing it back)
 * ------------------------------------------------------------------------- */

/* A node of the model's hierarchy. Parents always come before their children. */
typedef struct ModelNode {
    char name[64];  /* as in the file, possibly empty */
    int32_t parent; /* -1 for roots */
    /* Rest pose. Animations replace parts of the TRS; nodes given as a plain
     * matrix (never animated) use rest_local as is. */
    Vec3 translation;
    Vec4 rotation; /* quaternion */
    Vec3 scale;
    Mat4 rest_local;
    /* Morph target weights of the node's mesh: weight_count of them, rest
     * values at first_weight in the model's rest_weights. */
    uint32_t first_weight;
    uint32_t weight_count;
} ModelNode;

/* A set of joints (nodes) that deform skinned meshes. */
typedef struct Skin {
    uint32_t first_joint; /* into the model's joint arrays */
    uint32_t joint_count;
} Skin;

typedef enum AnimationPath {
    ANIMATION_TRANSLATION,
    ANIMATION_ROTATION,
    ANIMATION_SCALE,
    ANIMATION_WEIGHTS, /* the node's morph target weights */
} AnimationPath;
typedef enum AnimationInterpolation {
    ANIMATION_STEP,   /* hold each keyframe until the next */
    ANIMATION_LINEAR, /* lerp (slerp for rotations) */
    ANIMATION_CUBIC,  /* cubic Hermite spline with per-key tangents */
} AnimationInterpolation;

/* Keyframes: times, and `components` floats per key (three times as many
 * for cubic splines: in-tangent, value, out-tangent). */
typedef struct AnimationSampler {
    float* times;
    float* values;
    uint32_t key_count;
    uint32_t components; /* 3, 4 for rotations, or the number of morph targets for weights */
    AnimationInterpolation interpolation;
} AnimationSampler;

typedef struct AnimationChannel {
    uint32_t node;
    AnimationPath path;
    uint32_t sampler;
} AnimationChannel;

typedef struct Animation {
    char name[64];
    float duration; /* seconds */
    AnimationSampler* samplers;
    uint32_t sampler_count;
    AnimationChannel* channels;
    uint32_t channel_count;
} Animation;

typedef struct Model {
    GpuBuffer vertex_buffer;
    GpuBuffer index_buffer;

    Primitive* primitives;
    uint32_t primitive_count;
    ModelDraw* draws;
    uint32_t draw_count;
    ModelLight* lights; /* drawn along with the model */
    uint32_t light_count;
    Material* materials;
    uint32_t material_count;
    Texture* textures;
    uint32_t texture_count;

    GpuBuffer material_buffer; /* MaterialData for every material, one aligned slot each */
    VkDescriptorPool descriptor_pool;

    Vec3 bounds_min, bounds_max; /* model space, over all draws, rest pose */

    /* Hierarchy and animation (all empty for static models). */
    ModelNode* nodes;
    uint32_t node_count;
    Skin* skins;
    uint32_t skin_count;
    /* Per joint, over all skins: */
    uint32_t* joint_nodes;
    Mat4* inverse_bind_matrices;          /* model space -> the joint's space in the bind pose */
    Vec3 *joint_bounds_min, *joint_bounds_max; /* bind-pose box of the vertices it moves */
    uint32_t joint_count;
    Animation* animations;
    uint32_t animation_count;
    float* rest_weights; /* morph target weights of every node, see ModelNode */
    uint32_t weight_count;
    Vec3 *morph_target_min, *morph_target_max; /* per morph target: box of its position deltas */
    uint32_t morph_target_count;
    GpuBuffer morph_buffer; /* MorphDelta, see Primitive */

    /* Skinning input: SkinVertex per skinnable vertex, and a descriptor set
     * with it, the morph deltas and the vertex buffer (see skinning.h). */
    GpuBuffer skin_buffer;
    VkDescriptorSet skin_set;

    /* A copy of the geometry on the CPU, if the builder kept it
     * (keep_geometry): the vertex positions and the index buffer, which
     * primitives index as on the GPU. For collision with a level. */
    Vec3* cpu_positions;
    uint32_t cpu_vertex_count;
    uint32_t* cpu_indices;
    uint32_t cpu_index_count;
} Model;

/* Accumulates geometry, materials and textures on the CPU, then uploads
 * everything in model_builder_finish. Used by the glTF loader and by the
 * procedural shapes in geometry.h. */
typedef struct ModelBuilder {
    Vertex* vertices;
    uint32_t vertex_count, vertex_capacity;
    uint32_t* indices;
    uint32_t index_count, index_capacity;
    Primitive* primitives;
    uint32_t primitive_count, primitive_capacity;
    ModelDraw* draws;
    uint32_t draw_count, draw_capacity;
    ModelLight* lights;
    uint32_t light_count, light_capacity;
    MaterialDesc* materials;
    uint32_t material_count, material_capacity;
    Texture* textures;
    uint32_t texture_count, texture_capacity;
    SkinVertex* skin_vertices;
    uint32_t skin_vertex_count, skin_vertex_capacity;
    MorphDelta* morph_deltas;
    uint32_t morph_delta_count, morph_delta_capacity;
    Vec3 *morph_target_min, *morph_target_max;
    uint32_t morph_target_count, morph_target_capacity;
    bool keep_geometry; /* finish leaves a copy of the geometry in the model (Model.cpu_positions) */
} ModelBuilder;

void model_builder_init(ModelBuilder* b);
/* Frees CPU memory. Textures still owned by the builder (if finish was never
 * called) are destroyed. */
void model_builder_free(ModelBuilder* b, GpuContext* ctx);

/* The builder takes ownership of the texture. Returns its index. */
uint32_t model_builder_add_texture(ModelBuilder* b, Texture texture);
uint32_t model_builder_add_material(ModelBuilder* b, const MaterialDesc* desc);
/* Indices are relative to the given vertices. Returns the primitive index. */
uint32_t model_builder_add_primitive(ModelBuilder* b, const Vertex* vertices, uint32_t vertex_count,
                                     const uint32_t* indices, uint32_t index_count, uint32_t material);
/* Same, with joints and weights for every vertex. */
uint32_t model_builder_add_skinned_primitive(ModelBuilder* b, const Vertex* vertices, const SkinVertex* skin,
                                             uint32_t vertex_count, const uint32_t* indices, uint32_t index_count,
                                             uint32_t material);
/* Adds morph targets to a primitive: `target_count` deltas per vertex,
 * vertex-major (all targets of vertex 0, then of vertex 1...). */
void model_builder_add_morph_targets(ModelBuilder* b, uint32_t primitive, const MorphDelta* deltas,
                                     uint32_t target_count);
void model_builder_add_draw(ModelBuilder* b, uint32_t primitive, Mat4 transform);
/* A draw that follows an animated node, or is deformed by a skin (-1 for none). */
void model_builder_add_node_draw(ModelBuilder* b, uint32_t primitive, Mat4 transform, uint32_t node, int32_t skin);
/* A light at `transform`'s origin, shining down its -Z (node: as for draws). */
void model_builder_add_light(ModelBuilder* b, const Light* light, Mat4 transform, uint32_t node);

/* Uploads everything to the GPU. The builder is left empty but must still be freed. */
void model_builder_finish(ModelBuilder* b, struct Renderer* r, Model* out);

void model_destroy(struct Renderer* r, Model* model);
/* Texture `texture` has a new image (a background compression finished,
 * texture_job_step): points the materials that show it at the new image,
 * in this frame (`frame`) before any pass is recorded. */
void model_texture_replaced(struct Renderer* r, const Model* model, uint32_t texture, uint64_t frame);

#endif
