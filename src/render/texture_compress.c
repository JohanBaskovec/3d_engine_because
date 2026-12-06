#include "render/texture_compress.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/array.h"
#include "core/file.h"
#include "core/log.h"
#include "platform/window.h"
#include "render/astc.h"
#include "render/gpu_resources.h"
#include "render/pipeline.h"
#include "render/texture_cache.h"

#define MAX_MIPS 16

/* ASTC's footprints (square), each with its two-partition patterns in the
 * encoder's tables. */
#define ASTC_FOOTPRINTS 4
static const uint32_t k_astc_sides[ASTC_FOOTPRINTS] = {4, 5, 6, 8};
#define ASTC_CANDIDATES 4

/* Background encodes (texture_job_step) under way at once, each with its own
 * descriptor set: a set may not change while a frame in flight uses it. */
#define JOB_SETS 16

typedef struct TextureEncoder {
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool pool; /* the set below, and JOB_SETS that jobs take and give back */
    VkDescriptorSet set; /* rewritten for each texture: the last one's work has finished by then */
    uint32_t job_sets;   /* taken by jobs */
    VkSampler sampler;   /* nearest: the shader only uses texelFetch */
    Pipeline pipelines[TEXTURE_BLOCK_FORMAT_COUNT][2]; /* [format][srgb], made when first needed */
    bool made[TEXTURE_BLOCK_FORMAT_COUNT][2];
    GpuBuffer tables; /* ASTC's tables (astc_tables_create) */
    uint32_t pattern_first[ASTC_FOOTPRINTS], pattern_count[ASTC_FOOTPRINTS];
    /* Where each ASTC format's modes with a grid smaller than the block have
     * their tables (0: a full grid). */
    uint32_t decimation[TEXTURE_BLOCK_FORMAT_COUNT][ASTC_CANDIDATES];
} TextureEncoder;

typedef struct EncoderPush {
    uint32_t level, blocks_x, blocks_y, offset;
    int32_t width, height;
    uint32_t first_row; /* in blocks: where this dispatch starts */
} EncoderPush;

TextureCompression texture_compression_supported(const VkPhysicalDeviceFeatures* features) {
    if (features->textureCompressionBC) return TEXTURE_COMPRESSION_BC;
    if (features->textureCompressionASTC_LDR) return TEXTURE_COMPRESSION_ASTC;
    if (features->textureCompressionETC2) return TEXTURE_COMPRESSION_ETC2;
    return TEXTURE_COMPRESSION_NONE;
}

const char* texture_compression_name(TextureCompression c) {
    switch (c) {
        case TEXTURE_COMPRESSION_BC: return "BC1/BC3/BC5";
        case TEXTURE_COMPRESSION_ETC2: return "ETC2/EAC";
        case TEXTURE_COMPRESSION_ASTC: return "ASTC (EAC RG11 for normal maps)";
        default: return "off (RGBA8)";
    }
}

static VkFormat block_vk_format(TextureBlockFormat format, bool srgb) {
    switch (format) {
        case TEXTURE_BLOCK_BC1: return srgb ? VK_FORMAT_BC1_RGB_SRGB_BLOCK : VK_FORMAT_BC1_RGB_UNORM_BLOCK;
        case TEXTURE_BLOCK_BC3: return srgb ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK;
        case TEXTURE_BLOCK_BC5: return VK_FORMAT_BC5_UNORM_BLOCK;
        case TEXTURE_BLOCK_ETC2_RGB:
            return srgb ? VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK : VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
        case TEXTURE_BLOCK_ETC2_RGBA:
            return srgb ? VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK : VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
        case TEXTURE_BLOCK_ASTC_RGB_4X4:
        case TEXTURE_BLOCK_ASTC_RGBA_4X4: return srgb ? VK_FORMAT_ASTC_4x4_SRGB_BLOCK : VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
        case TEXTURE_BLOCK_ASTC_RGB_5X5: return srgb ? VK_FORMAT_ASTC_5x5_SRGB_BLOCK : VK_FORMAT_ASTC_5x5_UNORM_BLOCK;
        case TEXTURE_BLOCK_ASTC_RGB_6X6: return srgb ? VK_FORMAT_ASTC_6x6_SRGB_BLOCK : VK_FORMAT_ASTC_6x6_UNORM_BLOCK;
        case TEXTURE_BLOCK_ASTC_RGB_8X8: return srgb ? VK_FORMAT_ASTC_8x8_SRGB_BLOCK : VK_FORMAT_ASTC_8x8_UNORM_BLOCK;
        default: return VK_FORMAT_EAC_R11G11_UNORM_BLOCK;
    }
}

/* Bytes per block: 8 for one 64-bit block, 16 for two or an ASTC block. */
static uint32_t block_bytes(TextureBlockFormat format) {
    return format == TEXTURE_BLOCK_BC1 || format == TEXTURE_BLOCK_ETC2_RGB ? 8u : 16u;
}

/* A block's footprint in texels (square): 4 but for the larger ASTC ones. */
static uint32_t block_side(TextureBlockFormat format) {
    switch (format) {
        case TEXTURE_BLOCK_ASTC_RGB_5X5: return 5;
        case TEXTURE_BLOCK_ASTC_RGB_6X6: return 6;
        case TEXTURE_BLOCK_ASTC_RGB_8X8: return 8;
        default: return 4;
    }
}

/* The ASTC modes each block of a format tries (keeping the closest): a
 * weight grid, the weights' range, the partitions, two planes (alpha with
 * weights of its own); astc_mode_make works out the endpoints' range from
 * what's left. Picked by measuring on Sponza's textures (README, "How
 * texture compression works"): two partitions where the bits allow them,
 * grids smaller than the block where the block is large. */
typedef struct AstcCandidate {
    uint8_t grid, weights, partitions; /* partitions 0: none */
    bool dual;
} AstcCandidate;

