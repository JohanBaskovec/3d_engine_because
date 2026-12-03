#include "render/postfx.h"

#include <string.h>

#include "core/log.h"

#define BLOOM_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT /* storage + linear filtering guaranteed */
#define LDR_FORMAT VK_FORMAT_R8G8B8A8_UNORM

typedef struct BloomPush {
    float source_texel[2];
    uint32_t first;
} BloomPush;

typedef struct TonemapPush {
    float exposure;
    uint32_t view;
    float bloom_strength;
    float bloom_scale;
} TonemapPush;

typedef struct FinalPush {
    float texel[2];
    uint32_t enabled;
} FinalPush;

static VkDescriptorSetLayout create_set_layout(GpuContext* ctx, uint32_t sampler_count, uint32_t storage_count,
                                               VkShaderStageFlags stages) {
    VkDescriptorSetLayoutBinding bindings[4];
    uint32_t count = sampler_count + storage_count;
    for (uint32_t i = 0; i < count; ++i) {
        bindings[i] = (VkDescriptorSetLayoutBinding){
            .binding = i,
            .descriptorType =
                i < sampler_count ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
            .descriptorCount = 1,
            .stageFlags = stages,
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

static VkDescriptorSet allocate_set(GpuContext* ctx, VkDescriptorPool pool, VkDescriptorSetLayout layout) {
    VkDescriptorSetAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = pool,
        .descriptorSetCount = 1,
        .pSetLayouts = &layout,
    };
    VkDescriptorSet set;
    VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, &set));
    return set;
}

void postfx_create(GpuContext* ctx, PostFx* out) {
    memset(out, 0, sizeof(*out));
    VkSamplerCreateInfo sampler = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    VK_CHECK(vkCreateSampler(ctx->device, &sampler, NULL, &out->linear_sampler));

    out->bloom_set_layout = create_set_layout(ctx, 1, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    out->tonemap_set_layout = create_set_layout(ctx, 3, 0, VK_SHADER_STAGE_FRAGMENT_BIT);
    out->final_set_layout = create_set_layout(ctx, 1, 0, VK_SHADER_STAGE_FRAGMENT_BIT);

    VkDescriptorPoolSize sizes[2] = {
        {.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 2 * BLOOM_MAX_MIPS + 4},
        {.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 2 * BLOOM_MAX_MIPS},
    };
    VkDescriptorPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 2 * BLOOM_MAX_MIPS + 2,
        .poolSizeCount = 2,
        .pPoolSizes = sizes,
    };
    VK_CHECK(vkCreateDescriptorPool(ctx->device, &pool_info, NULL, &out->pool));
    for (uint32_t i = 0; i < BLOOM_MAX_MIPS; ++i) {
        out->bloom_down_sets[i] = allocate_set(ctx, out->pool, out->bloom_set_layout);
        out->bloom_up_sets[i] = allocate_set(ctx, out->pool, out->bloom_set_layout);
    }
    out->tonemap_set = allocate_set(ctx, out->pool, out->tonemap_set_layout);
    out->final_set = allocate_set(ctx, out->pool, out->final_set_layout);

    pipeline_create_compute(ctx, SHADER_DIR "/bloom_down.comp.spv", &out->bloom_set_layout, 1, sizeof(BloomPush),
                            &out->bloom_down);
    pipeline_create_compute(ctx, SHADER_DIR "/bloom_up.comp.spv", &out->bloom_set_layout, 1, sizeof(BloomPush),
                            &out->bloom_up);
}

void postfx_create_pipelines(GpuContext* ctx, PostFx* pfx, VkFormat swapchain_format) {
    VkPushConstantRange tonemap_push = {.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT, .size = sizeof(TonemapPush)};
    PipelineDesc desc = {
        .vertex_shader_path = SHADER_DIR "/fullscreen.vert.spv",
        .fragment_shader_path = SHADER_DIR "/tonemap.frag.spv",
        .set_layouts = &pfx->tonemap_set_layout,
        .set_layout_count = 1,
        .push_constant_ranges = &tonemap_push,
        .push_constant_range_count = 1,
        .color_format = LDR_FORMAT,
    };
    pipeline_create(ctx, &desc, &pfx->tonemap);

    VkPushConstantRange final_push = {.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT, .size = sizeof(FinalPush)};
    desc.fragment_shader_path = SHADER_DIR "/fxaa.frag.spv";
    desc.set_layouts = &pfx->final_set_layout;
    desc.push_constant_ranges = &final_push;
    desc.color_format = swapchain_format;
    pipeline_create(ctx, &desc, &pfx->final);
}

void postfx_destroy_pipelines(GpuContext* ctx, PostFx* pfx) {
    pipeline_destroy(ctx, &pfx->tonemap);
    pipeline_destroy(ctx, &pfx->final);
}

