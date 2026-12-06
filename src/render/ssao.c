#include "render/ssao.h"

#include <string.h>

#include "core/array.h"
#include "core/log.h"

#define AO_FORMAT VK_FORMAT_R32_SFLOAT /* a guaranteed storage-image format */
/* The raw pass stores occlusion and the pixel's view distance side by side,
 * so the blur finds both in one read (RG16F isn't guaranteed for storage). */
#define RAW_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT

void ssao_create(GpuContext* ctx, VkDescriptorSetLayout scene_set_layout, Ssao* out) {
    memset(out, 0, sizeof(*out));
    VkDescriptorSetLayoutBinding bindings[5] = {
        {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT}, /* depth */
        {.binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT}, /* normals */
        {.binding = 2, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT}, /* raw AO */
        {.binding = 3, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT}, /* blurred AO */
        {.binding = 4, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT}, /* raw AO again, sampled by the blur */
    };
    VkDescriptorSetLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = (uint32_t)ARRAY_COUNT(bindings),
        .pBindings = bindings,
    };
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &layout_info, NULL, &out->set_layout));

    VkDescriptorPoolSize sizes[2] = {
        {.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 3},
        {.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 2},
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

    /* Set 0 is the per-frame scene data (camera projection, AO settings). */
    VkDescriptorSetLayout layouts[2] = {scene_set_layout, out->set_layout};
    pipeline_create_compute(ctx, SHADER_DIR "/ssao.comp.spv", layouts, 2, 0, &out->pipeline);
    int32_t lean_samples = SSAO_LEAN_SAMPLES;
    VkSpecializationMapEntry entry = {0, 0, sizeof(int32_t)};
    VkSpecializationInfo spec = {.mapEntryCount = 1, .pMapEntries = &entry, .dataSize = sizeof(lean_samples),
                                 .pData = &lean_samples};
    pipeline_create_compute_specialized(ctx, SHADER_DIR "/ssao.comp.spv", layouts, 2, 0, &spec, &out->lean_pipeline);
    pipeline_create_compute(ctx, SHADER_DIR "/ssao_blur.comp.spv", layouts, 2, 0, &out->blur_pipeline);
}

static void destroy_images(GpuContext* ctx, Ssao* ssao) {
    if (ssao->raw.handle) gpu_image_destroy(ctx, &ssao->raw);
    if (ssao->result.handle) gpu_image_destroy(ctx, &ssao->result);
}

void ssao_destroy(GpuContext* ctx, Ssao* ssao) {
    destroy_images(ctx, ssao);
    pipeline_destroy(ctx, &ssao->pipeline);
    pipeline_destroy(ctx, &ssao->lean_pipeline);
    pipeline_destroy(ctx, &ssao->blur_pipeline);
    vkDestroyDescriptorPool(ctx->device, ssao->pool, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, ssao->set_layout, NULL);
}

void ssao_resize(GpuContext* ctx, Ssao* ssao, VkExtent2D extent, VkImageView depth_view, VkImageView normal_view,
                 VkSampler sampler) {
    destroy_images(ctx, ssao);
    /* Raw occlusion at half resolution (rounded up), the blurred result at full. */
    VkExtent2D half = {(extent.width + 1) / 2, (extent.height + 1) / 2};
    gpu_image_create(ctx, half, 1, RAW_FORMAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &ssao->raw);
    gpu_image_create(ctx, extent, 1, AO_FORMAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &ssao->result);

    VkDescriptorImageInfo infos[5] = {
        {.sampler = sampler, .imageView = depth_view, .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
        {.sampler = sampler, .imageView = normal_view, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {.imageView = ssao->raw.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
        {.imageView = ssao->result.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
        {.sampler = sampler, .imageView = ssao->raw.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
    };
    VkWriteDescriptorSet writes[ARRAY_COUNT(infos)];
    for (uint32_t i = 0; i < ARRAY_COUNT(infos); ++i) {
        writes[i] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = ssao->set,
            .dstBinding = i,
            .descriptorCount = 1,
            .descriptorType = i == 2 || i == 3 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                               : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &infos[i],
        };
    }
    vkUpdateDescriptorSets(ctx->device, (uint32_t)ARRAY_COUNT(writes), writes, 0, NULL);
}

static void dispatch(VkCommandBuffer cmd, const Pipeline* pipeline, VkDescriptorSet scene_set, VkDescriptorSet set,
                     VkExtent2D extent) {
    VkDescriptorSet sets[2] = {scene_set, set};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->layout, 0, 2, sets, 0, NULL);
    vkCmdDispatch(cmd, (extent.width + 7) / 8, (extent.height + 7) / 8, 1);
}

void ssao_record(Ssao* ssao, VkCommandBuffer cmd, VkDescriptorSet scene_set, bool enabled, bool lean) {
    if (!enabled) {
        /* mesh.frag won't read it, but it must be in the promised layout. */
        gpu_image_barrier(cmd, &ssao->result, 0, 1, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                          VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                          VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        return;
    }

    /* Both images are shared by the frames in flight: wait for the previous
     * frame's reads before overwriting them. */
    gpu_image_barrier(cmd, &ssao->raw, 0, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    dispatch(cmd, lean ? &ssao->lean_pipeline : &ssao->pipeline, scene_set, ssao->set, ssao->raw.extent);

    gpu_image_barrier(cmd, &ssao->raw, 0, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
    gpu_image_barrier(cmd, &ssao->result, 0, 1, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    dispatch(cmd, &ssao->blur_pipeline, scene_set, ssao->set, ssao->result.extent);

    gpu_image_barrier(cmd, &ssao->result, 0, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}