static const AstcCandidate k_astc_candidates[][ASTC_CANDIDATES] = {
    /* RGB 4x4 */ {{4, 12, 1, false}, {4, 5, 2, false}, {4, 6, 2, false}, {0, 0, 0, false}},
    /* RGBA 4x4 */ {{4, 10, 1, false}, {4, 4, 1, true}, {0, 0, 0, false}, {0, 0, 0, false}},
    /* RGB 5x5 */ {{5, 8, 1, false}, {5, 6, 1, false}, {5, 3, 2, false}, {4, 5, 2, false}},
    /* RGB 6x6 */ {{6, 4, 1, false}, {6, 5, 1, false}, {5, 8, 1, false}, {5, 3, 2, false}},
    /* RGB 8x8 */ {{7, 3, 1, false}, {6, 5, 1, false}, {6, 4, 1, false}, {8, 2, 1, false}},
};
_Static_assert(ARRAY_COUNT(k_astc_candidates) == TEXTURE_BLOCK_FORMAT_COUNT - TEXTURE_BLOCK_ASTC_RGB_4X4,
               "a list of ASTC modes per ASTC format");

/* The modes of an ASTC format (unused ones zeroed); false if one can't be
 * made. */
static bool astc_modes(TextureBlockFormat format, AstcMode modes[ASTC_CANDIDATES]) {
    const AstcCandidate* list = k_astc_candidates[format - TEXTURE_BLOCK_ASTC_RGB_4X4];
    bool alpha = format == TEXTURE_BLOCK_ASTC_RGBA_4X4;
    memset(modes, 0, sizeof(AstcMode) * ASTC_CANDIDATES);
    for (uint32_t i = 0; i < ASTC_CANDIDATES; ++i) {
        if (list[i].partitions &&
            !astc_mode_make(list[i].grid, list[i].grid, list[i].partitions, alpha, list[i].dual, list[i].weights,
                            &modes[i])) {
            return false;
        }
    }
    return true;
}

/* Whether any texel is less than opaque: then the format keeps alpha. */
static bool has_alpha(const uint8_t* pixels, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        if (pixels[i * 4 + 3] != 255) return true;
    }
    return false;
}

/* The ASTC format for a texture: 4x4 with alpha, else the chosen footprint. */
static TextureBlockFormat astc_format(const GpuContext* ctx, bool alpha) {
    if (alpha) return TEXTURE_BLOCK_ASTC_RGBA_4X4;
    switch (ctx->astc_block) {
        case 4: return TEXTURE_BLOCK_ASTC_RGB_4X4;
        case 6: return TEXTURE_BLOCK_ASTC_RGB_6X6;
        case 8: return TEXTURE_BLOCK_ASTC_RGB_8X8;
        default: return TEXTURE_BLOCK_ASTC_RGB_5X5;
    }
}

/* TEXTURE_BLOCK_FORMAT_COUNT: none fits, keep it RGBA8. */
static TextureBlockFormat choose_format(const GpuContext* ctx, TextureUse use, bool alpha) {
    TextureCompression c = (TextureCompression)ctx->texture_compression;
    bool bc = c == TEXTURE_COMPRESSION_BC;
    if (use == TEXTURE_USE_NORMAL) {
        if (c == TEXTURE_COMPRESSION_ASTC && !ctx->texture_etc2) return TEXTURE_BLOCK_FORMAT_COUNT;
        return bc ? TEXTURE_BLOCK_BC5 : TEXTURE_BLOCK_EAC_RG;
    }
    if (c == TEXTURE_COMPRESSION_ASTC) return astc_format(ctx, alpha);
    if (alpha) return bc ? TEXTURE_BLOCK_BC3 : TEXTURE_BLOCK_ETC2_RGBA;
    return bc ? TEXTURE_BLOCK_BC1 : TEXTURE_BLOCK_ETC2_RGB;
}

/* The feature only promises the formats exist; check they can be sampled
 * with filtering and filled by a copy, as every texture is. */
static bool format_usable(GpuContext* ctx, VkFormat format) {
    VkFormatProperties props;
    vkGetPhysicalDeviceFormatProperties(ctx->physical_device, format, &props);
    const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                        VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    return (props.optimalTilingFeatures & needed) == needed;
}

/* A growing array of the tables' words. */
typedef struct Words {
    uint32_t* data;
    uint32_t count, capacity;
} Words;

static uint32_t words_add(Words* w, uint32_t value) {
    if (w->count == w->capacity) {
        w->capacity = w->capacity ? w->capacity * 2 : 4096;
        w->data = realloc(w->data, w->capacity * sizeof(uint32_t));
        if (!w->data) FATAL("Out of memory");
    }
    w->data[w->count] = value;
    return w->count++;
}

/* ASTC's tables, made once from astc.c, for texture_encode.comp to read
 * (so it needn't repeat the specification's formulas, nor search):
 *
 * - words 0..256: where each endpoint range's tables start (by range), then
 *   257..289 each weight range's. An endpoint range's are the nearest code
 *   to each value 0..255, then what each code means; a weight range's the
 *   same for weights 0..64;
 * - per footprint, the two-partition patterns: seed, a bit per texel in
 *   partition 1 (64 bits), a spare word. Of the 1024 seeds, those that put
 *   every texel in one partition are left out, and so are repeats (a
 *   pattern counts once with its partitions swapped, as the encoder tries
 *   it both ways round): 437 are left for 4x4 blocks, more for larger ones;
 * - per grid smaller than its block that a format uses, the least-squares
 *   matrix (points x texels, floats) and per texel its first grid point and
 *   fractions (astc_infill: point | x fraction << 8 | y fraction << 12). */
