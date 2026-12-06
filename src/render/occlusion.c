#include "render/occlusion.h"

#include <stdlib.h>
#include <string.h>

#include "core/array.h"
#include "core/log.h"

/* The pyramid's steps: the source (sampled) and the destination (storage). */
enum { CHAIN_BINDING_SOURCE, CHAIN_BINDING_DESTINATION, CHAIN_BINDING_COUNT };
/* The cull: the pyramid, the boxes, the commands. */
enum { CULL_BINDING_HIZ, CULL_BINDING_BOXES, CULL_BINDING_COMMANDS, CULL_BINDING_COUNT };

typedef struct CullPush {
    Mat4 view_proj;
    float depth_size[2];
    uint32_t count;
    uint32_t phase;
} CullPush;

static VkDescriptorType chain_type(uint32_t binding) {
    return binding == CHAIN_BINDING_DESTINATION ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                                : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
}

static VkDescriptorType cull_type(uint32_t binding) {
    return binding == CULL_BINDING_HIZ ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
}

static VkDescriptorSetLayout make_layout(GpuContext* ctx, uint32_t count, VkDescriptorType (*type)(uint32_t)) {
    VkDescriptorSetLayoutBinding bindings[CULL_BINDING_COUNT];
    for (uint32_t i = 0; i < count; ++i) {
        bindings[i] = (VkDescriptorSetLayoutBinding){
            .binding = i,
            .descriptorType = type(i),
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        };
    }
    VkDescriptorSetLayoutCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = count,
        .pBindings = bindings,
    };
    VkDescriptorSetLayout layout;
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &info, NULL, &layout));
    return layout;
}

void occlusion_create(GpuContext* ctx, Occlusion* out) {
    memset(out, 0, sizeof(*out));
    _Static_assert((int)CHAIN_BINDING_COUNT <= (int)CULL_BINDING_COUNT, "make_layout's array holds the larger set");
    out->chain_layout = make_layout(ctx, CHAIN_BINDING_COUNT, chain_type);
    out->cull_layout = make_layout(ctx, CULL_BINDING_COUNT, cull_type);
    /* A set per mip of the pyramid (a sampler and a storage image each) and
     * a cull set per frame in flight (a sampler and two storage buffers). */
    VkDescriptorPoolSize sizes[3] = {
        {.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = OCCLUSION_MAX_MIPS + OCCLUSION_FRAMES},
        {.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = OCCLUSION_MAX_MIPS},
        {.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 2 * OCCLUSION_FRAMES},
    };
    VkDescriptorPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = OCCLUSION_MAX_MIPS + OCCLUSION_FRAMES,
        .poolSizeCount = (uint32_t)ARRAY_COUNT(sizes),
        .pPoolSizes = sizes,
    };
    VK_CHECK(vkCreateDescriptorPool(ctx->device, &pool_info, NULL, &out->pool));
    VkDescriptorSetLayout chain_layouts[OCCLUSION_MAX_MIPS];
    for (uint32_t i = 0; i < OCCLUSION_MAX_MIPS; ++i) chain_layouts[i] = out->chain_layout;
    VkDescriptorSetAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = out->pool,
        .descriptorSetCount = OCCLUSION_MAX_MIPS,
        .pSetLayouts = chain_layouts,
    };
    VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, out->chain_sets));
    for (uint32_t f = 0; f < OCCLUSION_FRAMES; ++f) {
        alloc.descriptorSetCount = 1;
        alloc.pSetLayouts = &out->cull_layout;
        VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, &out->frames[f].set));
    }
    pipeline_create_compute(ctx, SHADER_DIR "/occlusion_hiz.comp.spv", &out->chain_layout, 1, 0, &out->hiz_pipeline);
    pipeline_create_compute(ctx, SHADER_DIR "/occlusion_cull.comp.spv", &out->cull_layout, 1, sizeof(CullPush),
                            &out->cull_pipeline);
}

static void destroy_pyramid(GpuContext* ctx, Occlusion* occ) {
    for (uint32_t i = 0; i < OCCLUSION_MAX_MIPS; ++i) {
        if (occ->hiz_views[i]) vkDestroyImageView(ctx->device, occ->hiz_views[i], NULL);
        occ->hiz_views[i] = VK_NULL_HANDLE;
    }
    if (occ->hiz.handle) gpu_image_destroy(ctx, &occ->hiz);
}

