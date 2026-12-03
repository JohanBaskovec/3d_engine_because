#include "render/gltf_loader.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "cgltf/cgltf.h"
#include "core/file.h"
#include "core/log.h"
#include "render/geometry.h"
#include "render/renderer.h"

typedef struct LoadContext {
    Renderer* r;
    const char* path;
    cgltf_data* data;
    ModelBuilder builder;
    /* cgltf image index -> builder texture index (-1 = not loaded / failed),
     * separately for sRGB [1] and linear [0] use of the same image. */
    int32_t* image_textures[2];
    bool* image_attempted[2];
    uint32_t* mesh_first_prim;  /* cgltf mesh index -> first builder primitive */
    uint32_t* mesh_prim_count;
} LoadContext;

/* ---------------------------------------------------------------------------
 * Images
 * ------------------------------------------------------------------------- */

/* Joins the directory of `base_file` with a relative `uri`. Caller frees. */
static char* resolve_relative_path(const char* base_file, const char* uri) {
    const char* slash = strrchr(base_file, '/');
#ifdef _WIN32
    const char* backslash = strrchr(base_file, '\\');
    if (backslash && (!slash || backslash > slash)) slash = backslash;
#endif
    size_t dir_len = slash ? (size_t)(slash - base_file) + 1 : 0;
    size_t uri_len = strlen(uri);
    char* out = malloc(dir_len + uri_len + 1);
    if (!out) FATAL("Out of memory");
    memcpy(out, base_file, dir_len);
    memcpy(out + dir_len, uri, uri_len + 1);
    cgltf_decode_uri(out + dir_len); /* "my%20texture.png" -> "my texture.png" */
    return out;
}

static bool load_image(LoadContext* lc, const cgltf_image* image, bool srgb, Texture* out) {
    GpuContext* ctx = &lc->r->ctx;

    /* Embedded in a buffer (typical for .glb). */
    if (image->buffer_view) {
        const cgltf_buffer_view* view = image->buffer_view;
        if (!view->buffer->data) return false;
        const uint8_t* bytes = (const uint8_t*)view->buffer->data + view->offset;
        return texture_load_from_memory(ctx, bytes, view->size, srgb, out);
    }
    if (!image->uri) return false;

    /* Embedded as a base64 data URI. */
    if (strncmp(image->uri, "data:", 5) == 0) {
        const char* comma = strstr(image->uri, ";base64,");
        if (!comma) return false;
        const char* b64 = comma + 8;
        size_t b64_len = strlen(b64);
        size_t padding = (b64_len > 0 && b64[b64_len - 1] == '=') + (b64_len > 1 && b64[b64_len - 2] == '=');
        size_t size = b64_len / 4 * 3 - padding;
        void* bytes = NULL;
        cgltf_options options = {0};
        if (cgltf_load_buffer_base64(&options, size, b64, &bytes) != cgltf_result_success) return false;
        bool ok = texture_load_from_memory(ctx, bytes, size, srgb, out);
        free(bytes);
        return ok;
    }

    /* A file next to the .gltf. */
    char* file_path = resolve_relative_path(lc->path, image->uri);
    bool ok = texture_load_from_file(ctx, file_path, srgb, out);
    free(file_path);
    return ok;
}