static void astc_tables_create(GpuContext* ctx, TextureEncoder* e) {
    static const uint32_t k_ranges[] = {2,  3,  4,  5,  6,  8,   10,  12,  16,  20, 24,
                                        32, 40, 48, 64, 80, 96, 128, 160, 192, 256};
    Words w = {0};
    for (uint32_t i = 0; i < 257 + 33; ++i) words_add(&w, 0);
    for (uint32_t r = 0; r < ARRAY_COUNT(k_ranges); ++r) {
        uint32_t range = k_ranges[r];
        if (range >= 6) {
            w.data[range] = w.count;
            for (uint32_t v = 0; v < 256; ++v) words_add(&w, astc_endpoint_code(v, range));
            for (uint32_t c = 0; c < range; ++c) words_add(&w, astc_endpoint_value(c, range));
        }
        if (range <= 32) {
            w.data[257 + range] = w.count;
            for (uint32_t v = 0; v <= 64; ++v) words_add(&w, astc_weight_code(v, range));
            for (uint32_t c = 0; c < range; ++c) words_add(&w, astc_weight_value(c, range));
        }
    }

    for (uint32_t f = 0; f < ASTC_FOOTPRINTS; ++f) {
        uint32_t side = k_astc_sides[f], texels = side * side, first = w.count;
        uint64_t all = texels == 64 ? ~0ull : (1ull << texels) - 1;
        e->pattern_first[f] = first;
        for (uint32_t seed = 0; seed < 1024; ++seed) {
            uint64_t mask = 0;
            for (uint32_t i = 0; i < texels; ++i) {
                mask |= (uint64_t)astc_partition(seed, i % side, i / side, 2, texels < 32) << i;
            }
            bool skip = mask == 0 || mask == all;
            for (uint32_t k = first; k < w.count && !skip; k += 4) {
                uint64_t seen = (uint64_t)w.data[k + 2] << 32 | w.data[k + 1];
                skip = seen == mask || seen == (mask ^ all);
            }
            if (skip) continue;
            words_add(&w, seed);
            words_add(&w, (uint32_t)mask);
            words_add(&w, (uint32_t)(mask >> 32));
            words_add(&w, 0);
        }
        e->pattern_count[f] = (w.count - first) / 4;
    }

    static float matrix[64 * 64];
    for (uint32_t format = TEXTURE_BLOCK_ASTC_RGB_4X4; format < TEXTURE_BLOCK_FORMAT_COUNT; ++format) {
        const AstcCandidate* list = k_astc_candidates[format - TEXTURE_BLOCK_ASTC_RGB_4X4];
        uint32_t side = block_side((TextureBlockFormat)format), texels = side * side;
        for (uint32_t c = 0; c < ASTC_CANDIDATES; ++c) {
            uint32_t grid = list[c].grid;
            if (!list[c].partitions || grid == side) continue;
            /* The same grid in the same footprint shares its tables. */
            uint32_t found = 0;
            for (uint32_t f2 = TEXTURE_BLOCK_ASTC_RGB_4X4; f2 <= format && !found; ++f2) {
                const AstcCandidate* other = k_astc_candidates[f2 - TEXTURE_BLOCK_ASTC_RGB_4X4];
                for (uint32_t c2 = 0; c2 < ASTC_CANDIDATES && !found; ++c2) {
                    if (e->decimation[f2][c2] && other[c2].grid == grid && block_side((TextureBlockFormat)f2) == side) {
                        found = e->decimation[f2][c2];
                    }
                }
            }
            if (!found) {
                if (!astc_decimation_matrix(side, side, grid, grid, matrix)) FATAL("No ASTC grid %u in %u", grid, side);
                found = w.count;
                for (uint32_t i = 0; i < grid * grid * texels; ++i) {
                    uint32_t bits;
                    memcpy(&bits, &matrix[i], sizeof(bits));
                    words_add(&w, bits);
                }
                for (uint32_t t = 0; t < texels; ++t) {
                    uint32_t index[4], share[4];
                    astc_infill(side, side, grid, grid, t % side, t / side, index, share);
                    /* The x fraction is the second point's share plus the
                     * fourth's (w01 + w11 = fx), the y one the third's plus
                     * the fourth's. */
                    words_add(&w, index[0] | (share[1] + share[3]) << 8 | (share[2] + share[3]) << 12);
                }
            }
            e->decimation[format][c] = found;
        }
    }
    gpu_buffer_create_device_local(ctx, w.data, w.count * sizeof(uint32_t), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                   &e->tables);
    free(w.data);
}

static TextureEncoder* encoder_get(GpuContext* ctx) {
    if (ctx->texture_encoder) return ctx->texture_encoder;
    TextureEncoder* e = calloc(1, sizeof(*e));
    if (!e) FATAL("Out of memory");
    VkDescriptorSetLayoutBinding bindings[3] = {
        {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
        {.binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
        {.binding = 2, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
    };
    VkDescriptorSetLayoutCreateInfo layout_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                   .bindingCount = ARRAY_COUNT(bindings),
                                                   .pBindings = bindings};
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &layout_info, NULL, &e->set_layout));
    /* 1 + JOB_SETS sets, each one sampled image and two storage buffers
     * (blocks, tables). Jobs give their sets back: FREE_DESCRIPTOR_SET. */
    VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 + JOB_SETS},
                                     {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * (1 + JOB_SETS)}};
    VkDescriptorPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                            .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
                                            .maxSets = 1 + JOB_SETS,
                                            .poolSizeCount = ARRAY_COUNT(sizes),
                                            .pPoolSizes = sizes};
    VK_CHECK(vkCreateDescriptorPool(ctx->device, &pool_info, NULL, &e->pool));
    VkDescriptorSetAllocateInfo alloc = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                         .descriptorPool = e->pool,
                                         .descriptorSetCount = 1,
                                         .pSetLayouts = &e->set_layout};
    VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, &e->set));
    VkSamplerCreateInfo sampler = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                   .magFilter = VK_FILTER_NEAREST,
                                   .minFilter = VK_FILTER_NEAREST,
                                   .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                                   .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                   .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                   .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                   .maxLod = VK_LOD_CLAMP_NONE};
    VK_CHECK(vkCreateSampler(ctx->device, &sampler, NULL, &e->sampler));
    astc_tables_create(ctx, e);
    ctx->texture_encoder = e;
    return e;
}

/* Words of shared memory per block for ASTC's scratch (texture_encode.comp):
 * the weight grid and the weights the texels want, 16 bits each, so a word
 * per texel (two with two planes). 1 for the other formats. */
static uint32_t scratch_words(TextureBlockFormat format) {
    if (format < TEXTURE_BLOCK_ASTC_RGB_4X4) return 1;
    uint32_t side = block_side(format);
    return format == TEXTURE_BLOCK_ASTC_RGBA_4X4 ? 2 * side * side : side * side;
}

