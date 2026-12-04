#include "render/skinning.h"

#include <string.h>

#include "core/log.h"
#include "render/model.h"

#define SET_BINDINGS 3

static VkDescriptorSetLayout create_layout(GpuContext* ctx) {
    VkDescriptorSetLayoutBinding bindings[SET_BINDINGS];
    for (uint32_t i = 0; i < SET_BINDINGS; ++i) {
        bindings[i] = (VkDescriptorSetLayoutBinding){
            .binding = i,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        };
    }
    VkDescriptorSetLayoutCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = SET_BINDINGS,
        .pBindings = bindings,
    };
    VkDescriptorSetLayout layout;
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &info, NULL, &layout));
    return layout;
}

void skinning_create(GpuContext* ctx, Skinning* out) {
    memset(out, 0, sizeof(*out));
    out->frame_set_layout = create_layout(ctx);
    out->model_set_layout = create_layout(ctx);

    VkDescriptorPoolSize size = {.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                 .descriptorCount = SET_BINDINGS * SKINNING_FRAMES};
    VkDescriptorPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = SKINNING_FRAMES,
        .poolSizeCount = 1,
        .pPoolSizes = &size,
    };
    VK_CHECK(vkCreateDescriptorPool(ctx->device, &pool_info, NULL, &out->pool));
    for (uint32_t f = 0; f < SKINNING_FRAMES; ++f) {
        VkDescriptorSetAllocateInfo alloc = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = out->pool,
            .descriptorSetCount = 1,
            .pSetLayouts = &out->frame_set_layout,
        };
        VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, &out->frames[f].set));
    }

    VkDescriptorSetLayout layouts[2] = {out->frame_set_layout, out->model_set_layout};
    pipeline_create_compute(ctx, SHADER_DIR "/skin.comp.spv", layouts, 2, sizeof(SkinningJob), &out->pipeline);
}

void skinning_destroy(GpuContext* ctx, Skinning* skinning) {
    for (uint32_t f = 0; f < SKINNING_FRAMES; ++f) {
        if (skinning->frames[f].joints.handle) gpu_buffer_destroy(ctx, &skinning->frames[f].joints);
        if (skinning->frames[f].weights.handle) gpu_buffer_destroy(ctx, &skinning->frames[f].weights);
        if (skinning->frames[f].vertices.handle) gpu_buffer_destroy(ctx, &skinning->frames[f].vertices);
    }
    pipeline_destroy(ctx, &skinning->pipeline);
    vkDestroyDescriptorPool(ctx->device, skinning->pool, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, skinning->frame_set_layout, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, skinning->model_set_layout, NULL);
}

static uint32_t grow_to(uint32_t capacity, uint32_t needed) {
    if (capacity == 0) capacity = 1024;
    while (capacity < needed) capacity *= 2;
    return capacity;
}

void skinning_begin(GpuContext* ctx, Skinning* skinning, uint32_t frame, uint32_t joint_count, uint32_t weight_count,
                    uint32_t vertex_count, Mat4** out_joints, float** out_weights) {
    SkinningFrame* f = &skinning->frames[frame];
    bool changed = false;
    if (weight_count > f->weight_capacity || !f->weights.handle) {
        if (f->weights.handle) gpu_buffer_destroy(ctx, &f->weights);
        f->weight_capacity = grow_to(f->weight_capacity, weight_count);
        gpu_buffer_create(ctx, sizeof(float) * f->weight_capacity, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &f->weights);
        changed = true;
    }
    if (joint_count > f->joint_capacity || !f->joints.handle) {
        if (f->joints.handle) gpu_buffer_destroy(ctx, &f->joints);
        f->joint_capacity = grow_to(f->joint_capacity, joint_count);
        gpu_buffer_create(ctx, sizeof(Mat4) * f->joint_capacity, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &f->joints);
        changed = true;
    }
    if (vertex_count > f->vertex_capacity || !f->vertices.handle) {
        if (f->vertices.handle) gpu_buffer_destroy(ctx, &f->vertices);
        f->vertex_capacity = grow_to(f->vertex_capacity, vertex_count);
        gpu_buffer_create(ctx, sizeof(Vertex) * f->vertex_capacity,
                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &f->vertices);
        changed = true;
    }
    if (changed) {
        VkDescriptorBufferInfo infos[SET_BINDINGS] = {
            {.buffer = f->joints.handle, .range = VK_WHOLE_SIZE},
            {.buffer = f->vertices.handle, .range = VK_WHOLE_SIZE},
            {.buffer = f->weights.handle, .range = VK_WHOLE_SIZE},
        };
        VkWriteDescriptorSet writes[SET_BINDINGS];
        for (uint32_t i = 0; i < SET_BINDINGS; ++i) {
            writes[i] = (VkWriteDescriptorSet){
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = f->set,
                .dstBinding = i,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pBufferInfo = &infos[i],
            };
        }
        vkUpdateDescriptorSets(ctx->device, SET_BINDINGS, writes, 0, NULL);
    }
    *out_joints = f->joints.mapped;
    *out_weights = f->weights.mapped;
}

void skinning_dispatch(Skinning* skinning, VkCommandBuffer cmd, uint32_t frame, VkDescriptorSet model_set,
                       const SkinningJob* job) {
    VkDescriptorSet sets[2] = {skinning->frames[frame].set, model_set};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, skinning->pipeline.handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, skinning->pipeline.layout, 0, 2, sets, 0, NULL);
    vkCmdPushConstants(cmd, skinning->pipeline.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(*job), job);
    vkCmdDispatch(cmd, (job->vertex_count + 63) / 64, 1, 1);
}

void skinning_end(VkCommandBuffer cmd) {
    VkMemoryBarrier2 barrier = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT,
        .dstAccessMask = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT,
    };
    VkDependencyInfo dep = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1,
                            .pMemoryBarriers = &barrier};
    vkCmdPipelineBarrier2(cmd, &dep);
}