void postfx_destroy_targets(GpuContext* ctx, PostFx* pfx) {
    for (uint32_t i = 0; i < pfx->bloom_mips; ++i) vkDestroyImageView(ctx->device, pfx->bloom_mip_views[i], NULL);
    if (pfx->bloom.handle) gpu_image_destroy(ctx, &pfx->bloom);
    if (pfx->ldr.handle) gpu_image_destroy(ctx, &pfx->ldr);
    pfx->bloom_mips = 0;
}

void postfx_destroy(GpuContext* ctx, PostFx* pfx) {
    postfx_destroy_targets(ctx, pfx);
    pipeline_destroy(ctx, &pfx->bloom_down);
    pipeline_destroy(ctx, &pfx->bloom_up);
    vkDestroyDescriptorPool(ctx->device, pfx->pool, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, pfx->bloom_set_layout, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, pfx->tonemap_set_layout, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, pfx->final_set_layout, NULL);
    vkDestroySampler(ctx->device, pfx->linear_sampler, NULL);
}

static VkWriteDescriptorSet image_write(VkDescriptorSet set, uint32_t binding, VkDescriptorType type,
                                        const VkDescriptorImageInfo* info) {
    return (VkWriteDescriptorSet){
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = set,
        .dstBinding = binding,
        .descriptorCount = 1,
        .descriptorType = type,
        .pImageInfo = info,
    };
}