/* Workgroups are 8 x 8 blocks, fewer rows where a block's texels and
 * scratch would take more shared memory than the GPU has. */
static uint32_t group_height(const GpuContext* ctx, TextureBlockFormat format) {
    uint32_t side = block_side(format), bytes = (side * side + scratch_words(format)) * 4;
    uint32_t h = 8;
    while (h > 1 && 8 * h * bytes > ctx->properties.limits.maxComputeSharedMemorySize) h /= 2;
    return h;
}

static const Pipeline* encoder_pipeline(GpuContext* ctx, TextureEncoder* e, TextureBlockFormat format, bool srgb) {
    Pipeline* p = &e->pipelines[format][srgb];
    if (!e->made[format][srgb]) {
        /* The constants of texture_encode.comp: format, sRGB, footprint; for
         * ASTC its modes (header and shape), the footprint's patterns; the
         * workgroup's height, the scratch's words; the modes' tables. */
        uint32_t side = block_side(format);
        uint32_t values[20] = {(uint32_t)format, srgb ? 1u : 0u, side, side};
        values[14] = group_height(ctx, format);
        values[15] = scratch_words(format);
        if (format >= TEXTURE_BLOCK_ASTC_RGB_4X4) {
            AstcMode modes[ASTC_CANDIDATES];
            if (!astc_modes(format, modes)) FATAL("No ASTC mode for texture format %u", (unsigned)format);
            for (uint32_t i = 0; i < ASTC_CANDIDATES; ++i) {
                const AstcMode* m = &modes[i];
                if (!m->header) continue;
                values[4 + 2 * i] = m->header;
                values[5 + 2 * i] = m->grid_w | m->grid_h << 4 | m->weight_range << 8 | m->endpoint_range << 14 |
                                    (m->partitions - 1) << 23 | (uint32_t)m->dual << 25 | (uint32_t)m->alpha << 26;
                values[16 + i] = e->decimation[format][i];
            }
            for (uint32_t f = 0; f < ASTC_FOOTPRINTS; ++f) {
                if (k_astc_sides[f] != side) continue;
                values[12] = e->pattern_first[f];
                values[13] = e->pattern_count[f];
            }
        }
        VkSpecializationMapEntry entries[ARRAY_COUNT(values)];
        for (uint32_t i = 0; i < ARRAY_COUNT(values); ++i) {
            entries[i] = (VkSpecializationMapEntry){i, i * (uint32_t)sizeof(uint32_t), sizeof(uint32_t)};
        }
        VkSpecializationInfo spec = {.mapEntryCount = ARRAY_COUNT(entries), .pMapEntries = entries,
                                     .dataSize = sizeof(values), .pData = values};
        pipeline_create_compute_specialized(ctx, SHADER_DIR "/texture_encode.comp.spv", &e->set_layout, 1,
                                            sizeof(EncoderPush), &spec, p);
        e->made[format][srgb] = true;
    }
    return p;
}

/* --- The guard ------------------------------------------------------------ */

/* Frames that must finish after the last texture was encoded before the
 * encoder counts as proven: a lost device can first show at a later
 * submission, as the frames in flight run after the encoding. */
#define GUARD_FRAMES 4

void texture_compression_guard_open(GpuContext* ctx, const char* dir) {
    ctx->texture_guard_path[0] = '\0';
    ctx->texture_guard_frames = 0;
    /* A hash (FNV-1a) of the encoder, which the guard and the cache key on. */
    size_t size = 0;
    uint8_t* spirv = file_read_all(SHADER_DIR "/texture_encode.comp.spv", &size);
    uint32_t hash = 2166136261u;
    for (size_t i = 0; spirv && i < size; ++i) hash = (hash ^ spirv[i]) * 16777619u;
    free(spirv);
    /* And the ASTC modes it's given: blocks change with them too. */
    const uint8_t* modes = (const uint8_t*)k_astc_candidates;
    for (size_t i = 0; i < sizeof(k_astc_candidates); ++i) hash = (hash ^ modes[i]) * 16777619u;
    ctx->texture_encoder_hash = hash;
    if (!dir || !dir[0] || ctx->texture_compression == TEXTURE_COMPRESSION_NONE) return;
    snprintf(ctx->texture_guard_path, sizeof(ctx->texture_guard_path), "%s/texture_compression_started", dir);
    /* The key: the driver's version and the encoder. */
    snprintf(ctx->texture_guard_key, sizeof(ctx->texture_guard_key), "driver %u encoder %08x",
             ctx->properties.driverVersion, hash);

    char* found = file_read_all(ctx->texture_guard_path, &size);
    if (!found) return;
    bool same = size == strlen(ctx->texture_guard_key) && memcmp(found, ctx->texture_guard_key, size) == 0;
    free(found);
    if (same) {
        /* Left in place: it stays off on this device until the driver or
         * the encoder changes. */
        LOG_WARN("Texture compression is off: the last run stopped while compressing textures, which this "
                 "GPU's driver may not handle (delete %s to try again)",
                 ctx->texture_guard_path);
        ctx->texture_compression = TEXTURE_COMPRESSION_NONE;
        ctx->texture_guard_path[0] = '\0';
    } else {
        remove(ctx->texture_guard_path); /* another driver or encoder: try again */
    }
}

static void guard_arm(GpuContext* ctx) {
    if (!ctx->texture_guard_path[0]) return;
    if (ctx->texture_guard_frames == 0) {
        FILE* f = fopen(ctx->texture_guard_path, "wb");
        if (f) {
            fwrite(ctx->texture_guard_key, 1, strlen(ctx->texture_guard_key), f);
            fclose(f);
        }
    }
    ctx->texture_guard_frames = GUARD_FRAMES;
}

static void guard_disarm(GpuContext* ctx) {
    if (ctx->texture_guard_frames == 0) return;
    ctx->texture_guard_frames = 0;
    remove(ctx->texture_guard_path);
}

void texture_compression_frame_done(GpuContext* ctx) {
    if (ctx->texture_guard_frames == 0) return;
    if (--ctx->texture_guard_frames == 0) remove(ctx->texture_guard_path);
}

