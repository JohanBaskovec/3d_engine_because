#include "render/gpu_resources.h"

#include <string.h>

#include "core/log.h"

uint32_t gpu_find_memory_type(const GpuContext* ctx, uint32_t type_bits, VkMemoryPropertyFlags properties) {
    const VkPhysicalDeviceMemoryProperties* mem = &ctx->memory_properties;
    for (uint32_t i = 0; i < mem->memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) && (mem->memoryTypes[i].propertyFlags & properties) == properties) {
            return i;
        }
    }
    FATAL("No memory type matches bits 0x%x with properties 0x%x", type_bits, properties);
}

void gpu_buffer_create(GpuContext* ctx, VkDeviceSize size, VkBufferUsageFlags usage,
                       VkMemoryPropertyFlags properties, GpuBuffer* out) {
    memset(out, 0, sizeof(*out));
    out->size = size;

    VkBufferCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    VK_CHECK(vkCreateBuffer(ctx->device, &info, NULL, &out->handle));

    /* One allocation per buffer keeps things simple. A real engine would
     * sub-allocate from large blocks (see VulkanMemoryAllocator). */
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(ctx->device, out->handle, &req);
    VkMemoryAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size,
        .memoryTypeIndex = gpu_find_memory_type(ctx, req.memoryTypeBits, properties),
    };
    VK_CHECK(vkAllocateMemory(ctx->device, &alloc, NULL, &out->memory));
    VK_CHECK(vkBindBufferMemory(ctx->device, out->handle, out->memory, 0));

    if (properties & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
        VK_CHECK(vkMapMemory(ctx->device, out->memory, 0, VK_WHOLE_SIZE, 0, &out->mapped));
    }
}

void gpu_buffer_destroy(GpuContext* ctx, GpuBuffer* buffer) {
    if (buffer->mapped) vkUnmapMemory(ctx->device, buffer->memory);
    vkDestroyBuffer(ctx->device, buffer->handle, NULL);
    vkFreeMemory(ctx->device, buffer->memory, NULL);
    memset(buffer, 0, sizeof(*buffer));
}

void gpu_buffer_create_device_local(GpuContext* ctx, const void* data, VkDeviceSize size,
                                    VkBufferUsageFlags usage, GpuBuffer* out) {
    GpuBuffer staging;
    gpu_buffer_create(ctx, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &staging);
    memcpy(staging.mapped, data, (size_t)size);

    gpu_buffer_create(ctx, size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                      out);

    VkCommandBuffer cmd = gpu_immediate_begin(ctx);
    VkBufferCopy region = {.size = size};
    vkCmdCopyBuffer(cmd, staging.handle, out->handle, 1, &region);
    gpu_immediate_submit(ctx, cmd); /* waits for completion, so the staging buffer can go */

    gpu_buffer_destroy(ctx, &staging);
}

static void image_create(GpuContext* ctx, VkExtent2D extent, uint32_t depth, uint32_t mip_levels, uint32_t layers,
                         bool cube, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect, GpuImage* out) {
    memset(out, 0, sizeof(*out));
    out->format = format;
    out->extent = extent;
    out->mip_levels = mip_levels;
    out->layers = layers;

    VkImageCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0,
        .imageType = depth > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = {extent.width, extent.height, depth},
        .mipLevels = mip_levels,
        .arrayLayers = layers,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    VK_CHECK(vkCreateImage(ctx->device, &info, NULL, &out->handle));

    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(ctx->device, out->handle, &req);
    VkMemoryAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size,
        .memoryTypeIndex = gpu_find_memory_type(ctx, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
    };
    VK_CHECK(vkAllocateMemory(ctx->device, &alloc, NULL, &out->memory));
    VK_CHECK(vkBindImageMemory(ctx->device, out->handle, out->memory, 0));

    VkImageViewCreateInfo view_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = out->handle,
        .viewType = depth > 1  ? VK_IMAGE_VIEW_TYPE_3D
                    : cube     ? VK_IMAGE_VIEW_TYPE_CUBE
                    : layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY
                               : VK_IMAGE_VIEW_TYPE_2D,
        .format = format,
        .subresourceRange = {.aspectMask = aspect, .levelCount = mip_levels, .layerCount = layers},
    };
    VK_CHECK(vkCreateImageView(ctx->device, &view_info, NULL, &out->view));
}

void gpu_image_create(GpuContext* ctx, VkExtent2D extent, uint32_t mip_levels, VkFormat format,
                      VkImageUsageFlags usage, VkImageAspectFlags aspect, GpuImage* out) {
    image_create(ctx, extent, 1, mip_levels, 1, false, format, usage, aspect, out);
}

