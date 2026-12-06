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

typedef struct TextureEncoder {
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool pool;
    VkDescriptorSet set; /* rewritten for each texture: the last one's work has finished by then */
    VkSampler sampler;   /* nearest: the shader only uses texelFetch */
    Pipeline pipelines[TEXTURE_BLOCK_FORMAT_COUNT][2]; /* [format][srgb], made when first needed */
    bool made[TEXTURE_BLOCK_FORMAT_COUNT][2];
} TextureEncoder;

typedef struct EncoderPush {
    uint32_t level, blocks_x, blocks_y, offset;
    int32_t width, height;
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
        default: return VK_FORMAT_EAC_R11G11_UNORM_BLOCK;
    }
}

/* Bytes per block: 8 for one 64-bit block, 16 for two or an ASTC block. */
static uint32_t block_bytes(TextureBlockFormat format) {
    return format == TEXTURE_BLOCK_BC1 || format == TEXTURE_BLOCK_ETC2_RGB ? 8u : 16u;
}

/* A block's footprint in texels (square): 4 but for the larger ASTC ones. */
static uint32_t block_side(TextureBlockFormat format) {
    return format == TEXTURE_BLOCK_ASTC_RGB_5X5 ? 5u : format == TEXTURE_BLOCK_ASTC_RGB_6X6 ? 6u : 4u;
}

/* The ASTC modes (astc.h) a format's blocks are written in: one plane, and
 * for RGBA also two planes (alpha with weights of its own), which each block
 * takes if it comes closer. The weight ranges were picked by measuring
 * (README, "How texture compression works"); the endpoints get what's left. */
static bool astc_modes(TextureBlockFormat format, AstcMode* single, AstcMode* dual) {
    uint32_t side = block_side(format);
    bool alpha = format == TEXTURE_BLOCK_ASTC_RGBA_4X4;
    uint32_t weights = alpha ? 10 : side == 4 ? 12 : side == 5 ? 8 : 4;
    memset(dual, 0, sizeof(*dual));
    if (!astc_mode_make(side, side, alpha, false, weights, single)) return false;
    return !alpha || astc_mode_make(side, side, true, true, 4, dual);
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
    return ctx->astc_block == 4   ? TEXTURE_BLOCK_ASTC_RGB_4X4
           : ctx->astc_block == 6 ? TEXTURE_BLOCK_ASTC_RGB_6X6
                                  : TEXTURE_BLOCK_ASTC_RGB_5X5;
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

static TextureEncoder* encoder_get(GpuContext* ctx) {
    if (ctx->texture_encoder) return ctx->texture_encoder;
    TextureEncoder* e = calloc(1, sizeof(*e));
    if (!e) FATAL("Out of memory");
    VkDescriptorSetLayoutBinding bindings[2] = {
        {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
        {.binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
    };
    VkDescriptorSetLayoutCreateInfo layout_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                   .bindingCount = ARRAY_COUNT(bindings),
                                                   .pBindings = bindings};
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &layout_info, NULL, &e->set_layout));
    /* One set: one sampled image, one storage buffer. */
    VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1},
                                     {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    VkDescriptorPoolCreateInfo pool_info = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                            .maxSets = 1,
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
    ctx->texture_encoder = e;
    return e;
}