void texture_encoder_destroy(GpuContext* ctx) {
    guard_disarm(ctx);
    TextureEncoder* e = ctx->texture_encoder;
    if (!e) return;
    for (uint32_t f = 0; f < TEXTURE_BLOCK_FORMAT_COUNT; ++f) {
        for (uint32_t s = 0; s < 2; ++s) {
            if (e->made[f][s]) pipeline_destroy(ctx, &e->pipelines[f][s]);
        }
    }
    vkDestroySampler(ctx->device, e->sampler, NULL);
    gpu_buffer_destroy(ctx, &e->tables);
    vkDestroyDescriptorPool(ctx->device, e->pool, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, e->set_layout, NULL);
    free(e);
    ctx->texture_encoder = NULL;
}

/* Where each mip's blocks go in a buffer that holds them all, one mip after
 * the other, and how to copy them into the image. Returns the total size. */
static VkDeviceSize block_layout(uint32_t width, uint32_t height, uint32_t mips, TextureBlockFormat format,
                                 EncoderPush push[MAX_MIPS], VkBufferImageCopy copies[MAX_MIPS]) {
    VkDeviceSize size = 0;
    uint32_t side = block_side(format);
    for (uint32_t level = 0; level < mips; ++level) {
        uint32_t w = width >> level ? width >> level : 1, h = height >> level ? height >> level : 1;
        push[level] = (EncoderPush){.level = level, .blocks_x = (w + side - 1) / side, .blocks_y = (h + side - 1) / side,
                                    .offset = (uint32_t)(size / 4), .width = (int32_t)w, .height = (int32_t)h};
        /* A mip that isn't a whole number of blocks is copied at its own
         * size: the last blocks hang over its edge, which Vulkan allows. */
        copies[level] = (VkBufferImageCopy){
            .bufferOffset = size,
            .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .mipLevel = level, .layerCount = 1},
            .imageExtent = {w, h, 1},
        };
        size += (VkDeviceSize)push[level].blocks_x * push[level].blocks_y * block_bytes(format);
    }
    return size;
}

/* Records the copy of every mip's blocks from `blocks` into `image`, from
 * UNDEFINED to SHADER_READ_ONLY_OPTIMAL. */
static void record_copy(VkCommandBuffer cmd, VkBuffer blocks, GpuImage* image, uint32_t mips,
                        const VkBufferImageCopy* copies) {
    gpu_image_barrier(cmd, image, 0, mips, 0, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vkCmdCopyBufferToImage(cmd, blocks, image->handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, mips, copies);
    gpu_image_barrier(cmd, image, 0, mips, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

static uint32_t mip_count(uint32_t width, uint32_t height) {
    uint32_t mips = 1;
    for (uint32_t size = width > height ? width : height; size > 1; size /= 2) ++mips;
    return mips;
}

/* What the full mip chain of an RGBA8 texture takes. */
static uint64_t rgba8_bytes(uint32_t width, uint32_t height) {
    uint64_t total = 0;
    for (;;) {
        total += (uint64_t)width * height * 4;
        if (width == 1 && height == 1) return total;
        width = width > 1 ? width / 2 : 1;
        height = height > 1 ? height / 2 : 1;
    }
}

bool texture_create_from_blocks(GpuContext* ctx, TextureBlockFormat format, bool srgb, uint32_t width, uint32_t height,
                                uint32_t mips, const void* blocks, uint64_t size, Texture* out) {
    EncoderPush push[MAX_MIPS];
    VkBufferImageCopy copies[MAX_MIPS];
    VkFormat vk_format = block_vk_format(format, srgb);
    if (width == 0 || height == 0 || width > ctx->properties.limits.maxImageDimension2D ||
        height > ctx->properties.limits.maxImageDimension2D || mips != mip_count(width, height) || mips > MAX_MIPS ||
        block_layout(width, height, mips, format, push, copies) != size || !format_usable(ctx, vk_format)) {
        return false;
    }
    GpuBuffer staging;
    gpu_buffer_create(ctx, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &staging);
    memcpy(staging.mapped, blocks, (size_t)size);
    memset(out, 0, sizeof(*out));
    gpu_image_create(ctx, (VkExtent2D){width, height}, mips, vk_format,
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                     &out->image);
    VkCommandBuffer cmd = gpu_immediate_begin(ctx);
    record_copy(cmd, staging.handle, &out->image, mips, copies);
    gpu_immediate_submit(ctx, cmd);
    gpu_buffer_destroy(ctx, &staging);
    ctx->texture_bytes += size;
    ctx->texture_bytes_rgba8 += rgba8_bytes(width, height);
    return true;
}

/* Points an encoder set at its source (the RGBA8 texture), the buffer the
 * blocks go to and ASTC's tables. */
static void write_encoder_set(GpuContext* ctx, TextureEncoder* e, VkDescriptorSet set, VkImageView source,
                              VkBuffer blocks) {
    VkDescriptorImageInfo image_info = {.sampler = e->sampler, .imageView = source,
                                        .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorBufferInfo buffer_info = {.buffer = blocks, .range = VK_WHOLE_SIZE};
    VkDescriptorBufferInfo table_info = {.buffer = e->tables.handle, .range = VK_WHOLE_SIZE};
    VkWriteDescriptorSet writes[3] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &image_info},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffer_info},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 2, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &table_info},
    };
    vkUpdateDescriptorSets(ctx->device, ARRAY_COUNT(writes), writes, 0, NULL);
}

/* Where an encode has got to: the next mip, and the next row of blocks in it. */
typedef struct EncodeCursor {
    uint32_t level, row;
} EncodeCursor;

/* Records the encoder's dispatches from `at` on, mip after mip, until every
 * mip is done or they have taken `*budget` texels (which goes down by what
 * they take). A dispatch takes whole rows of workgroups, at least one, so
 * a frame always gets somewhere. Returns whether every mip is done. */