void postfx_resize(GpuContext* ctx, PostFx* pfx, VkExtent2D extent, VkImageView hdr_view, VkImageView ao_view,
                   VkSampler nearest_sampler) {
    postfx_destroy_targets(ctx, pfx);

    /* Bloom chain: half size down to a few pixels. The whole image stays in
     * GENERAL: each pass reads one mip while writing another. */
    VkExtent2D half = {extent.width > 1 ? extent.width / 2 : 1, extent.height > 1 ? extent.height / 2 : 1};
    uint32_t mips = 1;
    while (mips < BLOOM_MAX_MIPS && (half.width >> mips) >= 2 && (half.height >> mips) >= 2) ++mips;
    pfx->bloom_mips = mips;
    gpu_image_create(ctx, half, mips, BLOOM_FORMAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &pfx->bloom);
    for (uint32_t i = 0; i < mips; ++i) {
        VkImageViewCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = pfx->bloom.handle,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = BLOOM_FORMAT,
            .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .baseMipLevel = i, .levelCount = 1,
                                 .layerCount = 1},
        };
        VK_CHECK(vkCreateImageView(ctx->device, &info, NULL, &pfx->bloom_mip_views[i]));
    }
    gpu_image_create(ctx, extent, 1, LDR_FORMAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &pfx->ldr);

    /* Image infos must outlive the vkUpdateDescriptorSets call. */
    VkDescriptorImageInfo infos[4 * BLOOM_MAX_MIPS + 4];
    VkWriteDescriptorSet writes[4 * BLOOM_MAX_MIPS + 4];
    uint32_t n = 0;
    for (uint32_t i = 0; i < mips; ++i) {
        infos[n] = (VkDescriptorImageInfo){
            .sampler = pfx->linear_sampler,
            .imageView = i == 0 ? hdr_view : pfx->bloom_mip_views[i - 1],
            .imageLayout = i == 0 ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL,
        };
        writes[n] = image_write(pfx->bloom_down_sets[i], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &infos[n]);
        ++n;
        infos[n] = (VkDescriptorImageInfo){.imageView = pfx->bloom_mip_views[i], .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
        writes[n] = image_write(pfx->bloom_down_sets[i], 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &infos[n]);
        ++n;
        if (i + 1 < mips) {
            infos[n] = (VkDescriptorImageInfo){.sampler = pfx->linear_sampler,
                                               .imageView = pfx->bloom_mip_views[i + 1],
                                               .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
            writes[n] = image_write(pfx->bloom_up_sets[i], 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &infos[n]);
            ++n;
            infos[n] = (VkDescriptorImageInfo){.imageView = pfx->bloom_mip_views[i],
                                               .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
            writes[n] = image_write(pfx->bloom_up_sets[i], 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &infos[n]);
            ++n;
        }
    }
    VkDescriptorImageInfo tonemap_infos[3] = {
        {.sampler = nearest_sampler, .imageView = hdr_view, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {.sampler = nearest_sampler, .imageView = ao_view, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {.sampler = pfx->linear_sampler, .imageView = pfx->bloom_mip_views[0], .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
    };
    for (uint32_t i = 0; i < 3; ++i) {
        writes[n++] = image_write(pfx->tonemap_set, i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &tonemap_infos[i]);
    }
    VkDescriptorImageInfo final_info = {.sampler = pfx->linear_sampler,
                                        .imageView = pfx->ldr.view,
                                        .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    writes[n++] = image_write(pfx->final_set, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &final_info);
    vkUpdateDescriptorSets(ctx->device, n, writes, 0, NULL);
}

/* Compute writes finished before the next stage's reads (and writes). */
static void memory_barrier(VkCommandBuffer cmd, VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
    VkMemoryBarrier2 barrier = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
        .dstStageMask = dst_stage,
        .dstAccessMask = dst_access,
    };
    VkDependencyInfo dep = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1,
                            .pMemoryBarriers = &barrier};
    vkCmdPipelineBarrier2(cmd, &dep);
}

static VkExtent2D mip_extent(VkExtent2D e, uint32_t mip) {
    uint32_t w = e.width >> mip, h = e.height >> mip;
    return (VkExtent2D){w ? w : 1, h ? h : 1};
}

static void bloom_dispatch(VkCommandBuffer cmd, const Pipeline* pipeline, VkDescriptorSet set, VkExtent2D dest,
                           VkExtent2D source, bool first) {
    BloomPush push = {{1.0f / (float)source.width, 1.0f / (float)source.height}, first ? 1u : 0u};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->layout, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(cmd, pipeline->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, (dest.width + 7) / 8, (dest.height + 7) / 8, 1);
}

static void record_bloom(PostFx* pfx, VkCommandBuffer cmd, VkExtent2D extent, bool enabled) {
    /* The previous frame's tone mapping may still be reading it. */
    gpu_image_barrier(cmd, &pfx->bloom, 0, pfx->bloom_mips, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    if (!enabled) return; /* tonemap.frag skips it; the layout is all it needs */

    for (uint32_t i = 0; i < pfx->bloom_mips; ++i) {
        VkExtent2D source = i == 0 ? extent : mip_extent(pfx->bloom.extent, i - 1);
        bloom_dispatch(cmd, &pfx->bloom_down, pfx->bloom_down_sets[i], mip_extent(pfx->bloom.extent, i), source,
                       i == 0);
        memory_barrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                       VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
                           VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    }
    for (uint32_t i = pfx->bloom_mips - 1; i-- > 0;) {
        bloom_dispatch(cmd, &pfx->bloom_up, pfx->bloom_up_sets[i], mip_extent(pfx->bloom.extent, i),
                       mip_extent(pfx->bloom.extent, i + 1), false);
        memory_barrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                       VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
                           VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    }
}

static void begin_fullscreen(VkCommandBuffer cmd, VkImageView view, VkExtent2D extent, const Pipeline* pipeline,
                             VkDescriptorSet set) {
    VkRenderingAttachmentInfo color = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = view,
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, /* every pixel is written */
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    };
    VkRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = {{0, 0}, extent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &color,
    };
    vkCmdBeginRendering(cmd, &rendering);
    VkViewport viewport = {.width = (float)extent.width, .height = (float)extent.height, .maxDepth = 1.0f};
    VkRect2D scissor = {{0, 0}, extent};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdSetCullMode(cmd, VK_CULL_MODE_NONE);
    vkCmdSetFrontFace(cmd, VK_FRONT_FACE_COUNTER_CLOCKWISE);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->layout, 0, 1, &set, 0, NULL);
}

void postfx_record(PostFx* pfx, VkCommandBuffer cmd, VkImage swapchain_image, VkImageView swapchain_view,
                   VkExtent2D extent, const PostFxSettings* settings) {
    bool bloom = settings->bloom_strength > 0.0f && !settings->show_ao;
    record_bloom(pfx, cmd, extent, bloom);

    /* Tone mapping into the LDR image (the previous frame's FXAA pass may
     * still be reading it). */
    gpu_image_barrier(cmd, &pfx->ldr, 0, 1, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_NONE,
                      VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    begin_fullscreen(cmd, pfx->ldr.view, extent, &pfx->tonemap, pfx->tonemap_set);
    TonemapPush tp = {settings->exposure, settings->show_ao ? 1u : 0u, bloom ? settings->bloom_strength : 0.0f,
                      1.0f / (float)pfx->bloom_mips};
    vkCmdPushConstants(cmd, pfx->tonemap.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(tp), &tp);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
    gpu_image_barrier(cmd, &pfx->ldr, 0, 1, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    /* FXAA (or a copy) into the swapchain image. */
    gpu_image_barrier_raw(cmd, swapchain_image, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1,
                          VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_NONE,
                          VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    begin_fullscreen(cmd, swapchain_view, extent, &pfx->final, pfx->final_set);
    FinalPush fp = {{1.0f / (float)extent.width, 1.0f / (float)extent.height}, settings->fxaa ? 1u : 0u};
    vkCmdPushConstants(cmd, pfx->final.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(fp), &fp);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRendering(cmd);
}
