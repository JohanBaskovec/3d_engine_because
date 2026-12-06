#include "render/gltf_loader.h"

#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cgltf/cgltf.h"
#include "core/file.h"
#include "core/log.h"
#include "render/geometry.h"
#include "render/image_decoder.h"
#include "render/renderer.h"
#include "render/texture_cache.h"
#include "render/texture_compress.h"
#include "stb/stb_image.h"

/* A texture packed from channels of others (see pack_textures). */
typedef struct PackKey {
    int32_t image[4];   /* per channel: the cgltf image it comes from, or -1 */
    int32_t channel[4]; /* and which of its channels */
    TextureUse use;
} PackKey;

typedef struct PackedTexture {
    PackKey key;
    int32_t texture; /* builder texture index, or -1 if it couldn't be made */
} PackedTexture;

typedef struct LoadContext {
    Renderer* r;
    const char* path;
    cgltf_data* data;
    ModelBuilder builder;
    /* cgltf image index -> builder texture index (-1 = not loaded / failed),
     * separately per TextureUse: the same image used as colour (sRGB) and as
     * data (linear), or as data and as a normal map (compressed
     * differently), is loaded once for each. */
    int32_t* image_textures[TEXTURE_USE_COUNT];
    bool* image_attempted[TEXTURE_USE_COUNT];
    uint32_t* mesh_first_prim;  /* cgltf mesh index -> first builder primitive */
    uint32_t* mesh_prim_count;

    /* Hierarchy and animation, kept only when the file has skins or animations. */
    bool animated;
    uint32_t* node_map; /* cgltf node index -> engine node index (MODEL_NO_NODE = not reachable) */
    ModelNode* nodes;
    uint32_t node_count;
    Skin* skins;
    uint32_t* joint_nodes;
    Mat4* inverse_bind;
    Vec3 *joint_min, *joint_max;
    uint32_t joint_count;
    Animation* animations;
    uint32_t animation_count;
    float* rest_weights; /* morph target weights of every node */
    uint32_t weight_count;

    PackedTexture* packed;
    uint32_t packed_count, packed_capacity;

    /* Each image's file, read once (image_file), and the images being decoded
     * on worker threads: image index -> job (-1 = none). */
    const void** image_files;
    size_t* image_sizes;
    void** image_owned; /* what to free, for files read from disk */
    bool* image_read;
    int32_t* image_job;
    ImageDecoder* decoder;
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

/* The encoded bytes (PNG, JPEG) of an image: in one of the file's buffers
 * (typical for .glb), in a base64 data URI, or in a file next to the .gltf.
 * Bytes that had to be read or decoded are returned in *owned too, for the
 * caller to free. */
static const void* image_bytes(LoadContext* lc, const cgltf_image* image, size_t* size, void** owned) {
    *owned = NULL;
    if (image->buffer_view) {
        const cgltf_buffer_view* view = image->buffer_view;
        if (!view->buffer->data) return NULL;
        *size = view->size;
        return (const uint8_t*)view->buffer->data + view->offset;
    }
    if (!image->uri) return NULL;

    if (strncmp(image->uri, "data:", 5) == 0) {
        const char* comma = strstr(image->uri, ";base64,");
        if (!comma) return NULL;
        const char* b64 = comma + 8;
        size_t b64_len = strlen(b64);
        size_t padding = (b64_len > 0 && b64[b64_len - 1] == '=') + (b64_len > 1 && b64[b64_len - 2] == '=');
        *size = b64_len / 4 * 3 - padding;
        cgltf_options options = {0};
        if (cgltf_load_buffer_base64(&options, *size, b64, owned) != cgltf_result_success) return NULL;
        return *owned;
    }

    char* file_path = resolve_relative_path(lc->path, image->uri);
    *owned = file_read_all(file_path, size);
    if (!*owned) LOG_WARN("Could not read image '%s'", file_path);
    free(file_path);
    return *owned;
}

/* An image's file (PNG, JPEG), read the first time it's asked for and kept
 * until the model has loaded. NULL if it can't be read. */
static const void* image_file(LoadContext* lc, const cgltf_image* image, size_t* size) {
    cgltf_size i = cgltf_image_index(lc->data, image);
    if (!lc->image_read[i]) {
        lc->image_read[i] = true;
        lc->image_files[i] = image_bytes(lc, image, &lc->image_sizes[i], &lc->image_owned[i]);
    }
    *size = lc->image_sizes[i];
    return lc->image_files[i];
}

/* The cache key of a texture made from one image file, used one way. */
static uint64_t image_cache_key(const void* bytes, size_t size, TextureUse use) {
    return texture_hash(bytes, size, 1 + (uint64_t)use);
}

static bool load_image(LoadContext* lc, const cgltf_image* image, TextureUse use, Texture* out) {
    size_t size = 0;
    const void* bytes = image_file(lc, image, &size);
    if (!bytes) return false;
    /* Compressed before? Then the image needn't even be decoded. */
    GpuContext* ctx = &lc->r->ctx;
    uint64_t key = image_cache_key(bytes, size, use);
    if (texture_cache_load(ctx, key, out)) return true;

    double start = window_time();
    int w = 0, h = 0, channels = 0;
    cgltf_size index = cgltf_image_index(lc->data, image);
    stbi_uc* pixels = NULL;
    if (lc->decoder && lc->image_job[index] >= 0) {
        pixels = image_decoder_take(lc->decoder, (uint32_t)lc->image_job[index], &w, &h);
        lc->image_job[index] = -1; /* taken: another use decodes it again */
    } else {
        pixels = stbi_load_from_memory(bytes, (int)size, &w, &h, &channels, STBI_rgb_alpha);
    }
    ctx->texture_decode_seconds += window_time() - start;
    if (!pixels) {
        LOG_WARN("Could not decode image %zu", (size_t)index);
        return false;
    }
    uint32_t max_dim = ctx->properties.limits.maxImageDimension2D;
    bool ok = (uint32_t)w <= max_dim && (uint32_t)h <= max_dim;
    if (ok) texture_create_for_use_later(ctx, pixels, (uint32_t)w, (uint32_t)h, use, key, out);
    else LOG_WARN("Image is %dx%d, larger than the device limit of %u", w, h, max_dim);
    stbi_image_free(pixels);
    return ok;
}

/* Starts decoding, on worker threads, the images the materials' main
 * textures will need, in the order load_materials asks for them, but not
 * those the texture cache already has. (Extension textures are packed
 * from several images, and decoded as they're needed.) */
static void prefetch_images(LoadContext* lc) {
    const cgltf_data* data = lc->data;
    uint32_t count = 0;
    const void** bytes = malloc(sizeof(void*) * (data->images_count + 1));
    size_t* sizes = malloc(sizeof(size_t) * (data->images_count + 1));
    if (!bytes || !sizes) FATAL("Out of memory");
    for (cgltf_size i = 0; i < data->materials_count; ++i) {
        const cgltf_material* m = &data->materials[i];
        const cgltf_texture_view* views[5] = {NULL};
        TextureUse uses[5] = {TEXTURE_USE_COLOR, TEXTURE_USE_DATA, TEXTURE_USE_NORMAL, TEXTURE_USE_DATA,
                              TEXTURE_USE_COLOR};
        if (m->has_pbr_metallic_roughness) {
            views[0] = &m->pbr_metallic_roughness.base_color_texture;
            views[1] = &m->pbr_metallic_roughness.metallic_roughness_texture;
        } else if (m->has_pbr_specular_glossiness) {
            views[0] = &m->pbr_specular_glossiness.diffuse_texture;
        }
        views[2] = &m->normal_texture;
        views[3] = &m->occlusion_texture;
        views[4] = &m->emissive_texture;
        for (int v = 0; v < 5; ++v) {
            if (!views[v] || !views[v]->texture || !views[v]->texture->image) continue;
            const cgltf_texture_view* view = views[v];
            int texcoord = view->has_transform && view->transform.has_texcoord ? view->transform.texcoord : view->texcoord;
            if (texcoord != 0) continue; /* skipped by view_image */
            const cgltf_image* image = view->texture->image;
            cgltf_size index = cgltf_image_index(data, image);
            if (lc->image_job[index] >= 0) continue;
            size_t size = 0;
            const void* file = image_file(lc, image, &size);
            if (!file || texture_cache_has(&lc->r->ctx, image_cache_key(file, size, uses[v]))) continue;
            lc->image_job[index] = (int32_t)count;
            bytes[count] = file;
            sizes[count] = size;
            ++count;
        }
    }
    if (count > 1) lc->decoder = image_decoder_start(bytes, sizes, count); /* one: decode it in place */
    free(bytes);
    free(sizes);
}

static VkSamplerAddressMode to_vk_wrap(cgltf_wrap_mode mode) {
    switch (mode) {
        case cgltf_wrap_mode_clamp_to_edge: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case cgltf_wrap_mode_mirrored_repeat: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

/* KHR_texture_transform: texture coordinates are scaled, then rotated, then
 * moved, uv' = T * R * S * (u, v, 1), as one 2x3 matrix. (The rotation is
 * clockwise in the image, which has v pointing down.) */
static void set_uv_transform(MaterialTexture* mt, const cgltf_texture_view* view) {
    if (!view->has_transform) return;
    const cgltf_texture_transform* t = &view->transform;
    float c = cosf(t->rotation), s = sinf(t->rotation);
    float m[2][3] = {{c * t->scale[0], s * t->scale[1], t->offset[0]},
                     {-s * t->scale[0], c * t->scale[1], t->offset[1]}};
    memcpy(mt->uv_transform, m, sizeof(m));
}

/* The texture view's image, or NULL (logged) if it has none we can use. */
static const cgltf_image* view_image(const cgltf_texture_view* view) {
    if (!view || !view->texture) return NULL;
    const cgltf_texture* tex = view->texture;
    if (!tex->image) {
        LOG_WARN("Texture '%s' uses an unsupported image format (KTX2/WebP); ignoring it",
                 tex->name ? tex->name : "?");
        return NULL;
    }
    /* Only the first set of texture coordinates is loaded. A texture laid out
     * on another (often a baked occlusion map) would come out scrambled on
     * the first: better without it. A texture transform can pick the set. */
    int texcoord = view->has_transform && view->transform.has_texcoord ? view->transform.texcoord : view->texcoord;
    if (texcoord != 0) {
        LOG_WARN("Only TEXCOORD_0 is supported; ignoring a texture on TEXCOORD_%d", texcoord);
        return NULL;
    }
    return tex->image;
}

/* Wrap modes and texture transform: how a texture view is sampled. */
static MaterialTexture view_sampling(const cgltf_texture_view* view) {
    MaterialTexture mt = material_texture_none();
    const cgltf_texture* tex = view->texture;
    if (tex->sampler) {
        mt.wrap_u = to_vk_wrap(tex->sampler->wrap_s);
        mt.wrap_v = to_vk_wrap(tex->sampler->wrap_t);
    }
    set_uv_transform(&mt, view);
    return mt;
}

/* Resolves a glTF texture reference into a MaterialTexture, loading the image
 * on first use. Colour textures must be sRGB, data textures linear, and
 * normal maps are compressed their own way; an image used two ways is
 * loaded twice. */
static MaterialTexture texture_for_view(LoadContext* lc, const cgltf_texture_view* view, TextureUse use) {
    if (!view_image(view)) return material_texture_none();
    const cgltf_texture* tex = view->texture;
    MaterialTexture mt = view_sampling(view);

    cgltf_size image_index = cgltf_image_index(lc->data, tex->image);
    int space = (int)use;
    if (!lc->image_attempted[space][image_index]) {
        lc->image_attempted[space][image_index] = true;
        Texture texture;
        if (load_image(lc, tex->image, use, &texture)) {
            lc->image_textures[space][image_index] = (int32_t)model_builder_add_texture(&lc->builder, texture);
        } else {
            LOG_WARN("Could not load image %zu ('%s')", (size_t)image_index,
                     tex->image->uri ? tex->image->uri : tex->image->name ? tex->image->name : "embedded");
        }
    }
    mt.index = lc->image_textures[space][image_index];
    return mt;
}

/* One channel of a glTF texture, to pack into a channel of another. */
typedef struct PackSource {
    const cgltf_texture_view* view; /* none: the channel is 1, which leaves its factor as it is */
    int channel;                    /* 0..3 = r, g, b, a */
} PackSource;

/* One channel of an RGBA8 image at (u, v) in 0..1, filtered bilinearly. */
static float sample_channel(const stbi_uc* pixels, int w, int h, float u, float v, int channel) {
    float x = u * (float)w - 0.5f, y = v * (float)h - 0.5f;
    int x0 = (int)floorf(x), y0 = (int)floorf(y);
    float fx = x - (float)x0, fy = y - (float)y0;
    int xs[2] = {x0 < 0 ? 0 : x0 >= w ? w - 1 : x0, x0 + 1 < 0 ? 0 : x0 + 1 >= w ? w - 1 : x0 + 1};
    int ys[2] = {y0 < 0 ? 0 : y0 >= h ? h - 1 : y0, y0 + 1 < 0 ? 0 : y0 + 1 >= h ? h - 1 : y0 + 1};
    float top = (1.0f - fx) * pixels[(ys[0] * w + xs[0]) * 4 + channel] + fx * pixels[(ys[0] * w + xs[1]) * 4 + channel];
    float bottom =
        (1.0f - fx) * pixels[(ys[1] * w + xs[0]) * 4 + channel] + fx * pixels[(ys[1] * w + xs[1]) * 4 + channel];
    return (1.0f - fy) * top + fy * bottom;
}

/* Builds one RGBA texture out of channels of others, for the material
 * extensions' maps (see MaterialTextureSlot in model.h): each of their
 * textures would otherwise take a sampler of its own, and a mesh's fragment
 * shader may only have 16 on some phones. Files often pack these maps into
 * one image already; when they don't, the images are decoded here, scaled
 * to the largest one's size, and their channels copied across. The result
 * is sampled like the first source (wrap modes, texture transform): sources
 * sampled differently can't share a texture, and lose their own sampling. */
static MaterialTexture pack_textures(LoadContext* lc, const PackSource sources[4], TextureUse use) {
    const cgltf_image* images[4];
    const cgltf_texture_view* first = NULL;
    for (int c = 0; c < 4; ++c) {
        images[c] = view_image(sources[c].view);
        if (images[c] && !first) first = sources[c].view;
    }
    if (!first) return material_texture_none();
    MaterialTexture mt = view_sampling(first);
    for (int c = 0; c < 4; ++c) {
        if (!images[c] || sources[c].view == first) continue;
        MaterialTexture other = view_sampling(sources[c].view);
        if (other.wrap_u != mt.wrap_u || other.wrap_v != mt.wrap_v ||
            memcmp(other.uv_transform, mt.uv_transform, sizeof(mt.uv_transform)) != 0) {
            LOG_WARN("Material extension textures packed together are sampled differently; using the first's sampling");
        }
    }

    /* Materials often share these: pack each combination once. */
    PackKey key = {.use = use};
    for (int c = 0; c < 4; ++c) {
        key.image[c] = images[c] ? (int32_t)cgltf_image_index(lc->data, images[c]) : -1;
        key.channel[c] = images[c] ? sources[c].channel : 0;
    }
    for (uint32_t i = 0; i < lc->packed_count; ++i) {
        if (memcmp(&lc->packed[i].key, &key, sizeof(key)) == 0) {
            mt.index = lc->packed[i].texture;
            return mt;
        }
    }

    /* Each source image's file, read once. */
    const void* bytes[4] = {0};
    size_t sizes[4] = {0};
    for (int c = 0; c < 4; ++c) {
        if (!images[c]) continue;
        for (int d = 0; d < c && !bytes[c]; ++d) {
            if (images[d] == images[c]) bytes[c] = bytes[d], sizes[c] = sizes[d];
        }
        if (!bytes[c]) bytes[c] = image_file(lc, images[c], &sizes[c]);
    }
    /* Named in the texture cache by its sources' files and channels. */
    uint64_t parts[4 * 2 + 2] = {0x9ac4ed, (uint64_t)use};
    for (int c = 0; c < 4; ++c) {
        parts[2 + c * 2] = bytes[c] ? texture_hash(bytes[c], sizes[c], 0) : 0;
        parts[3 + c * 2] = (uint64_t)key.channel[c];
    }
    uint64_t cache_key = texture_hash(parts, sizeof(parts), 2);
    Texture cached;
    bool from_cache = texture_cache_load(&lc->r->ctx, cache_key, &cached);

    /* Otherwise decode each image once, as RGBA. */
    stbi_uc* pixels[4] = {0};
    int widths[4] = {0}, heights[4] = {0};
    int out_w = 0, out_h = 0;
    for (int c = 0; c < 4 && !from_cache; ++c) {
        if (!images[c]) continue;
        for (int d = 0; d < c; ++d) {
            if (images[d] == images[c]) {
                pixels[c] = pixels[d], widths[c] = widths[d], heights[c] = heights[d];
                break;
            }
        }
        if (!pixels[c]) {
            int channels = 0;
            double start = window_time();
            if (bytes[c]) {
                pixels[c] = stbi_load_from_memory(bytes[c], (int)sizes[c], &widths[c], &heights[c], &channels, 4);
            }
            lc->r->ctx.texture_decode_seconds += window_time() - start;
            if (!pixels[c]) {
                LOG_WARN("Could not decode image %d for packing", key.image[c]);
                continue;
            }
        }
        if (widths[c] > out_w) out_w = widths[c];
        if (heights[c] > out_h) out_h = heights[c];
    }
    int32_t index = -1;
    if (from_cache) {
        index = (int32_t)model_builder_add_texture(&lc->builder, cached);
    } else if (out_w > 0) {
        stbi_uc* out = malloc((size_t)out_w * (size_t)out_h * 4);
        if (!out) FATAL("Out of memory");
        for (int y = 0; y < out_h; ++y) {
            for (int x = 0; x < out_w; ++x) {
                for (int c = 0; c < 4; ++c) {
                    stbi_uc value = 255;
                    const stbi_uc* src = pixels[c];
                    int ch = sources[c].channel;
                    if (src && widths[c] == out_w && heights[c] == out_h) {
                        value = src[(y * out_w + x) * 4 + ch];
                    } else if (src) {
                        float u = ((float)x + 0.5f) / (float)out_w, v = ((float)y + 0.5f) / (float)out_h;
                        value = (stbi_uc)(sample_channel(src, widths[c], heights[c], u, v, ch) + 0.5f);
                    }
                    out[(y * out_w + x) * 4 + c] = value;
                }
            }
        }
        Texture texture;
        texture_create_for_use_later(&lc->r->ctx, out, (uint32_t)out_w, (uint32_t)out_h, use, cache_key, &texture);
        index = (int32_t)model_builder_add_texture(&lc->builder, texture);
        free(out);
    }
    for (int c = 0; c < 4; ++c) {
        bool shared = false;
        for (int d = 0; d < c; ++d) shared = shared || pixels[d] == pixels[c];
        if (pixels[c] && !shared) stbi_image_free(pixels[c]);
    }

    if (lc->packed_count == lc->packed_capacity) {
        lc->packed_capacity = lc->packed_capacity ? lc->packed_capacity * 2 : 8;
        lc->packed = realloc(lc->packed, lc->packed_capacity * sizeof(*lc->packed));
        if (!lc->packed) FATAL("Out of memory");
    }
    lc->packed[lc->packed_count++] = (PackedTexture){.key = key, .texture = index};
    mt.index = index;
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
            tex[MATERIAL_TEXTURE_BASE_COLOR] = texture_for_view(lc, &pbr->base_color_texture, TEXTURE_USE_COLOR);
            tex[MATERIAL_TEXTURE_METALLIC_ROUGHNESS] = texture_for_view(lc, &pbr->metallic_roughness_texture, TEXTURE_USE_DATA);
        } else if (m->has_pbr_specular_glossiness) {
            /* Older workflow: approximate it as a non-metal whose roughness
             * comes from glossiness. (The specular-glossiness texture is ignored.) */
            const cgltf_pbr_specular_glossiness* sg = &m->pbr_specular_glossiness;
            const float* f = sg->diffuse_factor;
            desc.base_color_factor = vec4(f[0], f[1], f[2], f[3]);
            desc.metallic_factor = 0.0f;
            desc.roughness_factor = 1.0f - sg->glossiness_factor;
            tex[MATERIAL_TEXTURE_BASE_COLOR] = texture_for_view(lc, &sg->diffuse_texture, TEXTURE_USE_COLOR);
        }

        tex[MATERIAL_TEXTURE_NORMAL] = texture_for_view(lc, &m->normal_texture, TEXTURE_USE_NORMAL);
        desc.normal_scale = m->normal_texture.scale;
        tex[MATERIAL_TEXTURE_OCCLUSION] = texture_for_view(lc, &m->occlusion_texture, TEXTURE_USE_DATA);
        desc.occlusion_strength = m->occlusion_texture.scale; /* cgltf stores strength in `scale` */
        tex[MATERIAL_TEXTURE_EMISSIVE] = texture_for_view(lc, &m->emissive_texture, TEXTURE_USE_COLOR);
        float emissive_strength = m->has_emissive_strength ? m->emissive_strength.emissive_strength : 1.0f;
        desc.emissive_factor = vec3_scale(vec3(m->emissive_factor[0], m->emissive_factor[1], m->emissive_factor[2]),
                                          emissive_strength);

        /* Material extensions. */
        if (m->has_ior) desc.ior = m->ior.ior;
        if (m->has_clearcoat) {
            desc.clearcoat = m->clearcoat.clearcoat_factor;
            desc.clearcoat_roughness = m->clearcoat.clearcoat_roughness_factor;
            /* The coat has no normal map of its own (it would take one more
             * sampler; see MaterialTextureSlot), but can share the base's. */
            const cgltf_texture_view* coat_normal = &m->clearcoat.clearcoat_normal_texture;
            if (coat_normal->texture == m->normal_texture.texture && coat_normal->scale == m->normal_texture.scale) {
                desc.clearcoat_normal_map = coat_normal->texture != NULL;
            } else if (coat_normal->texture) {
                LOG_WARN("Clearcoat normal maps aren't supported: the coat follows the geometry");
            }
        }
        if (m->has_sheen) {
            const float* c = m->sheen.sheen_color_factor;
            desc.sheen_color = vec3(c[0], c[1], c[2]);
            desc.sheen_roughness = m->sheen.sheen_roughness_factor;
            const PackSource sheen[4] = {{&m->sheen.sheen_color_texture, 0},
                                         {&m->sheen.sheen_color_texture, 1},
                                         {&m->sheen.sheen_color_texture, 2},
                                         {&m->sheen.sheen_roughness_texture, 3}};
            tex[MATERIAL_TEXTURE_SHEEN] = pack_textures(lc, sheen, TEXTURE_USE_COLOR);
        }
        if (m->has_transmission) desc.transmission = m->transmission.transmission_factor;
        if (m->has_volume) {
            desc.thickness = m->volume.thickness_factor;
            const float* c = m->volume.attenuation_color;
            desc.attenuation_color = vec3(c[0], c[1], c[2]);
            /* cgltf gives FLT_MAX for "never absorbed". */
            desc.attenuation_distance = m->volume.attenuation_distance < FLT_MAX ? m->volume.attenuation_distance : 0.0f;
        }
        /* Iridescence: a film a few hundred nanometres thick (see mesh.glsl).
         * Its two maps (how much film, r of one; how thick, g of the other)
         * go into the layers texture's free channels: r and g without a clear
         * coat, else b and a without transmission. */
        const cgltf_iridescence* iri = &m->iridescence;
        bool iri_maps = m->has_iridescence && (iri->iridescence_texture.texture || iri->iridescence_thickness_texture.texture);
        bool iri_rg = iri_maps && !m->has_clearcoat;
        bool iri_ba = iri_maps && !iri_rg && !m->has_transmission;
        if (m->has_iridescence) {
            desc.iridescence = iri->iridescence_factor;
            desc.iridescence_ior = iri->iridescence_ior;
            desc.iridescence_thickness_min = iri->iridescence_thickness_min;
            desc.iridescence_thickness_max = iri->iridescence_thickness_max;
            desc.iridescence_maps = iri_rg ? 1u : iri_ba ? 2u : 0u;
            if (iri_maps && !iri_rg && !iri_ba) {
                LOG_WARN("Iridescence maps with both a clear coat and transmission aren't supported: using its factors");
            }
        }
        if (m->has_clearcoat || m->has_transmission || iri_rg || iri_ba) {
            const cgltf_texture_view* iri_factor = &iri->iridescence_texture;
            const cgltf_texture_view* iri_thickness = &iri->iridescence_thickness_texture;
            const PackSource layers[4] = {
                {m->has_clearcoat ? &m->clearcoat.clearcoat_texture : iri_rg ? iri_factor : NULL, 0},
                {m->has_clearcoat ? &m->clearcoat.clearcoat_roughness_texture : iri_rg ? iri_thickness : NULL, 1},
                {m->has_transmission ? &m->transmission.transmission_texture : iri_ba ? iri_factor : NULL, 0},
                {m->has_volume && m->has_transmission ? &m->volume.thickness_texture : iri_ba ? iri_thickness : NULL,
                 1},
            };
            tex[MATERIAL_TEXTURE_LAYERS] = pack_textures(lc, layers, TEXTURE_USE_DATA);
        }
        /* Anisotropy: its map (direction in r and g, strength in b) takes
         * the sheen's slot, when the material has no sheen. */
        if (m->has_anisotropy) {
            desc.anisotropy = m->anisotropy.anisotropy_strength;
            desc.anisotropy_rotation = m->anisotropy.anisotropy_rotation;
            const cgltf_texture_view* map = &m->anisotropy.anisotropy_texture;
            if (map->texture && !m->has_sheen) {
                const PackSource aniso[4] = {{map, 0}, {map, 1}, {map, 2}, {NULL, 3}};
                tex[MATERIAL_TEXTURE_SHEEN] = pack_textures(lc, aniso, TEXTURE_USE_DATA);
                desc.anisotropy_map = true;
            } else if (map->texture) {
                LOG_WARN("Anisotropy maps on a material with a sheen aren't supported: using its factors");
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
    const cgltf_accessor *joints = NULL, *weights = NULL;
    for (cgltf_size i = 0; i < prim->attributes_count; ++i) {
        const cgltf_attribute* a = &prim->attributes[i];
        switch (a->type) {
            case cgltf_attribute_type_position: position = a->data; break;
            case cgltf_attribute_type_normal: normal = a->data; break;
            case cgltf_attribute_type_tangent: tangent = a->data; break;
            case cgltf_attribute_type_texcoord: if (a->index == 0) texcoord = a->data; break;
            case cgltf_attribute_type_color: if (a->index == 0) color = a->data; break;
            case cgltf_attribute_type_joints: if (a->index == 0) joints = a->data; break;
            case cgltf_attribute_type_weights: if (a->index == 0) weights = a->data; break;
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

    /* Joints and weights, for skinning (only used if a skinned node draws it). */
    SkinVertex* skin = NULL;
    if (lc->animated && joints && weights && joints->count >= vertex_count && weights->count >= vertex_count) {
        skin = calloc(vertex_count, sizeof(SkinVertex));
        if (!skin) FATAL("Out of memory");
        for (uint32_t i = 0; i < vertex_count; ++i) {
            cgltf_uint j[4] = {0};
            float w[4] = {0};
            cgltf_accessor_read_uint(joints, i, j, 4);
            cgltf_accessor_read_float(weights, i, w, 4); /* handles normalized integer weights */
            float sum = w[0] + w[1] + w[2] + w[3];
            for (int k = 0; k < 4; ++k) {
                skin[i].joints[k] = (uint16_t)(j[k] < UINT16_MAX ? j[k] : 0);
                /* They should sum to 1 already; exporters often round. */
                skin[i].weights[k] = sum > 0.0f ? w[k] / sum : (k == 0 ? 1.0f : 0.0f);
            }
        }
    }

    /* No material: an out-of-range index makes model_builder_finish add a default one. */
    uint32_t material = prim->material ? (uint32_t)cgltf_material_index(lc->data, prim->material) : UINT32_MAX;
    if (skin) {
        model_builder_add_skinned_primitive(&lc->builder, vertices, skin, vertex_count, indices, index_count,
                                            material);
    } else {
        model_builder_add_primitive(&lc->builder, vertices, vertex_count, indices, index_count, material);
    }
    free(skin);

    /* Morph targets: per target, deltas for positions and for the file's own
     * normals and tangents (generated ones don't match them). */
    uint32_t prim_index = lc->builder.primitive_count - 1;
    if (lc->animated && prim->targets_count > 0) {
        uint32_t targets = (uint32_t)prim->targets_count;
        MorphDelta* deltas = calloc((size_t)vertex_count * targets, sizeof(MorphDelta));
        float* tmp = malloc(sizeof(float) * 3 * vertex_count);
        if (!deltas || !tmp) FATAL("Out of memory");
        for (uint32_t t = 0; t < targets; ++t) {
            const cgltf_morph_target* target = &prim->targets[t];
            for (cgltf_size a = 0; a < target->attributes_count; ++a) {
                const cgltf_attribute* attr = &target->attributes[a];
                size_t offset;
                if (attr->type == cgltf_attribute_type_position) offset = offsetof(MorphDelta, position);
                else if (attr->type == cgltf_attribute_type_normal && normal) offset = offsetof(MorphDelta, normal);
                else if (attr->type == cgltf_attribute_type_tangent && normal && tangent)
                    offset = offsetof(MorphDelta, tangent);
                else continue; /* texture coordinate and colour targets aren't supported */
                if (attr->data->count < vertex_count || cgltf_num_components(attr->data->type) != 3) continue;
                cgltf_accessor_unpack_floats(attr->data, tmp, 3 * (cgltf_size)vertex_count);
                for (uint32_t v = 0; v < vertex_count; ++v) {
                    memcpy((char*)&deltas[v * targets + t] + offset, &tmp[3 * v], sizeof(float) * 3);
                }
            }
        }
        model_builder_add_morph_targets(&lc->builder, prim_index, deltas, targets);
        free(deltas);
        free(tmp);
    }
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

/* False if a vertex names a joint the skin doesn't have (a malformed file):
 * the shader would read past the skin's joint matrices. */
static bool joints_in_range(const LoadContext* lc, const Primitive* prim, const Skin* skin) {
    for (uint32_t i = 0; i < prim->vertex_count; ++i) {
        const SkinVertex* sv = &lc->builder.skin_vertices[prim->first_skin_vertex + (int32_t)i];
        for (int k = 0; k < 4; ++k) {
            if (sv->joints[k] >= skin->joint_count) return false;
        }
    }
    return true;
}

/* The bind-pose box of the vertices each joint moves (see model_pose_update). */
static void expand_joint_bounds(LoadContext* lc, const Primitive* prim, const Skin* skin) {
    const ModelBuilder* b = &lc->builder;
    for (uint32_t i = 0; i < prim->vertex_count; ++i) {
        const float* p = b->vertices[prim->vertex_offset + (int32_t)i].position;
        /* Where morph targets can take the vertex (assuming weights in 0..1). */
        Vec3 lo = vec3(p[0], p[1], p[2]), hi = lo;
        for (uint32_t t = 0; t < prim->morph_target_count; ++t) {
            const float* d = b->morph_deltas[prim->first_morph_delta + i * prim->morph_target_count + t].position;
            lo = vec3_add(lo, vec3(fminf(d[0], 0.0f), fminf(d[1], 0.0f), fminf(d[2], 0.0f)));
            hi = vec3_add(hi, vec3(fmaxf(d[0], 0.0f), fmaxf(d[1], 0.0f), fmaxf(d[2], 0.0f)));
        }
        const SkinVertex* sv = &b->skin_vertices[prim->first_skin_vertex + (int32_t)i];
        for (int k = 0; k < 4; ++k) {
            if (sv->weights[k] <= 0.0f || sv->joints[k] >= skin->joint_count) continue;
            uint32_t j = skin->first_joint + sv->joints[k];
            lc->joint_min[j] = vec3(fminf(lc->joint_min[j].x, lo.x), fminf(lc->joint_min[j].y, lo.y),
                                    fminf(lc->joint_min[j].z, lo.z));
            lc->joint_max[j] = vec3(fmaxf(lc->joint_max[j].x, hi.x), fmaxf(lc->joint_max[j].y, hi.y),
                                    fmaxf(lc->joint_max[j].z, hi.z));
        }
    }
}

/* KHR_lights_punctual: the node places the light; it shines down the node's -Z. */
static void add_light(LoadContext* lc, const cgltf_node* node) {
    const cgltf_light* in = node->light;
    Light light = {
        .color = vec3(in->color[0], in->color[1], in->color[2]),
        .intensity = in->intensity,
        .range = in->range > 0.0f ? in->range : 0.0f,
    };
    switch (in->type) {
    case cgltf_light_type_directional: light.type = LIGHT_DIRECTIONAL; break;
    case cgltf_light_type_point: light.type = LIGHT_POINT; break;
    case cgltf_light_type_spot:
        light.type = LIGHT_SPOT;
        /* The spec's defaults are 0 and pi/4 (cgltf fills them in); keep inner <= outer. */
        light.outer_cone = fminf(fmaxf(in->spot_outer_cone_angle, 1e-3f), VM_PI * 0.5f);
        light.inner_cone = fminf(fmaxf(in->spot_inner_cone_angle, 0.0f), light.outer_cone);
        break;
    default: return;
    }
    Mat4 world;
    cgltf_node_transform_world(node, world.m);
    uint32_t node_index = lc->animated ? lc->node_map[cgltf_node_index(lc->data, node)] : MODEL_NO_NODE;
    model_builder_add_light(&lc->builder, &light, world, node_index);
}

static void add_node(LoadContext* lc, const cgltf_node* node, int depth) {
    if (depth > 256) return; /* guard against cyclic (invalid) hierarchies */
    if (node->mesh) {
        Mat4 world;
        cgltf_node_transform_world(node, world.m); /* column-major, like Mat4 */
        cgltf_size mesh_index = cgltf_mesh_index(lc->data, node->mesh);
        uint32_t node_index = lc->animated ? lc->node_map[cgltf_node_index(lc->data, node)] : MODEL_NO_NODE;
        int32_t skin = lc->animated && node->skin ? (int32_t)cgltf_skin_index(lc->data, node->skin) : -1;
        for (uint32_t i = 0; i < lc->mesh_prim_count[mesh_index]; ++i) {
            uint32_t p = lc->mesh_first_prim[mesh_index] + i;
            const Primitive* prim = &lc->builder.primitives[p];
            bool skinned = skin >= 0 && prim->first_skin_vertex >= 0;
            if (skinned && !joints_in_range(lc, prim, &lc->skins[skin])) {
                LOG_WARN("A primitive refers to joints its skin doesn't have; drawing it unskinned");
                skinned = false;
            }
            if (skinned) {
                /* Skinned: the joints place it; the node's own transform is ignored (glTF spec). */
                model_builder_add_node_draw(&lc->builder, p, mat4_identity(), node_index, skin);
                expand_joint_bounds(lc, prim, &lc->skins[skin]);
            } else {
                model_builder_add_node_draw(&lc->builder, p, world, node_index, -1);
            }
        }
    }
    if (node->light) add_light(lc, node);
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
 * Hierarchy, skins and animations
 * ------------------------------------------------------------------------- */

/* Numbers the nodes so that parents come before their children. */
static void add_hierarchy_node(LoadContext* lc, const cgltf_node* node, int32_t parent, int depth) {
    cgltf_size index = cgltf_node_index(lc->data, node);
    if (depth > 256 || lc->node_map[index] != MODEL_NO_NODE) return;
    uint32_t id = lc->node_count++;
    lc->node_map[index] = id;
    ModelNode* n = &lc->nodes[id];
    snprintf(n->name, sizeof(n->name), "%s", node->name ? node->name : "");
    n->parent = parent;
    n->translation = node->has_translation ? vec3(node->translation[0], node->translation[1], node->translation[2])
                                           : vec3(0.0f, 0.0f, 0.0f);
    n->rotation = node->has_rotation
                      ? vec4(node->rotation[0], node->rotation[1], node->rotation[2], node->rotation[3])
                      : vec4(0.0f, 0.0f, 0.0f, 1.0f);
    n->scale = node->has_scale ? vec3(node->scale[0], node->scale[1], node->scale[2]) : vec3(1.0f, 1.0f, 1.0f);
    cgltf_node_transform_local(node, n->rest_local.m);

    /* Morph target weights: the node's own, or else its mesh's, or else 0. */
    if (node->mesh && node->mesh->primitives_count > 0 && node->mesh->primitives[0].targets_count > 0) {
        uint32_t count = (uint32_t)node->mesh->primitives[0].targets_count;
        n->first_weight = lc->weight_count;
        n->weight_count = count;
        const cgltf_float* rest = node->weights_count == count         ? node->weights
                                  : node->mesh->weights_count == count ? node->mesh->weights
                                                                       : NULL;
        for (uint32_t w = 0; w < count; ++w) lc->rest_weights[lc->weight_count++] = rest ? rest[w] : 0.0f;
    }
    for (cgltf_size i = 0; i < node->children_count; ++i) {
        add_hierarchy_node(lc, node->children[i], (int32_t)id, depth + 1);
    }
}

static void load_hierarchy(LoadContext* lc) {
    const cgltf_data* data = lc->data;
    lc->nodes = calloc(data->nodes_count + 1, sizeof(ModelNode));
    size_t max_weights = 1;
    for (cgltf_size i = 0; i < data->nodes_count; ++i) {
        const cgltf_mesh* mesh = data->nodes[i].mesh;
        if (mesh && mesh->primitives_count > 0) max_weights += mesh->primitives[0].targets_count;
    }
    lc->rest_weights = calloc(max_weights, sizeof(float));
    if (!lc->nodes || !lc->rest_weights) FATAL("Out of memory");
    for (cgltf_size i = 0; i < data->nodes_count; ++i) {
        if (!data->nodes[i].parent) add_hierarchy_node(lc, &data->nodes[i], -1, 0);
    }
}

static void load_skins(LoadContext* lc) {
    const cgltf_data* data = lc->data;
    for (cgltf_size s = 0; s < data->skins_count; ++s) lc->joint_count += (uint32_t)data->skins[s].joints_count;
    uint32_t n = lc->joint_count + 1;
    lc->skins = calloc(data->skins_count + 1, sizeof(Skin));
    lc->joint_nodes = calloc(n, sizeof(uint32_t));
    lc->inverse_bind = malloc(n * sizeof(Mat4));
    lc->joint_min = malloc(n * sizeof(Vec3));
    lc->joint_max = malloc(n * sizeof(Vec3));
    if (!lc->skins || !lc->joint_nodes || !lc->inverse_bind || !lc->joint_min || !lc->joint_max) {
        FATAL("Out of memory");
    }

    uint32_t next = 0;
    for (cgltf_size s = 0; s < data->skins_count; ++s) {
        const cgltf_skin* skin = &data->skins[s];
        lc->skins[s] = (Skin){.first_joint = next, .joint_count = (uint32_t)skin->joints_count};
        for (cgltf_size j = 0; j < skin->joints_count; ++j, ++next) {
            uint32_t node = lc->node_map[cgltf_node_index(data, skin->joints[j])];
            lc->joint_nodes[next] = node != MODEL_NO_NODE ? node : 0;
            lc->inverse_bind[next] = mat4_identity();
            if (skin->inverse_bind_matrices) {
                cgltf_accessor_read_float(skin->inverse_bind_matrices, j, lc->inverse_bind[next].m, 16);
            }
            /* Empty until a skinned primitive's vertices expand it. */
            lc->joint_min[next] = vec3(FLT_MAX, FLT_MAX, FLT_MAX);
            lc->joint_max[next] = vec3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
        }
    }
}

/* Reads an accessor's floats into a new array. */
static float* unpack_floats(const cgltf_accessor* acc, cgltf_size* out_count) {
    cgltf_size count = acc->count * cgltf_num_components(acc->type);
    float* values = malloc(sizeof(float) * (count ? count : 1));
    if (!values) FATAL("Out of memory");
    cgltf_accessor_unpack_floats(acc, values, count);
    *out_count = count;
    return values;
}

static void load_animations(LoadContext* lc) {
    const cgltf_data* data = lc->data;
    lc->animations = calloc(data->animations_count + 1, sizeof(Animation));
    if (!lc->animations) FATAL("Out of memory");

    for (cgltf_size a = 0; a < data->animations_count; ++a) {
        const cgltf_animation* src = &data->animations[a];
        Animation* anim = &lc->animations[lc->animation_count++];
        snprintf(anim->name, sizeof(anim->name), "%s", src->name ? src->name : "");
        anim->samplers = calloc(src->samplers_count + 1, sizeof(AnimationSampler));
        anim->channels = calloc(src->channels_count + 1, sizeof(AnimationChannel));
        cgltf_size* value_counts = calloc(src->samplers_count + 1, sizeof(cgltf_size));
        if (!anim->samplers || !anim->channels || !value_counts) FATAL("Out of memory");

        for (cgltf_size s = 0; s < src->samplers_count; ++s) {
            const cgltf_animation_sampler* in = &src->samplers[s];
            AnimationSampler* out = &anim->samplers[anim->sampler_count++];
            cgltf_size time_count, value_count;
            out->times = unpack_floats(in->input, &time_count);
            out->values = unpack_floats(in->output, &value_count);
            value_counts[s] = value_count;
            out->key_count = (uint32_t)time_count;
            out->components = (uint32_t)cgltf_num_components(in->output->type);
            out->interpolation = in->interpolation == cgltf_interpolation_type_step           ? ANIMATION_STEP
                                 : in->interpolation == cgltf_interpolation_type_cubic_spline ? ANIMATION_CUBIC
                                                                                              : ANIMATION_LINEAR;
            /* Enough values for every key? (Weights samplers are checked per channel.) */
            size_t per_key = (size_t)out->components * (out->interpolation == ANIMATION_CUBIC ? 3 : 1);
            if (time_count == 0 || value_count < per_key * time_count) out->key_count = 0;
            if (out->key_count > 0 && out->times[out->key_count - 1] > anim->duration) {
                anim->duration = out->times[out->key_count - 1];
            }
        }

        for (cgltf_size c = 0; c < src->channels_count; ++c) {
            const cgltf_animation_channel* in = &src->channels[c];
            uint32_t node = in->target_node ? lc->node_map[cgltf_node_index(data, in->target_node)] : MODEL_NO_NODE;
            uint32_t sampler = (uint32_t)(in->sampler - src->samplers);
            AnimationPath path;
            uint32_t components;
            switch (in->target_path) {
                case cgltf_animation_path_type_translation: path = ANIMATION_TRANSLATION, components = 3; break;
                case cgltf_animation_path_type_rotation: path = ANIMATION_ROTATION, components = 4; break;
                case cgltf_animation_path_type_scale: path = ANIMATION_SCALE, components = 3; break;
                case cgltf_animation_path_type_weights: {
                    /* One value per morph target per key (three with cubic tangents). */
                    if (node == MODEL_NO_NODE || sampler >= anim->sampler_count) continue;
                    AnimationSampler* s = &anim->samplers[sampler];
                    components = lc->nodes[node].weight_count;
                    size_t per_key = (size_t)components * (s->interpolation == ANIMATION_CUBIC ? 3 : 1);
                    if (components == 0 || value_counts[sampler] < per_key * s->key_count) continue;
                    s->components = components;
                    path = ANIMATION_WEIGHTS;
                    break;
                }
                default: continue;
            }
            if (node == MODEL_NO_NODE || sampler >= anim->sampler_count || anim->samplers[sampler].key_count == 0 ||
                anim->samplers[sampler].components != components) {
                continue;
            }
            anim->channels[anim->channel_count++] = (AnimationChannel){node, path, sampler};
        }
        free(value_counts);
    }
}

/* Gives the hierarchy, skins and animations to the finished model. */
static void hand_over_animation(LoadContext* lc, Model* out) {
    out->nodes = lc->nodes;
    out->node_count = lc->node_count;
    out->skins = lc->skins;
    out->skin_count = (uint32_t)lc->data->skins_count;
    out->joint_nodes = lc->joint_nodes;
    out->inverse_bind_matrices = lc->inverse_bind;
    out->joint_bounds_min = lc->joint_min;
    out->joint_bounds_max = lc->joint_max;
    out->joint_count = lc->joint_count;
    out->animations = lc->animations;
    out->animation_count = lc->animation_count;
    out->rest_weights = lc->rest_weights;
    out->weight_count = lc->weight_count;
    lc->rest_weights = NULL;
    lc->nodes = NULL;
    lc->skins = NULL;
    lc->joint_nodes = NULL;
    lc->inverse_bind = NULL;
    lc->joint_min = lc->joint_max = NULL;
    lc->animations = NULL;
    lc->animation_count = 0;
}

static void free_animation(LoadContext* lc) {
    free(lc->node_map);
    free(lc->nodes);
    free(lc->skins);
    free(lc->joint_nodes);
    free(lc->inverse_bind);
    free(lc->joint_min);
    free(lc->joint_max);
    free(lc->rest_weights);
    for (uint32_t a = 0; a < lc->animation_count; ++a) {
        for (uint32_t s = 0; s < lc->animations[a].sampler_count; ++s) {
            free(lc->animations[a].samplers[s].times);
            free(lc->animations[a].samplers[s].values);
        }
        free(lc->animations[a].samplers);
        free(lc->animations[a].channels);
    }
    free(lc->animations);
}

/* ---------------------------------------------------------------------------
 * Entry point
 * ------------------------------------------------------------------------- */

static bool check_required_extensions(const cgltf_data* data) {
    static const char* const supported[] = {
        "KHR_materials_pbrSpecularGlossiness", "KHR_mesh_quantization",      "KHR_materials_emissive_strength",
        "KHR_lights_punctual",                 "KHR_texture_transform",      "KHR_materials_ior",
        "KHR_materials_clearcoat",             "KHR_materials_sheen",        "KHR_materials_transmission",
        "KHR_materials_volume",                "KHR_materials_iridescence",  "KHR_materials_anisotropy"};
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

/* cgltf reads the .gltf/.glb and its buffers through these, so they come
 * from wherever file_read_all finds files: on Android, from inside the APK. */
static cgltf_result read_file(const cgltf_memory_options* memory, const cgltf_file_options* file, const char* path,
                              cgltf_size* size, void** data) {
    (void)memory;
    (void)file;
    size_t n = 0;
    *data = file_read_all(path, &n);
    *size = n;
    return *data ? cgltf_result_success : cgltf_result_file_not_found;
}

static void release_file(const cgltf_memory_options* memory, const cgltf_file_options* file, void* data) {
    (void)memory;
    (void)file;
    free(data);
}

static bool load(Renderer* r, const char* path, Model* out, bool keep_geometry) {
    double start = window_time();
    cgltf_options options = {.file = {.read = read_file, .release = release_file}};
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
    uint64_t texture_bytes = r->ctx.texture_bytes, texture_bytes_rgba8 = r->ctx.texture_bytes_rgba8;
    double decode_seconds = r->ctx.texture_decode_seconds, create_seconds = r->ctx.texture_create_seconds;
    double encode_seconds = r->ctx.texture_encode_seconds;
    uint32_t cache_hits = r->ctx.texture_cache_hits;
    model_builder_init(&lc.builder);
    lc.builder.keep_geometry = keep_geometry;
    for (int space = 0; space < TEXTURE_USE_COUNT; ++space) {
        lc.image_textures[space] = malloc(sizeof(int32_t) * (data->images_count + 1));
        lc.image_attempted[space] = calloc(data->images_count + 1, sizeof(bool));
        if (!lc.image_textures[space] || !lc.image_attempted[space]) FATAL("Out of memory");
        for (cgltf_size i = 0; i < data->images_count; ++i) lc.image_textures[space][i] = -1;
    }
    lc.image_files = calloc(data->images_count + 1, sizeof(void*));
    lc.image_sizes = calloc(data->images_count + 1, sizeof(size_t));
    lc.image_owned = calloc(data->images_count + 1, sizeof(void*));
    lc.image_read = calloc(data->images_count + 1, sizeof(bool));
    lc.image_job = malloc(sizeof(int32_t) * (data->images_count + 1));
    if (!lc.image_files || !lc.image_sizes || !lc.image_owned || !lc.image_read || !lc.image_job) {
        FATAL("Out of memory");
    }
    for (cgltf_size i = 0; i < data->images_count; ++i) lc.image_job[i] = -1;
    lc.mesh_first_prim = calloc(data->meshes_count + 1, sizeof(uint32_t));
    lc.mesh_prim_count = calloc(data->meshes_count + 1, sizeof(uint32_t));
    if (!lc.mesh_first_prim || !lc.mesh_prim_count) FATAL("Out of memory");

    lc.animated = data->skins_count > 0 || data->animations_count > 0;
    for (cgltf_size m = 0; m < data->meshes_count; ++m) {
        for (cgltf_size p = 0; p < data->meshes[m].primitives_count; ++p) {
            if (data->meshes[m].primitives[p].targets_count > 0) lc.animated = true; /* morph targets */
        }
    }
    if (lc.animated) {
        lc.node_map = malloc(sizeof(uint32_t) * (data->nodes_count + 1));
        if (!lc.node_map) FATAL("Out of memory");
        for (cgltf_size i = 0; i < data->nodes_count; ++i) lc.node_map[i] = MODEL_NO_NODE;
        load_hierarchy(&lc);
        load_skins(&lc);
        load_animations(&lc);
    }
    prefetch_images(&lc);
    load_materials(&lc);
    image_decoder_finish(lc.decoder);
    for (cgltf_size i = 0; i < data->images_count; ++i) free(lc.image_owned[i]);
    free(lc.image_files);
    free(lc.image_sizes);
    free(lc.image_owned);
    free(lc.image_read);
    free(lc.image_job);
    load_meshes(&lc);
    add_scene(&lc);

    bool ok = lc.builder.draw_count > 0;
    if (ok) {
        uint32_t vertices = lc.builder.vertex_count, triangles = lc.builder.index_count / 3;
        model_builder_finish(&lc.builder, r, out);
        if (lc.animated) hand_over_animation(&lc, out);
        LOG_INFO("Loaded '%s': %u draws, %u primitives, %u materials, %u textures, %u vertices, %u triangles "
                 "(%.2f s)",
                 path, out->draw_count, out->primitive_count, out->material_count, out->texture_count, vertices,
                 triangles, window_time() - start);
        if (out->texture_count) {
            const double mib = 1.0 / (1024.0 * 1024.0);
            uint32_t later = 0;
            for (uint32_t i = 0; i < out->texture_count; ++i) later += texture_job_pending(&out->textures[i]);
            LOG_INFO("  Textures: %.1f MiB, compression %s (%.1f MiB as RGBA8), %u of %u from the cache, %u to "
                     "compress in the background; %.2f s decoding images, %.2f s making textures (%.2f s of it "
                     "encoding)",
                     (double)(r->ctx.texture_bytes - texture_bytes) * mib,
                     texture_compression_name((TextureCompression)r->ctx.texture_compression),
                     (double)(r->ctx.texture_bytes_rgba8 - texture_bytes_rgba8) * mib,
                     r->ctx.texture_cache_hits - cache_hits, out->texture_count, later,
                     r->ctx.texture_decode_seconds - decode_seconds, r->ctx.texture_create_seconds - create_seconds,
                     r->ctx.texture_encode_seconds - encode_seconds);
        }
        if (out->light_count) {
            uint32_t counts[3] = {0};
            for (uint32_t i = 0; i < out->light_count; ++i) ++counts[out->lights[i].light.type];
            LOG_INFO("  %u lights: %u directional, %u point, %u spot", out->light_count, counts[LIGHT_DIRECTIONAL],
                     counts[LIGHT_POINT], counts[LIGHT_SPOT]);
        }
        if (out->skin_count || out->animation_count || out->weight_count) {
            LOG_INFO("  %u nodes, %u skins (%u joints), %u morph targets, %u animations", out->node_count,
                     out->skin_count, out->joint_count, out->morph_target_count, out->animation_count);
            for (uint32_t a = 0; a < out->animation_count; ++a) {
                LOG_INFO("  animation %u: '%s', %.2f s", a, out->animations[a].name, out->animations[a].duration);
            }
        }
    } else {
        LOG_ERROR("'%s' contains nothing to draw", path);
    }

    model_builder_free(&lc.builder, &r->ctx);
    for (int space = 0; space < TEXTURE_USE_COUNT; ++space) {
        free(lc.image_textures[space]);
        free(lc.image_attempted[space]);
    }
    free(lc.mesh_first_prim);
    free(lc.mesh_prim_count);
    free(lc.packed);
    free_animation(&lc);
    cgltf_free(data);
    return ok;
}

bool gltf_load(Renderer* r, const char* path, Model* out) {
    return load(r, path, out, false);
}

bool gltf_load_with_geometry(Renderer* r, const char* path, Model* out) {
    return load(r, path, out, true);
}