static bool record_encode(VkCommandBuffer cmd, const Pipeline* pipeline, VkDescriptorSet set, uint32_t group_h,
                          uint32_t side, const EncoderPush* push, uint32_t mips, EncodeCursor* at, uint64_t* budget) {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->layout, 0, 1, &set, 0, NULL);
    while (at->level < mips && *budget > 0) {
        EncoderPush pc = push[at->level];
        uint64_t row_texels = (uint64_t)pc.blocks_x * side * side;
        uint64_t rows = *budget / row_texels + (*budget % row_texels != 0);
        uint64_t left = pc.blocks_y - at->row;
        if (rows < left) rows = (rows + group_h - 1) / group_h * group_h; /* whole workgroups */
        if (rows > left) rows = left;
        pc.first_row = at->row;
        vkCmdPushConstants(cmd, pipeline->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(EncoderPush), &pc);
        vkCmdDispatch(cmd, (pc.blocks_x + 7) / 8, ((uint32_t)rows + group_h - 1) / group_h, 1);
        uint64_t spent = rows * row_texels;
        *budget = spent < *budget ? *budget - spent : 0;
        at->row += (uint32_t)rows;
        if (at->row == pc.blocks_y) {
            ++at->level;
            at->row = 0;
        }
    }
    return at->level == mips;
}

/* The blocks, written by the shader, are read by the copies that follow. */
static void record_blocks_written(VkCommandBuffer cmd) {
    gpu_memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
}

/* Records the copy of the blocks into the image (see record_copy) and, for
 * the texture cache, into a buffer the CPU reads. */
static void record_finish(VkCommandBuffer cmd, VkBuffer blocks, GpuImage* image, uint32_t mips,
                          const VkBufferImageCopy* copies, VkBuffer readback, VkDeviceSize size) {
    record_blocks_written(cmd);
    record_copy(cmd, blocks, image, mips, copies);
    if (readback) {
        VkBufferCopy region = {.size = size};
        vkCmdCopyBuffer(cmd, blocks, readback, 1, &region);
        gpu_memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                           VK_ACCESS_HOST_READ_BIT);
    }
}

/* Uploads the pixels as RGBA8 with a mip chain (as texture_create does),
 * encodes every mip into a buffer, and copies that into `out`, all in one
 * submission. With a cache key, the blocks are also read back and kept on
 * disk. */
static void encode(GpuContext* ctx, const uint8_t* pixels, uint32_t width, uint32_t height, TextureBlockFormat format,
                   bool srgb, uint64_t cache_key, Texture* out) {
    TextureEncoder* e = encoder_get(ctx);
    const Pipeline* pipeline = encoder_pipeline(ctx, e, format, srgb);
    guard_arm(ctx);

    Texture source;
    texture_create(ctx, pixels, width, height, srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 4, true,
                   &source);
    uint32_t mips = source.image.mip_levels;
    if (mips > MAX_MIPS) FATAL("Texture too large to compress (%ux%u)", width, height);

    EncoderPush push[MAX_MIPS];
    VkBufferImageCopy copies[MAX_MIPS];
    VkDeviceSize size = block_layout(width, height, mips, format, push, copies);
    GpuBuffer blocks, readback = {0};
    gpu_buffer_create(ctx, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &blocks);
    bool keep = cache_key && ctx->texture_cache;
    if (keep) {
        gpu_buffer_create(ctx, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &readback);
    }
    gpu_image_create(ctx, (VkExtent2D){width, height}, mips, block_vk_format(format, srgb),
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                     &out->image);

    double start = window_time();
    VkCommandBuffer cmd = gpu_immediate_begin(ctx);
    write_encoder_set(ctx, e, e->set, source.image.view, blocks.handle);
    EncodeCursor at = {0, 0};
    uint64_t unlimited = UINT64_MAX;
    record_encode(cmd, pipeline, e->set, group_height(ctx, format), block_side(format), push, mips, &at, &unlimited);
    record_finish(cmd, blocks.handle, &out->image, mips, copies, keep ? readback.handle : VK_NULL_HANDLE, size);
    gpu_immediate_submit(ctx, cmd); /* waits, so the RGBA8 copy and the buffer can go */
    ctx->texture_encode_seconds += window_time() - start;
    if (keep) {
        texture_cache_store(ctx, cache_key, format, srgb, width, height, mips, readback.mapped, size);
        gpu_buffer_destroy(ctx, &readback);
    }

    gpu_buffer_destroy(ctx, &blocks);
    texture_destroy(ctx, &source);
    ctx->texture_bytes += size;
}

/*
 * Encoding in the background.
 *
 * Encoding every texture as a model loads keeps the screen still until the
 * last one is done: seconds for a big model on a phone. Instead, the model
 * can be shown at once with its textures as plain RGBA8 (which look the
 * same, or better), and each is compressed over the next frames: the
 * encoder's dispatches go into the frame's own command buffer, a share of
 * them each frame (as many texels as the renderer's budget allows: it times
 * them), reading the RGBA8 image the
 * frame also draws with. Once the frame that copied the blocks into the
 * compressed image has finished, the compressed image takes the RGBA8
 * one's place (the renderer points the materials at it), and the RGBA8
 * image goes once the frames still drawing with it have finished.
 *
 * The blocks are those encode() makes: the same pixels, the same mips, the
 * same shader, only in more dispatches.
 */
typedef enum JobState {
    JOB_WAITING,   /* nothing recorded yet */
    JOB_ENCODING,  /* some dispatches recorded */
    JOB_COPIED,    /* the copy into the compressed image is recorded */
    JOB_RETIRING,  /* swapped: the RGBA8 image waits to be destroyed */
} JobState;

typedef struct TextureJob {
    JobState state;
    TextureBlockFormat format;
    bool srgb;
    uint64_t cache_key;
    uint32_t width, height, mips;
    EncoderPush push[MAX_MIPS];
    VkBufferImageCopy copies[MAX_MIPS];
    VkDeviceSize size;
    EncodeCursor at;
    /* Made when its first dispatch is recorded. */
    VkDescriptorSet set;
    GpuBuffer blocks, readback;
    GpuImage compressed;
    uint64_t visited;  /* the frame texture_job_step last saw it */
    uint64_t recorded; /* the last frame that recorded commands for it */
    GpuImage retired;  /* JOB_RETIRING: the RGBA8 image */
} TextureJob;

/* Frees the job's buffers and gives its set back. Its commands must have
 * finished. */