static const Pipeline* encoder_pipeline(GpuContext* ctx, TextureEncoder* e, TextureBlockFormat format, bool srgb) {
    Pipeline* p = &e->pipelines[format][srgb];
    if (!e->made[format][srgb]) {
        /* The constants of texture_encode.comp: format, sRGB, footprint, and
         * for ASTC its modes. */
        AstcMode single = {0}, dual = {0};
        if (format >= TEXTURE_BLOCK_ASTC_RGB_4X4 && !astc_modes(format, &single, &dual)) {
            FATAL("No ASTC mode for texture format %u", (unsigned)format);
        }
        uint32_t side = block_side(format);
        uint32_t values[10] = {(uint32_t)format,     srgb ? 1u : 0u,     side,           side,
                               single.header,        single.weight_range, single.endpoint_range,
                               dual.header,          dual.weight_range,   dual.endpoint_range};
        VkSpecializationMapEntry entries[ARRAY_COUNT(values)];
        for (uint32_t i = 0; i < ARRAY_COUNT(values); ++i) {
            entries[i] = (VkSpecializationMapEntry){i, i * (uint32_t)sizeof(uint32_t), sizeof(uint32_t)};
        }
        if (!dual.header) values[8] = 2, values[9] = 256; /* unused, but in range */
        if (!single.header) values[5] = 2, values[6] = 256;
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

/* Records the encoder's dispatches, one per mip, from the RGBA8 `source`
 * into `blocks`, and a barrier so a copy can read them. */
static void record_encode(GpuContext* ctx, VkCommandBuffer cmd, TextureEncoder* e, const Pipeline* pipeline,
                          VkImageView source, VkBuffer blocks, const EncoderPush* push, uint32_t mips) {
    VkDescriptorImageInfo image_info = {.sampler = e->sampler, .imageView = source,
                                        .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorBufferInfo buffer_info = {.buffer = blocks, .range = VK_WHOLE_SIZE};
    VkWriteDescriptorSet writes[2] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = e->set, .dstBinding = 0, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &image_info},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = e->set, .dstBinding = 1, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffer_info},
    };
    vkUpdateDescriptorSets(ctx->device, ARRAY_COUNT(writes), writes, 0, NULL);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->layout, 0, 1, &e->set, 0, NULL);
    for (uint32_t level = 0; level < mips; ++level) {
        vkCmdPushConstants(cmd, pipeline->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(EncoderPush), &push[level]);
        vkCmdDispatch(cmd, (push[level].blocks_x + 7) / 8, (push[level].blocks_y + 7) / 8, 1);
    }
    /* The blocks, written by the shader, are read by the copy. */
    gpu_memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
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
    record_encode(ctx, cmd, e, pipeline, source.image.view, blocks.handle, push, mips);
    record_copy(cmd, blocks.handle, &out->image, mips, copies);
    if (keep) {
        VkBufferCopy region = {.size = size};
        vkCmdCopyBuffer(cmd, blocks.handle, readback.handle, 1, &region);
        gpu_memory_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                           VK_ACCESS_HOST_READ_BIT);
    }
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

bool texture_create_for_use(GpuContext* ctx, const uint8_t* pixels, uint32_t width, uint32_t height, TextureUse use,
                            uint64_t cache_key, Texture* out) {
    bool srgb = use == TEXTURE_USE_COLOR;
    TextureCompression c = (TextureCompression)ctx->texture_compression;
    double start = window_time();
    texture_astc_check(ctx, pixels, width, height, use);
    ctx->texture_bytes_rgba8 += rgba8_bytes(width, height);
    bool compressed = false;
    if (c != TEXTURE_COMPRESSION_NONE) {
        TextureBlockFormat format = choose_format(ctx, use, use != TEXTURE_USE_NORMAL && has_alpha(pixels, width * height));
        if (format != TEXTURE_BLOCK_FORMAT_COUNT && format_usable(ctx, block_vk_format(format, srgb))) {
            encode(ctx, pixels, width, height, format, srgb, cache_key, out);
            compressed = true;
        }
    }
    if (!compressed) {
        texture_create_rgba8(ctx, pixels, width, height, srgb, out);
        ctx->texture_bytes += out->image.mip_levels > 1 ? rgba8_bytes(width, height) : (uint64_t)width * height * 4;
    }
    ctx->texture_create_seconds += window_time() - start;
    return compressed;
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
    record_encode(ctx, cmd, e, pipeline, source.image.view, blocks.handle, push, 1);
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
    uint8_t texels[6 * 6 * 4];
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
