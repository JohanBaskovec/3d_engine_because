#include "render/ssr.h"

#include <string.h>

#include "core/array.h"
#include "core/log.h"

#define SSR_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT /* a guaranteed storage-image format */

enum {
    SSR_BINDING_HDR,     /* sampled: the lit picture (bilinear) */
    SSR_BINDING_DEPTH,   /* sampled */
    SSR_BINDING_NORMAL,  /* sampled: the prepass's view-space normals */
    SSR_BINDING_SURFACE, /* sampled: reflectance and roughness */
    SSR_BINDING_ENVIRONMENT, /* sampled: the environment's reflection the lighting pass added */
    SSR_BINDING_RESULT,  /* storage */
    SSR_BINDING_COUNT
};

void ssr_create(GpuContext* ctx, VkDescriptorSetLayout scene_set_layout, Ssr* out) {
    memset(out, 0, sizeof(*out));
    VkDescriptorSetLayoutBinding bindings[SSR_BINDING_COUNT];
    for (uint32_t i = 0; i < SSR_BINDING_COUNT; ++i) {
        bindings[i] = (VkDescriptorSetLayoutBinding){
            .binding = i,
            .descriptorType = i == SSR_BINDING_RESULT ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                                      : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        };
    }
    VkDescriptorSetLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = (uint32_t)ARRAY_COUNT(bindings),
        .pBindings = bindings,
    };
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &layout_info, NULL, &out->set_layout));

    /* One set: five samplers and a storage image. */
    VkDescriptorPoolSize sizes[2] = {
        {.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = SSR_BINDING_COUNT - 1},
        {.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1},
    };
    VkDescriptorPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1,
        .poolSizeCount = (uint32_t)ARRAY_COUNT(sizes),
        .pPoolSizes = sizes,
    };
    VK_CHECK(vkCreateDescriptorPool(ctx->device, &pool_info, NULL, &out->pool));
    VkDescriptorSetAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = out->pool,
        .descriptorSetCount = 1,
        .pSetLayouts = &out->set_layout,
    };
    VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, &out->set));

    /* Set 0 is the frame's scene set: the camera and the ambient occlusion. */
    VkDescriptorSetLayout layouts[2] = {scene_set_layout, out->set_layout};
    pipeline_create_compute(ctx, SHADER_DIR "/ssr.comp.spv", layouts, 2, 0, &out->pipeline);
}

void ssr_destroy_targets(GpuContext* ctx, Ssr* ssr) {
    if (ssr->result.handle) gpu_image_destroy(ctx, &ssr->result);
}

void ssr_destroy(GpuContext* ctx, Ssr* ssr) {
    ssr_destroy_targets(ctx, ssr);
    pipeline_destroy(ctx, &ssr->pipeline);
    vkDestroyDescriptorPool(ctx->device, ssr->pool, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, ssr->set_layout, NULL);
    memset(ssr, 0, sizeof(*ssr));
}

void ssr_resize(GpuContext* ctx, Ssr* ssr, VkExtent2D extent, VkImageView hdr_view, VkImageView depth_view,
                VkImageView normal_view, VkImageView surface_view, VkImageView environment_view, VkSampler nearest,
                VkSampler linear) {
    ssr_destroy_targets(ctx, ssr);
    gpu_image_create(ctx, extent, 1, SSR_FORMAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &ssr->result);
    VkDescriptorImageInfo infos[SSR_BINDING_COUNT] = {
        [SSR_BINDING_HDR] = {.sampler = linear, .imageView = hdr_view,
                             .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        [SSR_BINDING_DEPTH] = {.sampler = nearest, .imageView = depth_view,
                               .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
        [SSR_BINDING_NORMAL] = {.sampler = nearest, .imageView = normal_view,
                                .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        [SSR_BINDING_SURFACE] = {.sampler = nearest, .imageView = surface_view,
                                 .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        [SSR_BINDING_ENVIRONMENT] = {.sampler = nearest, .imageView = environment_view,
                                     .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        [SSR_BINDING_RESULT] = {.imageView = ssr->result.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
    };
    VkWriteDescriptorSet writes[SSR_BINDING_COUNT];
    for (uint32_t i = 0; i < SSR_BINDING_COUNT; ++i) {
        writes[i] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = ssr->set,
            .dstBinding = i,
            .descriptorCount = 1,
            .descriptorType = i == SSR_BINDING_RESULT ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                                      : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &infos[i],
        };
    }
    vkUpdateDescriptorSets(ctx->device, (uint32_t)ARRAY_COUNT(writes), writes, 0, NULL);
}

void ssr_record(Ssr* ssr, VkCommandBuffer cmd, VkDescriptorSet scene_set) {
    /* Shared by the frames in flight: the previous frame's TAA or
     * post-processing may still be reading it. */
    gpu_image_barrier(cmd, &ssr->result, 0, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      0, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_GENERAL);
    VkDescriptorSet sets[2] = {scene_set, ssr->set};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ssr->pipeline.handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, ssr->pipeline.layout, 0, 2, sets, 0, NULL);
    vkCmdDispatch(cmd, (ssr->result.extent.width + 7) / 8, (ssr->result.extent.height + 7) / 8, 1);
    gpu_image_barrier(cmd, &ssr->result, 0, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}