static void job_release(GpuContext* ctx, TextureJob* job) {
    TextureEncoder* e = ctx->texture_encoder;
    if (job->set) {
        VK_CHECK(vkFreeDescriptorSets(ctx->device, e->pool, 1, &job->set));
        job->set = VK_NULL_HANDLE;
        --e->job_sets;
    }
    if (job->blocks.handle) gpu_buffer_destroy(ctx, &job->blocks);
    if (job->readback.handle) gpu_buffer_destroy(ctx, &job->readback);
}

/* The job has just stopped being pending (swapped in, or freed before with
 * its model): when the last swaps in, say how long they all took. */
static void job_ended(GpuContext* ctx, bool swapped) {
    --ctx->texture_jobs_pending;
    if (swapped) ++ctx->texture_jobs_finished;
    if (ctx->texture_jobs_pending > 0) return;
    if (swapped) {
        LOG_INFO("Textures: %u compressed in the background in %.2f s", ctx->texture_jobs_finished,
                 window_time() - ctx->texture_jobs_started);
    }
    ctx->texture_jobs_finished = 0;
}

void texture_job_free(GpuContext* ctx, Texture* tex) {
    TextureJob* job = tex->job;
    if (!job) return;
    job_release(ctx, job);
    if (job->compressed.handle) gpu_image_destroy(ctx, &job->compressed);
    if (job->retired.handle) gpu_image_destroy(ctx, &job->retired);
    if (job->state != JOB_RETIRING) job_ended(ctx, false);
    free(job);
    tex->job = NULL;
}

/* Starts the job: its descriptor set, buffers and image. False if every set
 * is taken: it waits for a later frame. */
static bool job_start(GpuContext* ctx, TextureEncoder* e, TextureJob* job, const GpuImage* source) {
    if (e->job_sets == JOB_SETS) return false;
    VkDescriptorSetAllocateInfo alloc = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                         .descriptorPool = e->pool,
                                         .descriptorSetCount = 1,
                                         .pSetLayouts = &e->set_layout};
    VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, &job->set));
    ++e->job_sets;
    gpu_buffer_create(ctx, job->size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &job->blocks);
    if (job->cache_key && ctx->texture_cache) {
        gpu_buffer_create(ctx, job->size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &job->readback);
    }
    gpu_image_create(ctx, (VkExtent2D){job->width, job->height}, job->mips, block_vk_format(job->format, job->srgb),
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                     &job->compressed);
    write_encoder_set(ctx, e, job->set, source->view, job->blocks.handle);
    job->state = JOB_ENCODING;
    return true;
}

bool texture_job_step(GpuContext* ctx, VkCommandBuffer cmd, Texture* tex, uint64_t frame, uint64_t finished,
                      uint64_t* budget) {
    TextureJob* job = tex->job;
    if (!job || job->visited == frame) return false; /* a model drawn twice is seen twice */
    job->visited = frame;
    switch (job->state) {
        case JOB_RETIRING:
            /* The frames that drew with the RGBA8 image were recorded
             * before the swap. */
            if (finished >= job->recorded) {
                gpu_image_destroy(ctx, &job->retired);
                free(job);
                tex->job = NULL;
            }
            return false;
        case JOB_COPIED: {
            if (finished < job->recorded) return false;
            if (job->readback.handle) {
                texture_cache_store(ctx, job->cache_key, job->format, job->srgb, job->width, job->height, job->mips,
                                    job->readback.mapped, job->size);
            }
            job_release(ctx, job);
            ctx->texture_bytes += job->size;
            ctx->texture_bytes -= rgba8_bytes(job->width, job->height);
            job->retired = tex->image;
            tex->image = job->compressed;
            memset(&job->compressed, 0, sizeof(job->compressed));
            job->state = JOB_RETIRING;
            job->recorded = frame - 1; /* the last frame that may draw with the RGBA8 image */
            job_ended(ctx, true);
            return true;
        }
        case JOB_WAITING:
        case JOB_ENCODING: {
            if (*budget == 0) return false;
            TextureEncoder* e = encoder_get(ctx);
            const Pipeline* pipeline = encoder_pipeline(ctx, e, job->format, job->srgb);
            if (job->state == JOB_WAITING && !job_start(ctx, e, job, &tex->image)) return false;
            guard_arm(ctx);
            bool done = record_encode(cmd, pipeline, job->set, group_height(ctx, job->format), block_side(job->format),
                                      job->push, job->mips, &job->at, budget);
            if (done) {
                record_finish(cmd, job->blocks.handle, &job->compressed, job->mips, job->copies, job->readback.handle,
                              job->size);
                job->state = JOB_COPIED;
            }
            job->recorded = frame;
            return false;
        }
    }
    return false;
}

bool texture_job_pending(const Texture* tex) { return tex->job && tex->job->state != JOB_RETIRING; }

/* texture_create_for_use, and with `later`, a texture that is drawn RGBA8
 * until texture_job_step has compressed it. */
static bool create_for_use(GpuContext* ctx, const uint8_t* pixels, uint32_t width, uint32_t height, TextureUse use,
                           uint64_t cache_key, bool later, Texture* out) {
    memset(out, 0, sizeof(*out));
    bool srgb = use == TEXTURE_USE_COLOR;
    TextureCompression c = (TextureCompression)ctx->texture_compression;
    double start = window_time();
    texture_astc_check(ctx, pixels, width, height, use);
    ctx->texture_bytes_rgba8 += rgba8_bytes(width, height);
    TextureBlockFormat format = TEXTURE_BLOCK_FORMAT_COUNT;
    if (c != TEXTURE_COMPRESSION_NONE) {
        format = choose_format(ctx, use, use != TEXTURE_USE_NORMAL && has_alpha(pixels, width * height));
        if (format != TEXTURE_BLOCK_FORMAT_COUNT && !format_usable(ctx, block_vk_format(format, srgb))) {
            format = TEXTURE_BLOCK_FORMAT_COUNT;
        }
    }
    bool compressed = format != TEXTURE_BLOCK_FORMAT_COUNT;
    if (compressed && !later) {
        encode(ctx, pixels, width, height, format, srgb, cache_key, out);
    } else {
        texture_create_rgba8(ctx, pixels, width, height, srgb, out);
        ctx->texture_bytes += out->image.mip_levels > 1 ? rgba8_bytes(width, height) : (uint64_t)width * height * 4;
    }
    if (compressed && later) {
        uint32_t mips = out->image.mip_levels;
        if (mips > MAX_MIPS) FATAL("Texture too large to compress (%ux%u)", width, height);
        TextureJob* job = calloc(1, sizeof(*job));
        if (!job) FATAL("Out of memory");
        job->format = format;
        job->srgb = srgb;
        job->cache_key = cache_key;
        job->width = width;
        job->height = height;
        job->mips = mips;
        job->size = block_layout(width, height, mips, format, job->push, job->copies);
        out->job = job;
        if (ctx->texture_jobs_pending++ == 0) {
            ctx->texture_jobs_started = window_time();
            ctx->texture_jobs_finished = 0;
        }
    }
    ctx->texture_create_seconds += window_time() - start;
    return compressed;
}

