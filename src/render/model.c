#include "render/model.h"

#include <float.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "core/array.h"
#include "core/log.h"
#include "render/renderer.h"

const VkVertexInputBindingDescription k_vertex_binding = {
    .binding = 0,
    .stride = sizeof(Vertex),
    .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
};

const VkVertexInputAttributeDescription k_vertex_attributes[VERTEX_ATTRIBUTE_COUNT] = {
    {.location = 0, .binding = 0, .format = VK_FORMAT_R32G32B32_SFLOAT, .offset = offsetof(Vertex, position)},
    {.location = 1, .binding = 0, .format = VK_FORMAT_R32G32B32_SFLOAT, .offset = offsetof(Vertex, normal)},
    {.location = 2, .binding = 0, .format = VK_FORMAT_R32G32_SFLOAT, .offset = offsetof(Vertex, uv)},
    {.location = 3, .binding = 0, .format = VK_FORMAT_R32G32B32A32_SFLOAT, .offset = offsetof(Vertex, color)},
    {.location = 4, .binding = 0, .format = VK_FORMAT_R32G32B32A32_SFLOAT, .offset = offsetof(Vertex, tangent)},
};

/* Matches `MaterialData` in material.glsl (std140). */
typedef struct MaterialData {
    Vec4 base_color_factor;
    Vec4 emissive_factor; /* rgb */
    Vec4 pbr;             /* x: metallic, y: roughness, z: normal scale, w: occlusion strength */
    float alpha_cutoff;   /* 0 disables alpha testing */
    uint32_t flags;       /* MATERIAL_FLAG_* */
    float f0;             /* a dielectric's reflectance at normal incidence, from the IOR */
    float ior;
    Vec4 clearcoat;       /* x: factor, y: roughness */
    Vec4 sheen;           /* rgb: colour, a: roughness */
    Vec4 transmission;    /* x: factor, y: thickness, z: 1 / attenuation distance (0: none) */
    Vec4 attenuation;     /* rgb: attenuation colour */
    Vec4 iridescence;     /* x: factor, y: film IOR, z, w: thickness range (nm) */
    Vec4 anisotropy;      /* x: strength, y, z: cos and sin of the rotation */
    /* Per texture slot, the two rows of its KHR_texture_transform. */
    Vec4 uv_transform[MATERIAL_TEXTURE_COUNT * 2];
} MaterialData;

#define MATERIAL_FLAG_NORMAL_MAP 1u
#define MATERIAL_FLAG_BLEND 2u /* alpha-blended: not in the depth prepass, so no ambient occlusion */
#define MATERIAL_FLAG_CLEARCOAT 4u
#define MATERIAL_FLAG_SHEEN 8u
#define MATERIAL_FLAG_TRANSMISSION 16u
#define MATERIAL_FLAG_CLEARCOAT_NORMAL_MAP 32u
#define MATERIAL_FLAG_IRIDESCENCE 64u
#define MATERIAL_FLAG_IRIDESCENCE_MAPS_RG 128u /* its maps in the layers texture's r and g */
#define MATERIAL_FLAG_IRIDESCENCE_MAPS_BA 256u /* ...or b and a */
#define MATERIAL_FLAG_ANISOTROPY 512u
#define MATERIAL_FLAG_ANISOTROPY_MAP 1024u     /* its map in the sheen slot */

MaterialDesc material_desc_default(void) {
    MaterialDesc desc = {
        .base_color_factor = {1.0f, 1.0f, 1.0f, 1.0f},
        .metallic_factor = 1.0f,
        .roughness_factor = 1.0f,
        .emissive_factor = {0.0f, 0.0f, 0.0f},
        .normal_scale = 1.0f,
        .occlusion_strength = 1.0f,
        .alpha_mode = ALPHA_MODE_OPAQUE,
        .alpha_cutoff = 0.5f,
        .double_sided = false,
        .ior = 1.5f,
        .attenuation_color = {1.0f, 1.0f, 1.0f},
    };
    for (int i = 0; i < MATERIAL_TEXTURE_COUNT; ++i) desc.textures[i] = material_texture_none();
    return desc;
}

MaterialTexture material_texture_none(void) {
    return (MaterialTexture){
        .index = -1,
        .wrap_u = VK_SAMPLER_ADDRESS_MODE_REPEAT,
        .wrap_v = VK_SAMPLER_ADDRESS_MODE_REPEAT,
        .uv_transform = {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}},
    };
}

