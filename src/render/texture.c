#include "render/texture.h"

#include <stdlib.h>
#include <string.h>

#include "core/file.h"
#include "core/log.h"
#include "math/vmath.h"
#include "stb/stb_image.h"

static void barrier_mips(VkCommandBuffer cmd, VkImage image, uint32_t base_mip, uint32_t mip_count,
                         VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                         VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access, VkImageLayout old_layout,
                         VkImageLayout new_layout) {
    VkImageMemoryBarrier2 barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = src_stage,
        .srcAccessMask = src_access,
        .dstStageMask = dst_stage,
        .dstAccessMask = dst_access,
        .oldLayout = old_layout,
        .newLayout = new_layout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                             .baseMipLevel = base_mip,
                             .levelCount = mip_count,
                             .layerCount = 1},
    };
    VkDependencyInfo dep = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &barrier,
    };
    vkCmdPipelineBarrier2(cmd, &dep);
}

static uint32_t full_mip_count(uint32_t width, uint32_t height) {
    uint32_t largest = width > height ? width : height;
    uint32_t levels = 1;
    while (largest > 1) {
        largest >>= 1;
        ++levels;
    }
    return levels;
}

void texture_create_rgba8(GpuContext* ctx, const void* pixels, uint32_t width, uint32_t height, bool srgb,
                          Texture* out) {
    VkFormat format = srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;

    /* Mipmaps are generated on the GPU by repeatedly blitting each level into
     * the next, half-size one. That needs linear-filtered blits. */
    VkFormatProperties props;
    vkGetPhysicalDeviceFormatProperties(ctx->physical_device, format, &props);
    const VkFormatFeatureFlags blit_features = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
                                               VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    bool can_blit = (props.optimalTilingFeatures & blit_features) == blit_features;
    uint32_t mip_levels = can_blit ? full_mip_count(width, height) : 1;

    gpu_image_create(ctx, (VkExtent2D){width, height}, mip_levels, format,
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &out->image);

    VkDeviceSize size = (VkDeviceSize)width * height * 4;
    GpuBuffer staging;
    gpu_buffer_create(ctx, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &staging);
    memcpy(staging.mapped, pixels, (size_t)size);

    VkCommandBuffer cmd = gpu_immediate_begin(ctx);
    VkImage image = out->image.handle;

    barrier_mips(cmd, image, 0, mip_levels, VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
                 VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

    VkBufferImageCopy copy = {
        .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .mipLevel = 0, .layerCount = 1},
        .imageExtent = {width, height, 1},
    };
    vkCmdCopyBufferToImage(cmd, staging.handle, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);

    int32_t mip_w = (int32_t)width, mip_h = (int32_t)height;
    for (uint32_t level = 1; level < mip_levels; ++level) {
        /* Previous level: written by copy/blit -> read by this blit. */
        barrier_mips(cmd, image, level - 1, 1, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                     VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                     VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);

        int32_t next_w = mip_w > 1 ? mip_w / 2 : 1;
        int32_t next_h = mip_h > 1 ? mip_h / 2 : 1;
        VkImageBlit blit = {
            .srcSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .mipLevel = level - 1, .layerCount = 1},
            .srcOffsets = {{0, 0, 0}, {mip_w, mip_h, 1}},
            .dstSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .mipLevel = level, .layerCount = 1},
            .dstOffsets = {{0, 0, 0}, {next_w, next_h, 1}},
        };
        vkCmdBlitImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       1, &blit, VK_FILTER_LINEAR);

        /* Previous level is final now. */
        barrier_mips(cmd, image, level - 1, 1, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                     VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        mip_w = next_w;
        mip_h = next_h;
    }
    /* The last level was only ever written. */
    barrier_mips(cmd, image, mip_levels - 1, 1, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                 VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                 VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    gpu_immediate_submit(ctx, cmd);
    gpu_buffer_destroy(ctx, &staging);
}

bool texture_load_from_memory(GpuContext* ctx, const void* data, size_t size, bool srgb, Texture* out) {
    int w = 0, h = 0, channels = 0;
    stbi_uc* pixels = stbi_load_from_memory(data, (int)size, &w, &h, &channels, STBI_rgb_alpha);
    if (!pixels) {
        LOG_WARN("Could not decode image: %s", stbi_failure_reason());
        return false;
    }
    uint32_t max_dim = ctx->properties.limits.maxImageDimension2D;
    if ((uint32_t)w > max_dim || (uint32_t)h > max_dim) {
        LOG_WARN("Image is %dx%d, larger than the device limit of %u", w, h, max_dim);
        stbi_image_free(pixels);
        return false;
    }
    texture_create_rgba8(ctx, pixels, (uint32_t)w, (uint32_t)h, srgb, out);
    stbi_image_free(pixels);
    return true;
}

