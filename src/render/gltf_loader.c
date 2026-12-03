#include "render/gltf_loader.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "cgltf/cgltf.h"
#include "core/file.h"
#include "core/log.h"
#include "render/renderer.h"

typedef struct LoadContext {
    Renderer* r;
    const char* path;
    cgltf_data* data;
    ModelBuilder builder;
    int32_t* image_textures;    /* cgltf image index -> builder texture index (-1 = not loaded / failed) */
    bool* image_attempted;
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

static bool load_image(LoadContext* lc, const cgltf_image* image, Texture* out) {
    GpuContext* ctx = &lc->r->ctx;
    const bool srgb = true; /* only base colour textures are loaded so far */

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

/* Returns the builder texture index for a texture view, loading the image on first use. */
static int32_t texture_for_view(LoadContext* lc, const cgltf_texture_view* view) {
    if (!view->texture) return -1;
    const cgltf_texture* tex = view->texture;
    if (!tex->image) {
        LOG_WARN("Texture '%s' uses an unsupported image format (KTX2/WebP); ignoring it",
                 tex->name ? tex->name : "?");
        return -1;
    }
    if (view->texcoord != 0) LOG_WARN("Only TEXCOORD_0 is supported; a texture asks for TEXCOORD_%d", view->texcoord);

    cgltf_size image_index = cgltf_image_index(lc->data, tex->image);
    if (!lc->image_attempted[image_index]) {
        lc->image_attempted[image_index] = true;
        Texture texture;
        if (load_image(lc, tex->image, &texture)) {
            lc->image_textures[image_index] = (int32_t)model_builder_add_texture(&lc->builder, texture);
        } else {
            LOG_WARN("Could not load image %zu ('%s')", (size_t)image_index,
                     tex->image->uri ? tex->image->uri : tex->image->name ? tex->image->name : "embedded");
        }
    }
    return lc->image_textures[image_index];
}

/* ---------------------------------------------------------------------------
 * Materials
 * ------------------------------------------------------------------------- */

static VkSamplerAddressMode to_vk_wrap(cgltf_wrap_mode mode) {
    switch (mode) {
        case cgltf_wrap_mode_clamp_to_edge: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case cgltf_wrap_mode_mirrored_repeat: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

static void load_materials(LoadContext* lc) {
    const cgltf_data* data = lc->data;
    for (cgltf_size i = 0; i < data->materials_count; ++i) {
        const cgltf_material* m = &data->materials[i];
        MaterialDesc desc = material_desc_default();

        const cgltf_texture_view* base_view = NULL;
        const float* factor = NULL;
        if (m->has_pbr_metallic_roughness) {
            base_view = &m->pbr_metallic_roughness.base_color_texture;
            factor = m->pbr_metallic_roughness.base_color_factor;
        } else if (m->has_pbr_specular_glossiness) {
            base_view = &m->pbr_specular_glossiness.diffuse_texture;
            factor = m->pbr_specular_glossiness.diffuse_factor;
        }
        if (factor) desc.base_color_factor = vec4(factor[0], factor[1], factor[2], factor[3]);
        if (base_view) {
            desc.base_color_texture = texture_for_view(lc, base_view);
            if (base_view->texture && base_view->texture->sampler) {
                desc.wrap_u = to_vk_wrap(base_view->texture->sampler->wrap_s);
                desc.wrap_v = to_vk_wrap(base_view->texture->sampler->wrap_t);
            }
        }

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

/* Smooth normals: each vertex gets the area-weighted average of the normals
 * of the triangles that use it. */
static void compute_normals(Vertex* vertices, uint32_t vertex_count, const uint32_t* indices, uint32_t index_count) {
    for (uint32_t i = 0; i < vertex_count; ++i) memset(vertices[i].normal, 0, sizeof(vertices[i].normal));
    for (uint32_t i = 0; i + 2 < index_count; i += 3) {
        Vertex* v[3] = {&vertices[indices[i]], &vertices[indices[i + 1]], &vertices[indices[i + 2]]};
        Vec3 p0 = vec3(v[0]->position[0], v[0]->position[1], v[0]->position[2]);
        Vec3 p1 = vec3(v[1]->position[0], v[1]->position[1], v[1]->position[2]);
        Vec3 p2 = vec3(v[2]->position[0], v[2]->position[1], v[2]->position[2]);
        Vec3 n = vec3_cross(vec3_sub(p1, p0), vec3_sub(p2, p0)); /* length = 2x area */
        for (int k = 0; k < 3; ++k) {
            v[k]->normal[0] += n.x;
            v[k]->normal[1] += n.y;
            v[k]->normal[2] += n.z;
        }
    }
    for (uint32_t i = 0; i < vertex_count; ++i) {
        Vec3 n = vec3_normalize(vec3(vertices[i].normal[0], vertices[i].normal[1], vertices[i].normal[2]));
        if (vec3_length(n) == 0.0f) n = vec3(0.0f, 1.0f, 0.0f);
        vertices[i].normal[0] = n.x;
        vertices[i].normal[1] = n.y;
        vertices[i].normal[2] = n.z;
    }
}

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

    const cgltf_accessor *position = NULL, *normal = NULL, *texcoord = NULL, *color = NULL;
    for (cgltf_size i = 0; i < prim->attributes_count; ++i) {
        const cgltf_attribute* a = &prim->attributes[i];
        switch (a->type) {
            case cgltf_attribute_type_position: position = a->data; break;
            case cgltf_attribute_type_normal: normal = a->data; break;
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

    uint32_t index_count = prim->indices ? (uint32_t)prim->indices->count : vertex_count;
    uint32_t* indices = malloc(sizeof(uint32_t) * (index_count ? index_count : 1));
    if (!indices) FATAL("Out of memory");
    for (uint32_t i = 0; i < index_count; ++i) {
        indices[i] = prim->indices ? (uint32_t)cgltf_accessor_read_index(prim->indices, i) : i;
        if (indices[i] >= vertex_count) indices[i] = 0; /* malformed file: don't read out of bounds */
    }

    if (!normal) compute_normals(vertices, vertex_count, indices, index_count);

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
    lc.image_textures = malloc(sizeof(int32_t) * (data->images_count + 1));
    lc.image_attempted = calloc(data->images_count + 1, sizeof(bool));
    lc.mesh_first_prim = calloc(data->meshes_count + 1, sizeof(uint32_t));
    lc.mesh_prim_count = calloc(data->meshes_count + 1, sizeof(uint32_t));
    if (!lc.image_textures || !lc.image_attempted || !lc.mesh_first_prim || !lc.mesh_prim_count) {
        FATAL("Out of memory");
    }
    for (cgltf_size i = 0; i < data->images_count; ++i) lc.image_textures[i] = -1;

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
    free(lc.image_textures);
    free(lc.image_attempted);
    free(lc.mesh_first_prim);
    free(lc.mesh_prim_count);
    cgltf_free(data);
    return ok;
}