/* ---------------------------------------------------------------------------
 * Builder
 * ------------------------------------------------------------------------- */

/* Grows a dynamic array so it can hold `needed` elements. */
static void* grow(void* data, uint32_t* capacity, uint32_t needed, size_t elem_size) {
    if (needed <= *capacity) return data;
    uint32_t new_capacity = *capacity ? *capacity : 16;
    while (new_capacity < needed) new_capacity *= 2;
    void* p = realloc(data, elem_size * new_capacity);
    if (!p) FATAL("Out of memory");
    *capacity = new_capacity;
    return p;
}

#define GROW(arr, count, cap, extra) ((arr) = grow((arr), &(cap), (count) + (extra), sizeof(*(arr))))

void model_builder_init(ModelBuilder* b) { memset(b, 0, sizeof(*b)); }

void model_builder_free(ModelBuilder* b, GpuContext* ctx) {
    for (uint32_t i = 0; i < b->texture_count; ++i) texture_destroy(ctx, &b->textures[i]);
    free(b->vertices);
    free(b->indices);
    free(b->primitives);
    free(b->draws);
    free(b->lights);
    free(b->materials);
    free(b->textures);
    free(b->skin_vertices);
    free(b->morph_deltas);
    free(b->morph_target_min);
    free(b->morph_target_max);
    memset(b, 0, sizeof(*b));
}

uint32_t model_builder_add_texture(ModelBuilder* b, Texture texture) {
    GROW(b->textures, b->texture_count, b->texture_capacity, 1);
    b->textures[b->texture_count] = texture;
    return b->texture_count++;
}

uint32_t model_builder_add_material(ModelBuilder* b, const MaterialDesc* desc) {
    GROW(b->materials, b->material_count, b->material_capacity, 1);
    b->materials[b->material_count] = *desc;
    return b->material_count++;
}

uint32_t model_builder_add_primitive(ModelBuilder* b, const Vertex* vertices, uint32_t vertex_count,
                                     const uint32_t* indices, uint32_t index_count, uint32_t material) {
    GROW(b->vertices, b->vertex_count, b->vertex_capacity, vertex_count);
    GROW(b->indices, b->index_count, b->index_capacity, index_count);
    GROW(b->primitives, b->primitive_count, b->primitive_capacity, 1);

    Primitive* p = &b->primitives[b->primitive_count];
    p->first_index = b->index_count;
    p->index_count = index_count;
    p->vertex_offset = (int32_t)b->vertex_count;
    p->vertex_count = vertex_count;
    p->first_skin_vertex = -1;
    p->morph_target_count = 0;
    p->first_morph_delta = 0;
    p->first_morph_target = 0;
    p->material = material;
    p->bounds_min = vec3(FLT_MAX, FLT_MAX, FLT_MAX);
    p->bounds_max = vec3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
    for (uint32_t i = 0; i < vertex_count; ++i) {
        const float* pos = vertices[i].position;
        p->bounds_min = vec3(fminf(p->bounds_min.x, pos[0]), fminf(p->bounds_min.y, pos[1]),
                             fminf(p->bounds_min.z, pos[2]));
        p->bounds_max = vec3(fmaxf(p->bounds_max.x, pos[0]), fmaxf(p->bounds_max.y, pos[1]),
                             fmaxf(p->bounds_max.z, pos[2]));
    }

    memcpy(b->vertices + b->vertex_count, vertices, sizeof(Vertex) * vertex_count);
    memcpy(b->indices + b->index_count, indices, sizeof(uint32_t) * index_count);
    b->vertex_count += vertex_count;
    b->index_count += index_count;
    return b->primitive_count++;
}

uint32_t model_builder_add_skinned_primitive(ModelBuilder* b, const Vertex* vertices, const SkinVertex* skin,
                                             uint32_t vertex_count, const uint32_t* indices, uint32_t index_count,
                                             uint32_t material) {
    uint32_t prim = model_builder_add_primitive(b, vertices, vertex_count, indices, index_count, material);
    GROW(b->skin_vertices, b->skin_vertex_count, b->skin_vertex_capacity, vertex_count);
    memcpy(b->skin_vertices + b->skin_vertex_count, skin, sizeof(SkinVertex) * vertex_count);
    b->primitives[prim].first_skin_vertex = (int32_t)b->skin_vertex_count;
    b->skin_vertex_count += vertex_count;
    return prim;
}