void occlusion_destroy(GpuContext* ctx, Occlusion* occ) {
    destroy_pyramid(ctx, occ);
    for (uint32_t f = 0; f < OCCLUSION_FRAMES; ++f) {
        OcclusionFrame* frame = &occ->frames[f];
        if (frame->boxes.handle) gpu_buffer_destroy(ctx, &frame->boxes);
        if (frame->commands.handle) gpu_buffer_destroy(ctx, &frame->commands);
        free(frame->in_view);
    }
    pipeline_destroy(ctx, &occ->hiz_pipeline);
    pipeline_destroy(ctx, &occ->cull_pipeline);
    vkDestroyDescriptorPool(ctx->device, occ->pool, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, occ->chain_layout, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, occ->cull_layout, NULL);
    memset(occ, 0, sizeof(*occ));
}

void occlusion_resize(GpuContext* ctx, Occlusion* occ, VkExtent2D extent, VkImageView depth_view, VkSampler nearest) {
    destroy_pyramid(ctx, occ);
    occ->depth_extent = extent;
    /* Half the depth buffer's size, then halving down to one texel: the
     * last mip covers the whole picture. */
    VkExtent2D half = {extent.width > 1 ? extent.width / 2 : 1, extent.height > 1 ? extent.height / 2 : 1};
    uint32_t mips = 1;
    while (mips < OCCLUSION_MAX_MIPS && ((half.width >> mips) > 0 || (half.height >> mips) > 0)) ++mips;
    gpu_image_create(ctx, half, mips, VK_FORMAT_R32_SFLOAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &occ->hiz);
    for (uint32_t i = 0; i < mips; ++i) {
        VkImageViewCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = occ->hiz.handle,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = VK_FORMAT_R32_SFLOAT,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, i, 1, 0, 1},
        };
        VK_CHECK(vkCreateImageView(ctx->device, &info, NULL, &occ->hiz_views[i]));
        /* Step i writes mip i from mip i - 1, or from the depth buffer. The
         * pyramid stays in GENERAL: a step reads one mip while writing the
         * next. */
        VkDescriptorImageInfo infos[CHAIN_BINDING_COUNT] = {
            [CHAIN_BINDING_SOURCE] = {.sampler = nearest,
                                      .imageView = i == 0 ? depth_view : occ->hiz_views[i - 1],
                                      .imageLayout = i == 0 ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                                            : VK_IMAGE_LAYOUT_GENERAL},
            [CHAIN_BINDING_DESTINATION] = {.imageView = occ->hiz_views[i], .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
        };
        VkWriteDescriptorSet writes[CHAIN_BINDING_COUNT];
        for (uint32_t b = 0; b < CHAIN_BINDING_COUNT; ++b) {
            writes[b] = (VkWriteDescriptorSet){
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = occ->chain_sets[i],
                .dstBinding = b,
                .descriptorCount = 1,
                .descriptorType = chain_type(b),
                .pImageInfo = &infos[b],
            };
        }
        vkUpdateDescriptorSets(ctx->device, (uint32_t)ARRAY_COUNT(writes), writes, 0, NULL);
    }
    /* The cull sets read the whole pyramid. */
    VkDescriptorImageInfo hiz_info = {.sampler = nearest, .imageView = occ->hiz.view,
                                      .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
    for (uint32_t f = 0; f < OCCLUSION_FRAMES; ++f) {
        VkWriteDescriptorSet write = {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = occ->frames[f].set,
            .dstBinding = CULL_BINDING_HIZ,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &hiz_info,
        };
        vkUpdateDescriptorSets(ctx->device, 1, &write, 0, NULL);
    }
}

/* Room for `count` draws in a frame's buffers (host-visible: the CPU writes
 * the commands, the GPU their instance counts, and the CPU reads those back
 * for the stats). */
static void reserve(GpuContext* ctx, OcclusionFrame* frame, uint32_t count) {
    if (count <= frame->capacity) return;
    uint32_t capacity = frame->capacity ? frame->capacity : 256;
    while (capacity < count) capacity *= 2;
    if (frame->boxes.handle) gpu_buffer_destroy(ctx, &frame->boxes);
    if (frame->commands.handle) gpu_buffer_destroy(ctx, &frame->commands);
    VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    gpu_buffer_create(ctx, (VkDeviceSize)capacity * 2 * sizeof(float[4]), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, host,
                      &frame->boxes);
    gpu_buffer_create(ctx, occlusion_command_offset(capacity, 0),
                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, host, &frame->commands);
    frame->in_view = realloc(frame->in_view, capacity);
    if (!frame->in_view) FATAL("Out of memory");
    frame->capacity = capacity;
    frame->count = 0;
    frame->culled = false;
    VkDescriptorBufferInfo infos[2] = {{.buffer = frame->boxes.handle, .range = VK_WHOLE_SIZE},
                                       {.buffer = frame->commands.handle, .range = VK_WHOLE_SIZE}};
    VkWriteDescriptorSet writes[2];
    for (uint32_t i = 0; i < 2; ++i) {
        writes[i] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = frame->set,
            .dstBinding = CULL_BINDING_BOXES + i,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pBufferInfo = &infos[i],
        };
    }
    vkUpdateDescriptorSets(ctx->device, 2, writes, 0, NULL);
}

