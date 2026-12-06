#ifndef ENGINE_GPU_RESOURCES_H
#define ENGINE_GPU_RESOURCES_H

#include "render/gpu_context.h"

typedef struct GpuBuffer {
    VkBuffer handle;
    VkDeviceMemory memory;
    VkDeviceSize size;
    void* mapped; /* non-NULL for host-visible buffers (persistently mapped) */
} GpuBuffer;

typedef struct GpuImage {
    VkImage handle;
    VkDeviceMemory memory;
    VkImageView view;
    VkFormat format;
    VkExtent2D extent;
    uint32_t mip_levels;
    uint32_t layers; /* 6 for cube maps */
} GpuImage;

uint32_t gpu_find_memory_type(const GpuContext* ctx, uint32_t type_bits, VkMemoryPropertyFlags properties);

/* Host-visible buffers are mapped on creation and stay mapped. */
void gpu_buffer_create(GpuContext* ctx, VkDeviceSize size, VkBufferUsageFlags usage,
                       VkMemoryPropertyFlags properties, GpuBuffer* out);
void gpu_buffer_destroy(GpuContext* ctx, GpuBuffer* buffer);

/* Creates a device-local buffer and fills it via a staging buffer. */
void gpu_buffer_create_device_local(GpuContext* ctx, const void* data, VkDeviceSize size,
                                    VkBufferUsageFlags usage, GpuBuffer* out);

void gpu_image_create(GpuContext* ctx, VkExtent2D extent, uint32_t mip_levels, VkFormat format,
                      VkImageUsageFlags usage, VkImageAspectFlags aspect, GpuImage* out);
/* Cube map: 6 square layers, viewed as VK_IMAGE_VIEW_TYPE_CUBE. */
/* Array of 2D images; the view is a 2D array of all layers. */
void gpu_image_create_array(GpuContext* ctx, VkExtent2D extent, uint32_t mip_levels, uint32_t layers, VkFormat format,
                            VkImageUsageFlags usage, VkImageAspectFlags aspect, GpuImage* out);
void gpu_image_create_cube(GpuContext* ctx, uint32_t size, uint32_t mip_levels, VkFormat format,
                           VkImageUsageFlags usage, GpuImage* out);
/* A size x size x size volume, one mip, viewed as VK_IMAGE_VIEW_TYPE_3D. */
void gpu_image_create_3d(GpuContext* ctx, uint32_t size, VkFormat format, VkImageUsageFlags usage, GpuImage* out);
void gpu_image_destroy(GpuContext* ctx, GpuImage* image);

/* Records a layout transition / memory dependency for a range of mips (all layers).
 * A stage of 0 means "nothing": no earlier work to wait for (source) or no later
 * work that waits (destination). */
void gpu_image_barrier(VkCommandBuffer cmd, const GpuImage* image, uint32_t base_mip, uint32_t mip_count,
                       VkPipelineStageFlags src_stage, VkAccessFlags src_access, VkPipelineStageFlags dst_stage,
                       VkAccessFlags dst_access, VkImageLayout old_layout, VkImageLayout new_layout);
/* Same, for a raw image handle. */
void gpu_image_barrier_raw(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, uint32_t base_mip,
                           uint32_t mip_count, uint32_t layer_count, VkPipelineStageFlags src_stage,
                           VkAccessFlags src_access, VkPipelineStageFlags dst_stage, VkAccessFlags dst_access,
                           VkImageLayout old_layout, VkImageLayout new_layout);
/* Same, for layers base_layer .. base_layer + layer_count - 1 only. */
void gpu_image_barrier_layers(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, uint32_t base_mip,
                              uint32_t mip_count, uint32_t base_layer, uint32_t layer_count,
                              VkPipelineStageFlags src_stage, VkAccessFlags src_access, VkPipelineStageFlags dst_stage,
                              VkAccessFlags dst_access, VkImageLayout old_layout, VkImageLayout new_layout);
/* A memory dependency covering every buffer and image: writes made by src_stage
 * become visible to dst_access in dst_stage. */
void gpu_memory_barrier(VkCommandBuffer cmd, VkPipelineStageFlags src_stage, VkAccessFlags src_access,
                        VkPipelineStageFlags dst_stage, VkAccessFlags dst_access);

#endif