static VkSamplerAddressMode to_vk_wrap(cgltf_wrap_mode mode) {
    switch (mode) {
        case cgltf_wrap_mode_clamp_to_edge: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case cgltf_wrap_mode_mirrored_repeat: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

/* Resolves a glTF texture reference into a MaterialTexture, loading the image
 * on first use. Colour textures must be sRGB, data textures linear; the same
 * image used both ways is loaded twice. */
static MaterialTexture texture_for_view(LoadContext* lc, const cgltf_texture_view* view, bool srgb) {
    MaterialTexture mt = {
        .index = -1,
        .wrap_u = VK_SAMPLER_ADDRESS_MODE_REPEAT,
        .wrap_v = VK_SAMPLER_ADDRESS_MODE_REPEAT,
    };
    if (!view->texture) return mt;
    const cgltf_texture* tex = view->texture;
    if (!tex->image) {
        LOG_WARN("Texture '%s' uses an unsupported image format (KTX2/WebP); ignoring it",
                 tex->name ? tex->name : "?");
        return mt;
    }
    if (view->texcoord != 0) LOG_WARN("Only TEXCOORD_0 is supported; a texture asks for TEXCOORD_%d", view->texcoord);
    if (tex->sampler) {
        mt.wrap_u = to_vk_wrap(tex->sampler->wrap_s);
        mt.wrap_v = to_vk_wrap(tex->sampler->wrap_t);
    }

    cgltf_size image_index = cgltf_image_index(lc->data, tex->image);
    int space = srgb ? 1 : 0;
    if (!lc->image_attempted[space][image_index]) {
        lc->image_attempted[space][image_index] = true;
        Texture texture;
        if (load_image(lc, tex->image, srgb, &texture)) {
            lc->image_textures[space][image_index] = (int32_t)model_builder_add_texture(&lc->builder, texture);
        } else {
            LOG_WARN("Could not load image %zu ('%s')", (size_t)image_index,
                     tex->image->uri ? tex->image->uri : tex->image->name ? tex->image->name : "embedded");
        }
    }
    mt.index = lc->image_textures[space][image_index];
    return mt;
}

/* ---------------------------------------------------------------------------
 * Materials
 * ------------------------------------------------------------------------- */

static void load_materials(LoadContext* lc) {
    const cgltf_data* data = lc->data;
    for (cgltf_size i = 0; i < data->materials_count; ++i) {
        const cgltf_material* m = &data->materials[i];
        MaterialDesc desc = material_desc_default();
        MaterialTexture* tex = desc.textures;

        if (m->has_pbr_metallic_roughness) {
            const cgltf_pbr_metallic_roughness* pbr = &m->pbr_metallic_roughness;
            const float* f = pbr->base_color_factor;
            desc.base_color_factor = vec4(f[0], f[1], f[2], f[3]);
            desc.metallic_factor = pbr->metallic_factor;
            desc.roughness_factor = pbr->roughness_factor;
            tex[MATERIAL_TEXTURE_BASE_COLOR] = texture_for_view(lc, &pbr->base_color_texture, true);
            tex[MATERIAL_TEXTURE_METALLIC_ROUGHNESS] = texture_for_view(lc, &pbr->metallic_roughness_texture, false);
        } else if (m->has_pbr_specular_glossiness) {
            /* Older workflow: approximate it as a non-metal whose roughness
             * comes from glossiness. (The specular-glossiness texture is ignored.) */
            const cgltf_pbr_specular_glossiness* sg = &m->pbr_specular_glossiness;
            const float* f = sg->diffuse_factor;
            desc.base_color_factor = vec4(f[0], f[1], f[2], f[3]);
            desc.metallic_factor = 0.0f;
            desc.roughness_factor = 1.0f - sg->glossiness_factor;
            tex[MATERIAL_TEXTURE_BASE_COLOR] = texture_for_view(lc, &sg->diffuse_texture, true);
        }

        tex[MATERIAL_TEXTURE_NORMAL] = texture_for_view(lc, &m->normal_texture, false);
        desc.normal_scale = m->normal_texture.scale;
        tex[MATERIAL_TEXTURE_OCCLUSION] = texture_for_view(lc, &m->occlusion_texture, false);
        desc.occlusion_strength = m->occlusion_texture.scale; /* cgltf stores strength in `scale` */
        tex[MATERIAL_TEXTURE_EMISSIVE] = texture_for_view(lc, &m->emissive_texture, true);
        float emissive_strength = m->has_emissive_strength ? m->emissive_strength.emissive_strength : 1.0f;
        desc.emissive_factor = vec3_scale(vec3(m->emissive_factor[0], m->emissive_factor[1], m->emissive_factor[2]),
                                          emissive_strength);

        switch (m->alpha_mode) {
            case cgltf_alpha_mode_mask: desc.alpha_mode = ALPHA_MODE_MASK; break;
            case cgltf_alpha_mode_blend: desc.alpha_mode = ALPHA_MODE_BLEND; break;
            default: desc.alpha_mode = ALPHA_MODE_OPAQUE; break;
        }
        desc.alpha_cutoff = m->alpha_cutoff;
        desc.double_sided = m->double_sided;
        model_builder_add_material(&lc->builder, &desc);
    }
}

/* ---------------------------------------------------------------------------
 * Meshes
 * ------------------------------------------------------------------------- */

/* Copies `components` floats per vertex from an accessor into a Vertex field. */
static void read_attribute(const cgltf_accessor* acc, Vertex* vertices, uint32_t vertex_count, size_t field_offset,
                           uint32_t components) {
    cgltf_size acc_components = cgltf_num_components(acc->type);
    float* tmp = malloc(sizeof(float) * acc_components * vertex_count);
    if (!tmp) FATAL("Out of memory");
    cgltf_accessor_unpack_floats(acc, tmp, acc_components * vertex_count);
    for (uint32_t i = 0; i < vertex_count; ++i) {
        float* dst = (float*)((char*)&vertices[i] + field_offset);
        for (uint32_t c = 0; c < components && c < acc_components; ++c) dst[c] = tmp[i * acc_components + c];
    }
    free(tmp);
}

static bool load_primitive(LoadContext* lc, const cgltf_primitive* prim) {
    if (prim->type != cgltf_primitive_type_triangles) {
        LOG_WARN("Skipping non-triangle primitive (type %d)", (int)prim->type);
        return false;
    }

    const cgltf_accessor *position = NULL, *normal = NULL, *tangent = NULL, *texcoord = NULL, *color = NULL;
    for (cgltf_size i = 0; i < prim->attributes_count; ++i) {
        const cgltf_attribute* a = &prim->attributes[i];
        switch (a->type) {
            case cgltf_attribute_type_position: position = a->data; break;
            case cgltf_attribute_type_normal: normal = a->data; break;
            case cgltf_attribute_type_tangent: tangent = a->data; break;
            case cgltf_attribute_type_texcoord: if (a->index == 0) texcoord = a->data; break;
            case cgltf_attribute_type_color: if (a->index == 0) color = a->data; break;
            default: break;
        }
    }
    if (!position || position->count == 0) {
        LOG_WARN("Skipping primitive without positions");
        return false;
    }

    uint32_t vertex_count = (uint32_t)position->count;
    Vertex* vertices = calloc(vertex_count, sizeof(Vertex));
    if (!vertices) FATAL("Out of memory");
    for (uint32_t i = 0; i < vertex_count; ++i) {
        vertices[i].color[0] = vertices[i].color[1] = vertices[i].color[2] = vertices[i].color[3] = 1.0f;
    }

    read_attribute(position, vertices, vertex_count, offsetof(Vertex, position), 3);
    if (normal) read_attribute(normal, vertices, vertex_count, offsetof(Vertex, normal), 3);
    if (texcoord) read_attribute(texcoord, vertices, vertex_count, offsetof(Vertex, uv), 2);
    if (color) read_attribute(color, vertices, vertex_count, offsetof(Vertex, color), 4); /* vec3 keeps alpha 1 */
    /* Tangents only make sense together with the file's own normals. */
    if (normal && tangent) read_attribute(tangent, vertices, vertex_count, offsetof(Vertex, tangent), 4);

    uint32_t index_count = prim->indices ? (uint32_t)prim->indices->count : vertex_count;
    uint32_t* indices = malloc(sizeof(uint32_t) * (index_count ? index_count : 1));
    if (!indices) FATAL("Out of memory");
    for (uint32_t i = 0; i < index_count; ++i) {
        indices[i] = prim->indices ? (uint32_t)cgltf_accessor_read_index(prim->indices, i) : i;
        if (indices[i] >= vertex_count) indices[i] = 0; /* malformed file: don't read out of bounds */
    }

    if (!normal) geometry_compute_normals(vertices, vertex_count, indices, index_count);
    if (!normal || !tangent) geometry_compute_tangents(vertices, vertex_count, indices, index_count);

    /* No material: an out-of-range index makes model_builder_finish add a default one. */
    uint32_t material = prim->material ? (uint32_t)cgltf_material_index(lc->data, prim->material) : UINT32_MAX;
    model_builder_add_primitive(&lc->builder, vertices, vertex_count, indices, index_count, material);
    free(vertices);
    free(indices);
    return true;
}

static void load_meshes(LoadContext* lc) {
    for (cgltf_size m = 0; m < lc->data->meshes_count; ++m) {
        const cgltf_mesh* mesh = &lc->data->meshes[m];
        lc->mesh_first_prim[m] = lc->builder.primitive_count;
        for (cgltf_size p = 0; p < mesh->primitives_count; ++p) load_primitive(lc, &mesh->primitives[p]);
        lc->mesh_prim_count[m] = lc->builder.primitive_count - lc->mesh_first_prim[m];
    }
}

/* ---------------------------------------------------------------------------
 * Scene graph
 * ------------------------------------------------------------------------- */

static void add_node(LoadContext* lc, const cgltf_node* node, int depth) {
    if (depth > 256) return; /* guard against cyclic (invalid) hierarchies */
    if (node->mesh) {
        Mat4 world;
        cgltf_node_transform_world(node, world.m); /* column-major, like Mat4 */
        cgltf_size mesh_index = cgltf_mesh_index(lc->data, node->mesh);
        for (uint32_t i = 0; i < lc->mesh_prim_count[mesh_index]; ++i) {
            model_builder_add_draw(&lc->builder, lc->mesh_first_prim[mesh_index] + i, world);
        }
    }
    for (cgltf_size i = 0; i < node->children_count; ++i) add_node(lc, node->children[i], depth + 1);
}

static void add_scene(LoadContext* lc) {
    const cgltf_data* data = lc->data;
    const cgltf_scene* scene = data->scene ? data->scene : (data->scenes_count > 0 ? &data->scenes[0] : NULL);
    if (scene) {
        for (cgltf_size i = 0; i < scene->nodes_count; ++i) add_node(lc, scene->nodes[i], 0);
    } else {
        /* No scene: draw every root node. */
        for (cgltf_size i = 0; i < data->nodes_count; ++i) {
            if (!data->nodes[i].parent) add_node(lc, &data->nodes[i], 0);
        }
    }
}

/* ---------------------------------------------------------------------------
 * Entry point
 * ------------------------------------------------------------------------- */

static bool check_required_extensions(const cgltf_data* data) {
    static const char* const supported[] = {"KHR_materials_pbrSpecularGlossiness", "KHR_mesh_quantization",
                                            "KHR_materials_emissive_strength"};
    bool ok = true;
    for (cgltf_size i = 0; i < data->extensions_required_count; ++i) {
        bool known = false;
        for (size_t s = 0; s < sizeof(supported) / sizeof(supported[0]); ++s) {
            known = known || strcmp(data->extensions_required[i], supported[s]) == 0;
        }
        if (!known) {
            LOG_ERROR("glTF requires unsupported extension %s", data->extensions_required[i]);
            ok = false;
        }
    }
    return ok;
}

bool gltf_load(Renderer* r, const char* path, Model* out) {
    double start = window_time();
    cgltf_options options = {0};
    cgltf_data* data = NULL;

    cgltf_result result = cgltf_parse_file(&options, path, &data);
    if (result != cgltf_result_success) {
        LOG_ERROR("Could not parse glTF '%s' (cgltf error %d)", path, (int)result);
        return false;
    }
    result = cgltf_load_buffers(&options, data, path);
    if (result != cgltf_result_success) {
        LOG_ERROR("Could not load buffers for '%s' (cgltf error %d)", path, (int)result);
        cgltf_free(data);
        return false;
    }
    if (cgltf_validate(data) != cgltf_result_success) {
        LOG_ERROR("'%s' failed glTF validation", path);
        cgltf_free(data);
        return false;
    }
    if (!check_required_extensions(data)) {
        cgltf_free(data);
        return false;
    }

    LoadContext lc = {.r = r, .path = path, .data = data};
    model_builder_init(&lc.builder);
    for (int space = 0; space < 2; ++space) {
        lc.image_textures[space] = malloc(sizeof(int32_t) * (data->images_count + 1));
        lc.image_attempted[space] = calloc(data->images_count + 1, sizeof(bool));
        if (!lc.image_textures[space] || !lc.image_attempted[space]) FATAL("Out of memory");
        for (cgltf_size i = 0; i < data->images_count; ++i) lc.image_textures[space][i] = -1;
    }
    lc.mesh_first_prim = calloc(data->meshes_count + 1, sizeof(uint32_t));
    lc.mesh_prim_count = calloc(data->meshes_count + 1, sizeof(uint32_t));
    if (!lc.mesh_first_prim || !lc.mesh_prim_count) FATAL("Out of memory");

    load_materials(&lc);
    load_meshes(&lc);
    add_scene(&lc);

    bool ok = lc.builder.draw_count > 0;
    if (ok) {
        uint32_t vertices = lc.builder.vertex_count, triangles = lc.builder.index_count / 3;
        model_builder_finish(&lc.builder, r, out);
        LOG_INFO("Loaded '%s': %u draws, %u primitives, %u materials, %u textures, %u vertices, %u triangles "
                 "(%.2f s)",
                 path, out->draw_count, out->primitive_count, out->material_count, out->texture_count, vertices,
                 triangles, window_time() - start);
    } else {
        LOG_ERROR("'%s' contains nothing to draw", path);
    }

    model_builder_free(&lc.builder, &r->ctx);
    for (int space = 0; space < 2; ++space) {
        free(lc.image_textures[space]);
        free(lc.image_attempted[space]);
    }
    free(lc.mesh_first_prim);
    free(lc.mesh_prim_count);
    cgltf_free(data);
    return ok;
}
