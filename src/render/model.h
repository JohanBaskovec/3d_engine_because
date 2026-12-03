#ifndef ENGINE_MODEL_H
#define ENGINE_MODEL_H

#include "math/vmath.h"
#include "render/gpu_resources.h"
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
extern const VkVertexInputBindingDescription k_vertex_binding;
extern const VkVertexInputAttributeDescription k_vertex_attributes[VERTEX_ATTRIBUTE_COUNT];

typedef enum AlphaMode {
    ALPHA_MODE_OPAQUE, /* alpha ignored */
    ALPHA_MODE_MASK,   /* pixels below alpha_cutoff are discarded (foliage, fences) */
    ALPHA_MODE_BLEND,  /* alpha blended, drawn after opaque geometry */
} AlphaMode;

/* The textures of a glTF-style metallic-roughness material, in descriptor binding order. */
typedef enum MaterialTextureSlot {
    MATERIAL_TEXTURE_BASE_COLOR,         /* sRGB: rgb colour, a = alpha */
    MATERIAL_TEXTURE_METALLIC_ROUGHNESS, /* linear: g = roughness, b = metallic */
    MATERIAL_TEXTURE_NORMAL,             /* linear: tangent-space normal */
    MATERIAL_TEXTURE_OCCLUSION,          /* linear: r = ambient occlusion */
    MATERIAL_TEXTURE_EMISSIVE,           /* sRGB: emitted colour */
    MATERIAL_TEXTURE_COUNT
} MaterialTextureSlot;

typedef struct MaterialTexture {
    int32_t index; /* into the builder's textures, or -1 for none */
    VkSamplerAddressMode wrap_u;
    VkSamplerAddressMode wrap_v;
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
} MaterialDesc;

/* glTF defaults: white, fully metallic and fully rough, no textures. */
MaterialDesc material_desc_default(void);

/* GPU-side material, ready to bind. */
typedef struct Material {
    VkDescriptorSet set;
    AlphaMode alpha_mode;
    bool double_sided;
} Material;

/* A range of the model's index buffer drawn with one material. */
typedef struct Primitive {
    uint32_t first_index;
    uint32_t index_count;
    int32_t vertex_offset;
    uint32_t material;
    Vec3 bounds_min, bounds_max; /* local space */
} Primitive;

/* One primitive placed in the model by a node transform. */
typedef struct ModelDraw {
    Mat4 transform;
    uint32_t primitive;
} ModelDraw;

typedef struct Model {
    GpuBuffer vertex_buffer;
    GpuBuffer index_buffer;

    Primitive* primitives;
    uint32_t primitive_count;
    ModelDraw* draws;
    uint32_t draw_count;
    Material* materials;
    uint32_t material_count;
    Texture* textures;
    uint32_t texture_count;

    GpuBuffer material_buffer; /* MaterialData for every material, one aligned slot each */
    VkDescriptorPool descriptor_pool;

    Vec3 bounds_min, bounds_max; /* model space, over all draws */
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
    MaterialDesc* materials;
    uint32_t material_count, material_capacity;
    Texture* textures;
    uint32_t texture_count, texture_capacity;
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
void model_builder_add_draw(ModelBuilder* b, uint32_t primitive, Mat4 transform);

/* Uploads everything to the GPU. The builder is left empty but must still be freed. */
void model_builder_finish(ModelBuilder* b, struct Renderer* r, Model* out);

void model_destroy(struct Renderer* r, Model* model);

#endif