void model_builder_add_morph_targets(ModelBuilder* b, uint32_t primitive, const MorphDelta* deltas,
                                     uint32_t target_count) {
    Primitive* p = &b->primitives[primitive];
    uint32_t n = p->vertex_count * target_count;
    if (n == 0) return;
    GROW(b->morph_deltas, b->morph_delta_count, b->morph_delta_capacity, n);
    memcpy(b->morph_deltas + b->morph_delta_count, deltas, sizeof(MorphDelta) * n);
    p->morph_target_count = target_count;
    p->first_morph_delta = b->morph_delta_count;
    b->morph_delta_count += n;

    /* Each target's box of position deltas, for bounding the morphed shape. */
    uint32_t capacity = b->morph_target_capacity;
    b->morph_target_min = grow(b->morph_target_min, &capacity, b->morph_target_count + target_count, sizeof(Vec3));
    capacity = b->morph_target_capacity;
    b->morph_target_max = grow(b->morph_target_max, &capacity, b->morph_target_count + target_count, sizeof(Vec3));
    b->morph_target_capacity = capacity;
    p->first_morph_target = b->morph_target_count;
    for (uint32_t t = 0; t < target_count; ++t) {
        Vec3 lo = vec3(FLT_MAX, FLT_MAX, FLT_MAX), hi = vec3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
        for (uint32_t v = 0; v < p->vertex_count; ++v) {
            const float* d = deltas[v * target_count + t].position;
            lo = vec3(fminf(lo.x, d[0]), fminf(lo.y, d[1]), fminf(lo.z, d[2]));
            hi = vec3(fmaxf(hi.x, d[0]), fmaxf(hi.y, d[1]), fmaxf(hi.z, d[2]));
        }
        b->morph_target_min[b->morph_target_count + t] = lo;
        b->morph_target_max[b->morph_target_count + t] = hi;
    }
    b->morph_target_count += target_count;
}

void model_builder_add_light(ModelBuilder* b, const Light* light, Mat4 transform, uint32_t node) {
    GROW(b->lights, b->light_count, b->light_capacity, 1);
    b->lights[b->light_count++] = (ModelLight){.light = *light, .transform = transform, .node = node};
}

void model_builder_add_node_draw(ModelBuilder* b, uint32_t primitive, Mat4 transform, uint32_t node, int32_t skin) {
    GROW(b->draws, b->draw_count, b->draw_capacity, 1);
    b->draws[b->draw_count++] = (ModelDraw){.transform = transform, .primitive = primitive, .node = node, .skin = skin};
}

void model_builder_add_draw(ModelBuilder* b, uint32_t primitive, Mat4 transform) {
    model_builder_add_node_draw(b, primitive, transform, MODEL_NO_NODE, -1);
}

/* ---------------------------------------------------------------------------
 * Upload
 * ------------------------------------------------------------------------- */

static void compute_bounds(Model* m) {
    m->bounds_min = vec3(FLT_MAX, FLT_MAX, FLT_MAX);
    m->bounds_max = vec3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
    for (uint32_t d = 0; d < m->draw_count; ++d) {
        const Primitive* p = &m->primitives[m->draws[d].primitive];
        /* Transform the 8 corners of the primitive's box into model space. */
        for (int c = 0; c < 8; ++c) {
            Vec4 corner = {c & 1 ? p->bounds_max.x : p->bounds_min.x, c & 2 ? p->bounds_max.y : p->bounds_min.y,
                           c & 4 ? p->bounds_max.z : p->bounds_min.z, 1.0f};
            Vec4 w = mat4_mul_vec4(m->draws[d].transform, corner);
            m->bounds_min = vec3(fminf(m->bounds_min.x, w.x), fminf(m->bounds_min.y, w.y), fminf(m->bounds_min.z, w.z));
            m->bounds_max = vec3(fmaxf(m->bounds_max.x, w.x), fmaxf(m->bounds_max.y, w.y), fmaxf(m->bounds_max.z, w.z));
        }
    }
    if (m->draw_count == 0) m->bounds_min = m->bounds_max = vec3(0.0f, 0.0f, 0.0f);
}