void gpu_image_create_array(GpuContext* ctx, VkExtent2D extent, uint32_t mip_levels, uint32_t layers, VkFormat format,
                            VkImageUsageFlags usage, VkImageAspectFlags aspect, GpuImage* out) {
    image_create(ctx, extent, 1, mip_levels, layers, false, format, usage, aspect, out);
}

void gpu_image_create_cube(GpuContext* ctx, uint32_t size, uint32_t mip_levels, VkFormat format,
                           VkImageUsageFlags usage, GpuImage* out) {
    image_create(ctx, (VkExtent2D){size, size}, 1, mip_levels, 6, true, format, usage, VK_IMAGE_ASPECT_COLOR_BIT, out);
}

void gpu_image_create_3d(GpuContext* ctx, uint32_t size, VkFormat format, VkImageUsageFlags usage, GpuImage* out) {
    image_create(ctx, (VkExtent2D){size, size}, size, 1, 1, false, format, usage, VK_IMAGE_ASPECT_COLOR_BIT, out);
}

/* Vulkan 1.0 barriers take one source and one destination stage mask for the
 * whole call, and neither may be 0. "Nothing to wait for" is spelled
 * TOP_OF_PIPE as a source (the earliest stage, already done) and "nothing waits
 * on this" is BOTTOM_OF_PIPE as a destination; callers pass 0 for either. */
static VkPipelineStageFlags src_or_top(VkPipelineStageFlags stage) {
    return stage ? stage : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
}

static VkPipelineStageFlags dst_or_bottom(VkPipelineStageFlags stage) {
    return stage ? stage : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
}

void gpu_image_barrier_raw(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, uint32_t base_mip,
                           uint32_t mip_count, uint32_t layer_count, VkPipelineStageFlags src_stage,
                           VkAccessFlags src_access, VkPipelineStageFlags dst_stage, VkAccessFlags dst_access,
                           VkImageLayout old_layout, VkImageLayout new_layout) {
    gpu_image_barrier_layers(cmd, image, aspect, base_mip, mip_count, 0, layer_count, src_stage, src_access,
                             dst_stage, dst_access, old_layout, new_layout);
}

void gpu_image_barrier_layers(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, uint32_t base_mip,
                              uint32_t mip_count, uint32_t base_layer, uint32_t layer_count,
                              VkPipelineStageFlags src_stage, VkAccessFlags src_access, VkPipelineStageFlags dst_stage,
                              VkAccessFlags dst_access, VkImageLayout old_layout, VkImageLayout new_layout) {
    VkImageMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = src_access,
        .dstAccessMask = dst_access,
        .oldLayout = old_layout,
        .newLayout = new_layout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = {.aspectMask = aspect,
                             .baseMipLevel = base_mip,
                             .levelCount = mip_count,
                             .baseArrayLayer = base_layer,
                             .layerCount = layer_count},
    };
    vkCmdPipelineBarrier(cmd, src_or_top(src_stage), dst_or_bottom(dst_stage), 0, 0, NULL, 0, NULL, 1, &barrier);
}

void gpu_memory_barrier(VkCommandBuffer cmd, VkPipelineStageFlags src_stage, VkAccessFlags src_access,
                        VkPipelineStageFlags dst_stage, VkAccessFlags dst_access) {
    VkMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = src_access,
        .dstAccessMask = dst_access,
    };
    vkCmdPipelineBarrier(cmd, src_or_top(src_stage), dst_or_bottom(dst_stage), 0, 1, &barrier, 0, NULL, 0, NULL);
}

void gpu_image_barrier(VkCommandBuffer cmd, const GpuImage* image, uint32_t base_mip, uint32_t mip_count,
                       VkPipelineStageFlags src_stage, VkAccessFlags src_access, VkPipelineStageFlags dst_stage,
                       VkAccessFlags dst_access, VkImageLayout old_layout, VkImageLayout new_layout) {
    gpu_image_barrier_raw(cmd, image->handle, VK_IMAGE_ASPECT_COLOR_BIT, base_mip, mip_count, image->layers,
                          src_stage, src_access, dst_stage, dst_access, old_layout, new_layout);
}

void gpu_image_destroy(GpuContext* ctx, GpuImage* image) {
    vkDestroyImageView(ctx->device, image->view, NULL);
    vkDestroyImage(ctx->device, image->handle, NULL);
    vkFreeMemory(ctx->device, image->memory, NULL);
    memset(image, 0, sizeof(*image));
}