bool texture_load_from_file(GpuContext* ctx, const char* path, bool srgb, Texture* out) {
    size_t size = 0;
    void* data = file_read_all(path, &size);
    if (!data) {
        LOG_WARN("Could not read image '%s'", path);
        return false;
    }
    bool ok = texture_load_from_memory(ctx, data, size, srgb, out);
    if (!ok) LOG_WARN("  (while loading '%s')", path);
    free(data);
    return ok;
}

void texture_destroy(GpuContext* ctx, Texture* tex) {
    if (tex->image.handle) gpu_image_destroy(ctx, &tex->image);
}

void texture_create_solid(GpuContext* ctx, uint32_t rgba, Texture* out) {
    texture_create_rgba8(ctx, &rgba, 1, 1, true, out);
}

void texture_create_checker(GpuContext* ctx, uint32_t size, uint32_t cells, uint32_t rgba_a, uint32_t rgba_b,
                            Texture* out) {
    uint32_t* pixels = malloc(sizeof(uint32_t) * size * size);
    if (!pixels) FATAL("Out of memory");
    uint32_t cell = size / cells ? size / cells : 1;
    for (uint32_t y = 0; y < size; ++y) {
        for (uint32_t x = 0; x < size; ++x) {
            bool odd = ((x / cell) + (y / cell)) & 1u;
            /* A thin darker border on every cell makes scale and motion easier to read. */
            bool edge = (x % cell) == 0 || (y % cell) == 0;
            uint32_t c = odd ? rgba_b : rgba_a;
            if (edge) c = (c & 0xFF000000u) | ((c >> 1) & 0x007F7F7Fu);
            pixels[y * size + x] = c;
        }
    }
    texture_create_rgba8(ctx, pixels, size, size, true, out);
    free(pixels);
}

void texture_create_flat_normal(GpuContext* ctx, Texture* out) {
    /* (128, 128, 255) decodes to (0, 0, 1) in tangent space: "no change". */
    uint32_t rgba = 0xFFFF8080u;
    texture_create_rgba8(ctx, &rgba, 1, 1, false, out);
}

void texture_create_tile_normals(GpuContext* ctx, uint32_t size, uint32_t cells, float bevel, Texture* out) {
    /* Build a height field (1 on tile tops, sloping to 0 at the grout), then
     * turn its slopes into normals. */
    float* height = malloc(sizeof(float) * size * size);
    uint32_t* pixels = malloc(sizeof(uint32_t) * size * size);
    if (!height || !pixels) FATAL("Out of memory");
    float cell = (float)size / (float)cells;
    for (uint32_t y = 0; y < size; ++y) {
        for (uint32_t x = 0; x < size; ++x) {
            float fx = fmodf(((float)x + 0.5f) / cell, 1.0f);
            float fy = fmodf(((float)y + 0.5f) / cell, 1.0f);
            float edge = fminf(fminf(fx, 1.0f - fx), fminf(fy, 1.0f - fy)); /* distance to the tile edge */
            float h = fminf(edge / bevel, 1.0f);
            height[y * size + x] = h * h * (3.0f - 2.0f * h); /* smoothstep */
        }
    }
    const float strength = 2.0f;
    for (uint32_t y = 0; y < size; ++y) {
        for (uint32_t x = 0; x < size; ++x) {
            /* Central differences, wrapping around so the texture tiles. */
            float hl = height[y * size + (x + size - 1) % size], hr = height[y * size + (x + 1) % size];
            float hu = height[((y + size - 1) % size) * size + x], hd = height[((y + 1) % size) * size + x];
            /* Tangent space: +X right, +Y up in the image (rows go down). */
            Vec3 n = vec3_normalize(vec3(-(hr - hl) * strength, (hd - hu) * strength, 1.0f));
            uint32_t r = (uint32_t)((n.x * 0.5f + 0.5f) * 255.0f + 0.5f);
            uint32_t g = (uint32_t)((n.y * 0.5f + 0.5f) * 255.0f + 0.5f);
            uint32_t b = (uint32_t)((n.z * 0.5f + 0.5f) * 255.0f + 0.5f);
            pixels[y * size + x] = 0xFF000000u | (b << 16) | (g << 8) | r;
        }
    }
    texture_create_rgba8(ctx, pixels, size, size, false, out);
    free(height);
    free(pixels);
}