/* The skinning compute shader's inputs: the vertex buffer and the joints and
 * weights (see skinning.h). Allocated from the model's descriptor pool. */
static void create_skin_set(Model* m, Renderer* r) {
    VkDescriptorSetAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = m->descriptor_pool,
        .descriptorSetCount = 1,
        .pSetLayouts = &r->skinning.model_set_layout,
    };
    VK_CHECK(vkAllocateDescriptorSets(r->ctx.device, &alloc, &m->skin_set));
    /* A model may have only one of skins and morph targets; the vertex buffer
     * stands in for the missing one (the shader won't read it). */
    VkBuffer vertices = m->vertex_buffer.handle;
    VkDescriptorBufferInfo infos[3] = {
        {.buffer = vertices, .range = VK_WHOLE_SIZE},
        {.buffer = m->skin_buffer.handle ? m->skin_buffer.handle : vertices, .range = VK_WHOLE_SIZE},
        {.buffer = m->morph_buffer.handle ? m->morph_buffer.handle : vertices, .range = VK_WHOLE_SIZE},
    };
    VkWriteDescriptorSet writes[3];
    for (uint32_t i = 0; i < 3; ++i) {
        writes[i] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = m->skin_set,
            .dstBinding = i,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pBufferInfo = &infos[i],
        };
    }
    vkUpdateDescriptorSets(r->ctx.device, 3, writes, 0, NULL);
}

/* The space each material's MaterialData takes in the buffer: a multiple of
 * minUniformBufferOffsetAlignment. */
static VkDeviceSize material_stride(const GpuContext* ctx) {
    VkDeviceSize align = ctx->properties.limits.minUniformBufferOffsetAlignment;
    return (sizeof(MaterialData) + align - 1) & ~(align - 1);
}

/* Points a material's set at its textures and its MaterialData. */
static void write_material_set(const Model* m, Renderer* r, const Material* mat, VkDescriptorSet set) {
    /* Bindings 0..4: one texture per slot. Missing ones get a neutral
     * default: white (multiplies factors by 1) or a flat normal map. */
    VkDescriptorImageInfo image_infos[MATERIAL_TEXTURE_COUNT];
    VkWriteDescriptorSet writes[MATERIAL_TEXTURE_COUNT + 1];
    for (uint32_t slot = 0; slot < MATERIAL_TEXTURE_COUNT; ++slot) {
        const Texture* fallback = slot == MATERIAL_TEXTURE_NORMAL ? &r->flat_normal_texture : &r->white_texture;
        const Texture* tex = mat->textures[slot] >= 0 ? &m->textures[mat->textures[slot]] : fallback;
        image_infos[slot] = (VkDescriptorImageInfo){
            .sampler = mat->samplers[slot],
            .imageView = tex->image.view,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };
        writes[slot] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = set,
            .dstBinding = slot,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &image_infos[slot],
        };
    }
    /* Binding 5: the material's MaterialData slot. */
    VkDescriptorBufferInfo buffer_info = {
        .buffer = m->material_buffer.handle,
        .offset = material_stride(&r->ctx) * mat->index,
        .range = sizeof(MaterialData),
    };
    writes[MATERIAL_TEXTURE_COUNT] = (VkWriteDescriptorSet){
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = set,
        .dstBinding = MATERIAL_TEXTURE_COUNT,
        .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
        .pBufferInfo = &buffer_info,
    };
    vkUpdateDescriptorSets(r->ctx.device, MATERIAL_TEXTURE_COUNT + 1, writes, 0, NULL);
}