bool texture_create_for_use(GpuContext* ctx, const uint8_t* pixels, uint32_t width, uint32_t height, TextureUse use,
                            uint64_t cache_key, Texture* out) {
    return create_for_use(ctx, pixels, width, height, use, cache_key, false, out);
}

bool texture_create_for_use_later(GpuContext* ctx, const uint8_t* pixels, uint32_t width, uint32_t height,
                                  TextureUse use, uint64_t cache_key, Texture* out) {
    return create_for_use(ctx, pixels, width, height, use, cache_key, ctx->texture_background, out);
}

/* PSNR of a summed squared error over `count` values of 0..255. */
static double psnr(double squared_error, double count) {
    if (count <= 0) return 0.0;
    double mse = squared_error / count;
    return mse <= 0 ? 99.0 : 10.0 * log10(255.0 * 255.0 / mse);
}

void texture_astc_check(GpuContext* ctx, const uint8_t* pixels, uint32_t width, uint32_t height, TextureUse use) {
    if (!ctx->astc_check || use == TEXTURE_USE_NORMAL) return; /* normal maps stay EAC RG11 */
    bool srgb = use == TEXTURE_USE_COLOR, alpha = has_alpha(pixels, width * height);
    TextureBlockFormat format = astc_format(ctx, alpha);
    TextureEncoder* e = encoder_get(ctx);
    const Pipeline* pipeline = encoder_pipeline(ctx, e, format, srgb);
    guard_arm(ctx);

    /* The top mip only: what's encoded there is encoded the same way below. */
    Texture source;
    texture_create(ctx, pixels, width, height, srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 4, false,
                   &source);
    EncoderPush push[MAX_MIPS];
    VkBufferImageCopy copies[MAX_MIPS];
    VkDeviceSize size = block_layout(width, height, 1, format, push, copies);
    GpuBuffer blocks, readback;
    gpu_buffer_create(ctx, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &blocks);
    gpu_buffer_create(ctx, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &readback);
    double start = window_time();
    VkCommandBuffer cmd = gpu_immediate_begin(ctx);
    write_encoder_set(ctx, e, e->set, source.image.view, blocks.handle);
    EncodeCursor at = {0, 0};
    uint64_t unlimited = UINT64_MAX;
    record_encode(cmd, pipeline, e->set, group_height(ctx, format), block_side(format), push, 1, &at, &unlimited);
    record_blocks_written(cmd);
    VkBufferCopy region = {.size = size};
    vkCmdCopyBuffer(cmd, blocks.handle, readback.handle, 1, &region);
    gpu_memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                       VK_ACCESS_HOST_READ_BIT);
    gpu_immediate_submit(ctx, cmd);
    double seconds = window_time() - start;

    /* Decode every block and compare it with the pixels it came from (in
     * the bytes they're stored as: sRGB colour stays sRGB). */
    uint32_t side = block_side(format), unread = 0;
    double colour_error = 0, alpha_error = 0;
    const uint8_t* data = readback.mapped;
    uint8_t texels[8 * 8 * 4];
    for (uint32_t by = 0; by < push[0].blocks_y; ++by) {
        for (uint32_t bx = 0; bx < push[0].blocks_x; ++bx) {
            if (!astc_decode(data + ((size_t)by * push[0].blocks_x + bx) * 16, side, side, srgb, texels)) {
                ++unread;
                continue;
            }
            for (uint32_t y = 0; y < side && by * side + y < height; ++y) {
                for (uint32_t x = 0; x < side && bx * side + x < width; ++x) {
                    const uint8_t* want = pixels + ((size_t)(by * side + y) * width + bx * side + x) * 4;
                    const uint8_t* got = texels + (y * side + x) * 4;
                    for (uint32_t c = 0; c < 3; ++c) colour_error += (double)(got[c] - want[c]) * (got[c] - want[c]);
                    alpha_error += (double)(got[3] - want[3]) * (got[3] - want[3]);
                }
            }
        }
    }
    double texel_count = (double)width * height;
    if (alpha) {
        LOG_INFO("ASTC check: %ux%u %s, %ux%u blocks: PSNR %.2f dB (colour %.2f, alpha %.2f), %.3f s%s", width,
                 height, srgb ? "colour" : "data", side, side, psnr(colour_error + alpha_error, texel_count * 4),
                 psnr(colour_error, texel_count * 3), psnr(alpha_error, texel_count), seconds,
                 unread ? ", BLOCKS UNREADABLE" : "");
    } else {
        LOG_INFO("ASTC check: %ux%u %s, %ux%u blocks: PSNR %.2f dB, %.3f s%s", width, height,
                 srgb ? "colour" : "data", side, side, psnr(colour_error, texel_count * 3), seconds,
                 unread ? ", BLOCKS UNREADABLE" : "");
    }
    if (unread) LOG_WARN("ASTC check: %u of %u blocks didn't decode", unread, push[0].blocks_x * push[0].blocks_y);
    gpu_buffer_destroy(ctx, &readback);
    gpu_buffer_destroy(ctx, &blocks);
    texture_destroy(ctx, &source);
}