uint32_t occlusion_prepare(GpuContext* ctx, Occlusion* occ, uint32_t frame_index, const OcclusionDraw* draws,
                           uint32_t count, bool cull) {
    OcclusionFrame* frame = &occ->frames[frame_index];
    /* What the frame's last use culled: its commands are still there. */
    uint32_t culled = 0;
    if (frame->culled) {
        const VkDrawIndexedIndirectCommand* old = frame->commands.mapped;
        for (uint32_t i = 0; i < frame->count; ++i) {
            if (frame->in_view[i] && old[i * OCCLUSION_COMMANDS + OCCLUSION_COMMAND_FINAL].instanceCount == 0) {
                ++culled;
            }
        }
    }
    reserve(ctx, frame, count);
    float(*boxes)[4] = frame->boxes.mapped;
    VkDrawIndexedIndirectCommand* commands = frame->commands.mapped;
    for (uint32_t i = 0; i < count; ++i) {
        const OcclusionDraw* d = &draws[i];
        boxes[i * 2][0] = d->world_min.x;
        boxes[i * 2][1] = d->world_min.y;
        boxes[i * 2][2] = d->world_min.z;
        boxes[i * 2][3] = 0.0f;
        boxes[i * 2 + 1][0] = d->world_max.x;
        boxes[i * 2 + 1][1] = d->world_max.y;
        boxes[i * 2 + 1][2] = d->world_max.z;
        boxes[i * 2 + 1][3] = 0.0f;
        for (uint32_t c = 0; c < OCCLUSION_COMMANDS; ++c) {
            bool velocity = c == OCCLUSION_COMMAND_A_VELOCITY || c == OCCLUSION_COMMAND_B_VELOCITY;
            bool second = c == OCCLUSION_COMMAND_B || c == OCCLUSION_COMMAND_B_VELOCITY;
            commands[i * OCCLUSION_COMMANDS + c] = (VkDrawIndexedIndirectCommand){
                .indexCount = d->index_count,
                .instanceCount = cull ? 0u : second ? 0u : 1u,
                .firstIndex = d->first_index,
                .vertexOffset = velocity ? 0 : d->vertex_offset,
                .firstInstance = 0,
            };
        }
        frame->in_view[i] = d->in_view;
    }
    frame->count = count;
    frame->culled = cull;
    return culled;
}

void occlusion_record_pyramid(VkCommandBuffer cmd, Occlusion* occ) {
    GpuImage* image = &occ->hiz;
    /* Shared by the frames in flight, and built twice a frame: the cull
     * before may still be reading it. Its old contents go. */
    gpu_image_barrier(cmd, image, 0, image->mip_levels, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_GENERAL);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, occ->hiz_pipeline.handle);
    for (uint32_t i = 0; i < image->mip_levels; ++i) {
        uint32_t w = image->extent.width >> i, h = image->extent.height >> i;
        w = w ? w : 1;
        h = h ? h : 1;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, occ->hiz_pipeline.layout, 0, 1,
                                &occ->chain_sets[i], 0, NULL);
        vkCmdDispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
        gpu_image_barrier(cmd, image, i, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                          VK_IMAGE_LAYOUT_GENERAL);
    }
}

void occlusion_record_cull(VkCommandBuffer cmd, Occlusion* occ, uint32_t frame_index, Mat4 view_proj,
                           uint32_t phase) {
    OcclusionFrame* frame = &occ->frames[frame_index];
    if (frame->count == 0) return;
    /* Phase 1 reads the instance counts phase 0 wrote. */
    if (phase == 1) {
        gpu_memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                           VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }
    CullPush push = {
        .view_proj = view_proj,
        .depth_size = {(float)occ->depth_extent.width, (float)occ->depth_extent.height},
        .count = frame->count,
        .phase = phase,
    };
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, occ->cull_pipeline.handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, occ->cull_pipeline.layout, 0, 1, &frame->set, 0,
                            NULL);
    vkCmdPushConstants(cmd, occ->cull_pipeline.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, (frame->count + 63) / 64, 1, 1);
    /* Read by the draws, and (after phase 1) by the CPU, for the stats. */
    gpu_memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                       VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_HOST_BIT,
                       VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_HOST_READ_BIT);
}