static void create_materials(Model* m, ModelBuilder* b, Renderer* r) {
    GpuContext* ctx = &r->ctx;
    m->material_count = b->material_count;
    if (m->material_count == 0) return;
    m->materials = calloc(m->material_count, sizeof(Material));

    /* All MaterialData live in one buffer, a slot each. */
    VkDeviceSize stride = material_stride(ctx);
    gpu_buffer_create(ctx, stride * m->material_count, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      &m->material_buffer);

    /* One set per material (two while textures are compressed in the
     * background, see Material.spare), plus the skinning set. */
    bool spares = false;
    for (uint32_t i = 0; i < m->texture_count; ++i) spares = spares || m->textures[i].job;
    uint32_t material_sets = m->material_count * (spares ? 2u : 1u);
    VkDescriptorPoolSize sizes[3] = {
        {.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = material_sets * MATERIAL_TEXTURE_COUNT},
        {.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = material_sets},
        {.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 3},
    };
    VkDescriptorPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = material_sets + 1,
        .poolSizeCount = (uint32_t)ARRAY_COUNT(sizes),
        .pPoolSizes = sizes,
    };
    VK_CHECK(vkCreateDescriptorPool(ctx->device, &pool_info, NULL, &m->descriptor_pool));

    for (uint32_t i = 0; i < m->material_count; ++i) {
        const MaterialDesc* desc = &b->materials[i];
        Material* mat = &m->materials[i];
        mat->alpha_mode = desc->alpha_mode;
        mat->double_sided = desc->double_sided;
        mat->transmissive = desc->transmission > 0.0f;

        bool has_normal_map = desc->textures[MATERIAL_TEXTURE_NORMAL].index >= 0 &&
                              (uint32_t)desc->textures[MATERIAL_TEXTURE_NORMAL].index < m->texture_count;
        bool sheen = desc->sheen_color.x > 0.0f || desc->sheen_color.y > 0.0f || desc->sheen_color.z > 0.0f;
        /* Reflectance at normal incidence for an interface between air and
         * a material with this index of refraction (Fresnel's equations):
         * ((n - 1) / (n + 1))^2, 0.04 for n = 1.5. Worked out in double so
         * the default lands exactly on 0.04f. */
        double ratio = ((double)desc->ior - 1.0) / ((double)desc->ior + 1.0);
        MaterialData data = {
            .base_color_factor = desc->base_color_factor,
            .emissive_factor = vec4_from_vec3(desc->emissive_factor, 0.0f),
            .pbr = {desc->metallic_factor, desc->roughness_factor, desc->normal_scale, desc->occlusion_strength},
            .alpha_cutoff = desc->alpha_mode == ALPHA_MODE_MASK ? desc->alpha_cutoff : 0.0f,
            .flags = (has_normal_map ? MATERIAL_FLAG_NORMAL_MAP : 0u) |
                     (desc->alpha_mode == ALPHA_MODE_BLEND ? MATERIAL_FLAG_BLEND : 0u) |
                     (desc->clearcoat > 0.0f ? MATERIAL_FLAG_CLEARCOAT : 0u) | (sheen ? MATERIAL_FLAG_SHEEN : 0u) |
                     (mat->transmissive ? MATERIAL_FLAG_TRANSMISSION : 0u) |
                     (desc->clearcoat_normal_map && has_normal_map ? MATERIAL_FLAG_CLEARCOAT_NORMAL_MAP : 0u) |
                     (desc->iridescence > 0.0f ? MATERIAL_FLAG_IRIDESCENCE : 0u) |
                     (desc->iridescence > 0.0f && desc->iridescence_maps == 1 ? MATERIAL_FLAG_IRIDESCENCE_MAPS_RG : 0u) |
                     (desc->iridescence > 0.0f && desc->iridescence_maps == 2 ? MATERIAL_FLAG_IRIDESCENCE_MAPS_BA : 0u) |
                     (desc->anisotropy > 0.0f ? MATERIAL_FLAG_ANISOTROPY : 0u) |
                     (desc->anisotropy > 0.0f && desc->anisotropy_map && !sheen ? MATERIAL_FLAG_ANISOTROPY_MAP : 0u),
            .f0 = (float)(ratio * ratio),
            .ior = desc->ior,
            .clearcoat = {desc->clearcoat, desc->clearcoat_roughness, 0.0f, 0.0f},
            .sheen = vec4_from_vec3(desc->sheen_color, desc->sheen_roughness),
            .transmission = {desc->transmission, desc->thickness,
                             desc->attenuation_distance > 0.0f ? 1.0f / desc->attenuation_distance : 0.0f, 0.0f},
            .attenuation = vec4_from_vec3(desc->attenuation_color, 0.0f),
            .iridescence = {desc->iridescence, desc->iridescence_ior, desc->iridescence_thickness_min,
                            desc->iridescence_thickness_max},
            .anisotropy = {desc->anisotropy, cosf(desc->anisotropy_rotation), sinf(desc->anisotropy_rotation), 0.0f},
        };
        mat->extensions = (data.flags & (MATERIAL_FLAG_CLEARCOAT | MATERIAL_FLAG_SHEEN | MATERIAL_FLAG_TRANSMISSION |
                                         MATERIAL_FLAG_IRIDESCENCE | MATERIAL_FLAG_ANISOTROPY)) != 0u;
        for (uint32_t slot = 0; slot < MATERIAL_TEXTURE_COUNT; ++slot) {
            const float(*t)[3] = desc->textures[slot].uv_transform;
            data.uv_transform[slot * 2] = vec4(t[0][0], t[0][1], t[0][2], 0.0f);
            data.uv_transform[slot * 2 + 1] = vec4(t[1][0], t[1][1], t[1][2], 0.0f);
            bool identity = t[0][0] == 1.0f && t[0][1] == 0.0f && t[0][2] == 0.0f && t[1][0] == 0.0f &&
                            t[1][1] == 1.0f && t[1][2] == 0.0f;
            if (!identity) mat->extensions = true;
        }
        memcpy((char*)m->material_buffer.mapped + stride * i, &data, sizeof(data));

        mat->index = i;
        for (uint32_t slot = 0; slot < MATERIAL_TEXTURE_COUNT; ++slot) {
            const MaterialTexture* mt = &desc->textures[slot];
            bool has_texture = mt->index >= 0 && (uint32_t)mt->index < m->texture_count;
            mat->textures[slot] = has_texture ? mt->index : -1;
            mat->samplers[slot] = renderer_get_sampler(r, mt->wrap_u, mt->wrap_v);
        }
        VkDescriptorSetLayout layouts[2] = {r->material_set_layout, r->material_set_layout};
        VkDescriptorSet sets[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
        VkDescriptorSetAllocateInfo alloc = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = m->descriptor_pool,
            .descriptorSetCount = spares ? 2 : 1,
            .pSetLayouts = layouts,
        };
        VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, sets));
        mat->set = sets[0];
        mat->spare = sets[1];
        write_material_set(m, r, mat, mat->set);
    }
}

void model_texture_replaced(Renderer* r, const Model* m, uint32_t texture, uint64_t frame) {
    for (uint32_t i = 0; i < m->material_count; ++i) {
        Material* mat = &m->materials[i];
        bool uses = false;
        for (uint32_t slot = 0; slot < MATERIAL_TEXTURE_COUNT; ++slot) uses = uses || mat->textures[slot] == (int32_t)texture;
        if (!uses || !mat->spare) continue;
        /* Rewritten in this frame already: nothing recorded so far uses it.
         * Otherwise the spare set, which no frame recorded since the last
         * trade uses: those before it have finished, as a trade happens at
         * most once a frame and a frame waits for the one FRAMES_IN_FLIGHT
         * before it. */
        if (mat->set_frame != frame) {
            VkDescriptorSet old = mat->set;
            mat->set = mat->spare;
            mat->spare = old;
            mat->set_frame = frame;
        }
        write_material_set(m, r, mat, mat->set);
    }
}

void model_builder_finish(ModelBuilder* b, Renderer* r, Model* out) {
    GpuContext* ctx = &r->ctx;
    memset(out, 0, sizeof(*out));

    /* Every primitive needs a valid material; add a default one if needed. */
    for (uint32_t i = 0; i < b->primitive_count; ++i) {
        if (b->primitives[i].material >= b->material_count) {
            MaterialDesc def = material_desc_default();
            uint32_t def_index = model_builder_add_material(b, &def);
            for (uint32_t j = i; j < b->primitive_count; ++j) {
                if (b->primitives[j].material >= def_index) b->primitives[j].material = def_index;
            }
            break;
        }
    }

    /* Skinned or morphed vertices are deformed by a compute shader, which
     * reads the vertex buffer. */
    bool deformable = b->skin_vertex_count > 0 || b->morph_delta_count > 0;
    if (b->vertex_count > 0 && b->index_count > 0) {
        gpu_buffer_create_device_local(
            ctx, b->vertices, sizeof(Vertex) * b->vertex_count,
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | (deformable ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT : 0),
            &out->vertex_buffer);
        gpu_buffer_create_device_local(ctx, b->indices, sizeof(uint32_t) * b->index_count,
                                       VK_BUFFER_USAGE_INDEX_BUFFER_BIT, &out->index_buffer);
    } else {
        deformable = false;
    }
    if (deformable && b->skin_vertex_count > 0) {
        gpu_buffer_create_device_local(ctx, b->skin_vertices, sizeof(SkinVertex) * b->skin_vertex_count,
                                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &out->skin_buffer);
    }
    if (deformable && b->morph_delta_count > 0) {
        gpu_buffer_create_device_local(ctx, b->morph_deltas, sizeof(MorphDelta) * b->morph_delta_count,
                                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &out->morph_buffer);
    }
    out->morph_target_min = b->morph_target_min;
    out->morph_target_max = b->morph_target_max;
    out->morph_target_count = b->morph_target_count;
    b->morph_target_min = b->morph_target_max = NULL;
    b->morph_target_count = b->morph_target_capacity = 0;

    /* Hand the arrays over to the model instead of copying them. */
    out->primitives = b->primitives;
    out->primitive_count = b->primitive_count;
    out->draws = b->draws;
    out->draw_count = b->draw_count;
    out->lights = b->lights;
    out->light_count = b->light_count;
    b->lights = NULL;
    b->light_count = b->light_capacity = 0;
    out->textures = b->textures;
    out->texture_count = b->texture_count;
    b->primitives = NULL;
    b->draws = NULL;
    b->textures = NULL;
    b->primitive_count = b->draw_count = b->texture_count = 0;
    b->primitive_capacity = b->draw_capacity = b->texture_capacity = 0;

    if (b->keep_geometry && b->vertex_count > 0) {
        out->cpu_positions = malloc(sizeof(Vec3) * b->vertex_count);
        if (!out->cpu_positions) FATAL("Out of memory");
        for (uint32_t i = 0; i < b->vertex_count; ++i) {
            out->cpu_positions[i] = vec3(b->vertices[i].position[0], b->vertices[i].position[1],
                                         b->vertices[i].position[2]);
        }
        out->cpu_vertex_count = b->vertex_count;
        out->cpu_indices = b->indices;
        out->cpu_index_count = b->index_count;
        b->indices = NULL;
        b->index_count = b->index_capacity = 0;
    }

    create_materials(out, b, r);
    if (deformable && out->descriptor_pool) create_skin_set(out, r);
    compute_bounds(out);
}

void model_destroy(Renderer* r, Model* m) {
    GpuContext* ctx = &r->ctx;
    renderer_forget_previous_draws(r);
    /* A model loaded next may get this one's buffers and addresses: a
     * cached shadow layer could take its draws for the old ones. */
    renderer_forget_cached_shadows(r);
    if (m->vertex_buffer.handle) gpu_buffer_destroy(ctx, &m->vertex_buffer);
    if (m->index_buffer.handle) gpu_buffer_destroy(ctx, &m->index_buffer);
    if (m->material_buffer.handle) gpu_buffer_destroy(ctx, &m->material_buffer);
    if (m->skin_buffer.handle) gpu_buffer_destroy(ctx, &m->skin_buffer);
    if (m->morph_buffer.handle) gpu_buffer_destroy(ctx, &m->morph_buffer);
    if (m->descriptor_pool) vkDestroyDescriptorPool(ctx->device, m->descriptor_pool, NULL);
    for (uint32_t i = 0; i < m->texture_count; ++i) texture_destroy(ctx, &m->textures[i]);
    free(m->textures);
    free(m->materials);
    free(m->primitives);
    free(m->draws);
    free(m->lights);
    free(m->nodes);
    free(m->skins);
    free(m->joint_nodes);
    free(m->inverse_bind_matrices);
    free(m->joint_bounds_min);
    free(m->joint_bounds_max);
    free(m->rest_weights);
    free(m->morph_target_min);
    free(m->morph_target_max);
    free(m->cpu_positions);
    free(m->cpu_indices);
    for (uint32_t a = 0; a < m->animation_count; ++a) {
        for (uint32_t s = 0; s < m->animations[a].sampler_count; ++s) {
            free(m->animations[a].samplers[s].times);
            free(m->animations[a].samplers[s].values);
        }
        free(m->animations[a].samplers);
        free(m->animations[a].channels);
    }
    free(m->animations);
    memset(m, 0, sizeof(*m));
}
