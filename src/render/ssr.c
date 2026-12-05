#include "render/ssr.h"

#include <string.h>

#include "core/array.h"
#include "core/log.h"

#define SSR_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT /* a guaranteed storage-image format */
/* The nearest and farthest depths, exactly. Two channels would do, but
 * R32G32 storage images need an optional feature: four it is. */
#define HIZ_FORMAT VK_FORMAT_R32G32B32A32_SFLOAT

enum {
    SSR_BINDING_HDR,     /* sampled: the lit picture (bilinear) */
    SSR_BINDING_DEPTH,   /* sampled */
    SSR_BINDING_NORMAL,  /* sampled: the prepass's view-space normals */
    SSR_BINDING_SURFACE, /* sampled: reflectance and roughness */
    SSR_BINDING_ENVIRONMENT, /* sampled: the environment's reflection the lighting pass added */
    SSR_BINDING_RESULT,  /* storage */
    SSR_BINDING_HIZ,     /* sampled: the nearest depths, every mip */
    SSR_BINDING_BLUR,    /* sampled: the blurred picture, every mip (trilinear) */
    SSR_BINDING_COUNT
};

/* A mip chain's step (ssr_hiz.comp, ssr_blur.comp). */
enum { CHAIN_BINDING_SOURCE, CHAIN_BINDING_DESTINATION, CHAIN_BINDING_COUNT };

static VkDescriptorType binding_type(uint32_t binding) {
    return binding == SSR_BINDING_RESULT ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
}

static VkDescriptorType chain_binding_type(uint32_t binding) {
    return binding == CHAIN_BINDING_DESTINATION ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                                : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
}

void ssr_create(GpuContext* ctx, VkDescriptorSetLayout scene_set_layout, Ssr* out) {
    memset(out, 0, sizeof(*out));
    VkDescriptorSetLayoutBinding bindings[SSR_BINDING_COUNT];
    for (uint32_t i = 0; i < SSR_BINDING_COUNT; ++i) {
        bindings[i] = (VkDescriptorSetLayoutBinding){
            .binding = i,
            .descriptorType = binding_type(i),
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

    VkDescriptorSetLayoutBinding chain_bindings[CHAIN_BINDING_COUNT];
    for (uint32_t i = 0; i < CHAIN_BINDING_COUNT; ++i) {
        chain_bindings[i] = (VkDescriptorSetLayoutBinding){
            .binding = i,
            .descriptorType = chain_binding_type(i),
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        };
    }
    layout_info.bindingCount = (uint32_t)ARRAY_COUNT(chain_bindings);
    layout_info.pBindings = chain_bindings;
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &layout_info, NULL, &out->chain_set_layout));

    /* The main set (seven samplers and a storage image) and one set per mip
     * of each chain (a sampler and a storage image each). */
    const uint32_t chain_sets = 2 * SSR_MAX_MIPS;
    VkDescriptorPoolSize sizes[2] = {
        {.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = (SSR_BINDING_COUNT - 1) + chain_sets},
        {.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1 + chain_sets},
    };
    VkDescriptorPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1 + chain_sets,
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
    VkDescriptorSetLayout chain_layouts[SSR_MAX_MIPS];
    for (uint32_t i = 0; i < SSR_MAX_MIPS; ++i) chain_layouts[i] = out->chain_set_layout;
    alloc.descriptorSetCount = SSR_MAX_MIPS;
    alloc.pSetLayouts = chain_layouts;
    VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, out->hiz_sets));
    VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, out->blur_sets));

    /* Set 0 is the frame's scene set: the camera and the ambient occlusion. */
    VkDescriptorSetLayout layouts[2] = {scene_set_layout, out->set_layout};
    pipeline_create_compute(ctx, SHADER_DIR "/ssr.comp.spv", layouts, 2, 0, &out->pipeline);
    pipeline_create_compute(ctx, SHADER_DIR "/ssr_hiz.comp.spv", &out->chain_set_layout, 1, sizeof(int32_t),
                            &out->hiz_pipeline);
    pipeline_create_compute(ctx, SHADER_DIR "/ssr_blur.comp.spv", &out->chain_set_layout, 1, 0, &out->blur_pipeline);
}

void ssr_destroy_targets(GpuContext* ctx, Ssr* ssr) {
    for (uint32_t i = 0; i < SSR_MAX_MIPS; ++i) {
        if (ssr->hiz_views[i]) vkDestroyImageView(ctx->device, ssr->hiz_views[i], NULL);
        if (ssr->blur_views[i]) vkDestroyImageView(ctx->device, ssr->blur_views[i], NULL);
        ssr->hiz_views[i] = ssr->blur_views[i] = VK_NULL_HANDLE;
    }
    if (ssr->result.handle) gpu_image_destroy(ctx, &ssr->result);
    if (ssr->hiz.handle) gpu_image_destroy(ctx, &ssr->hiz);
    if (ssr->blur.handle) gpu_image_destroy(ctx, &ssr->blur);
}

void ssr_destroy(GpuContext* ctx, Ssr* ssr) {
    ssr_destroy_targets(ctx, ssr);
    pipeline_destroy(ctx, &ssr->pipeline);
    pipeline_destroy(ctx, &ssr->hiz_pipeline);
    pipeline_destroy(ctx, &ssr->blur_pipeline);
    vkDestroyDescriptorPool(ctx->device, ssr->pool, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, ssr->set_layout, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, ssr->chain_set_layout, NULL);
    memset(ssr, 0, sizeof(*ssr));
}

/* A mip chain at half `extent` and down, `mips` long at most (fewer if it
 * gets down to `smallest` texels a side first), and a view of each mip. */
static void create_chain(GpuContext* ctx, VkExtent2D extent, VkFormat format, uint32_t smallest, GpuImage* image,
                         VkImageView* views) {
    VkExtent2D half = {extent.width > 1 ? extent.width / 2 : 1, extent.height > 1 ? extent.height / 2 : 1};
    uint32_t mips = 1;
    while (mips < SSR_MAX_MIPS && (half.width >> mips) >= smallest && (half.height >> mips) >= smallest) ++mips;
    gpu_image_create(ctx, half, mips, format, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, image);
    for (uint32_t i = 0; i < mips; ++i) {
        VkImageViewCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = image->handle,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = format,
            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, i, 1, 0, 1},
        };
        VK_CHECK(vkCreateImageView(ctx->device, &info, NULL, &views[i]));
    }
}

/* Points a chain's step sets at their mips: step i writes mip i and reads
 * mip i - 1, or `first_source` (in `first_layout`) for mip 0. */
static void write_chain_sets(GpuContext* ctx, const VkDescriptorSet* sets, const GpuImage* image,
                             const VkImageView* views, VkImageView first_source, VkImageLayout first_layout,
                             VkSampler sampler) {
    for (uint32_t i = 0; i < image->mip_levels; ++i) {
        VkDescriptorImageInfo infos[CHAIN_BINDING_COUNT] = {
            [CHAIN_BINDING_SOURCE] = {.sampler = sampler,
                                      .imageView = i == 0 ? first_source : views[i - 1],
                                      .imageLayout = i == 0 ? first_layout : VK_IMAGE_LAYOUT_GENERAL},
            [CHAIN_BINDING_DESTINATION] = {.imageView = views[i], .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
        };
        VkWriteDescriptorSet writes[CHAIN_BINDING_COUNT];
        for (uint32_t b = 0; b < CHAIN_BINDING_COUNT; ++b) {
            writes[b] = (VkWriteDescriptorSet){
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = sets[i],
                .dstBinding = b,
                .descriptorCount = 1,
                .descriptorType = chain_binding_type(b),
                .pImageInfo = &infos[b],
            };
        }
        vkUpdateDescriptorSets(ctx->device, (uint32_t)ARRAY_COUNT(writes), writes, 0, NULL);
    }
}

void ssr_resize(GpuContext* ctx, Ssr* ssr, VkExtent2D extent, VkImageView hdr_view, VkImageView depth_view,
                VkImageView normal_view, VkImageView surface_view, VkImageView environment_view, VkSampler nearest,
                VkSampler linear) {
    ssr_destroy_targets(ctx, ssr);
    gpu_image_create(ctx, extent, 1, SSR_FORMAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &ssr->result);
    /* The depth chain goes down to one texel; cells beyond 2^SSR_MAX_MIPS
     * pixels would rarely be empty anyway. The blurred picture stops at 4
     * texels a side: smaller, it's one colour. */
    create_chain(ctx, extent, HIZ_FORMAT, 1, &ssr->hiz, ssr->hiz_views);
    create_chain(ctx, extent, SSR_FORMAT, 4, &ssr->blur, ssr->blur_views);
    write_chain_sets(ctx, ssr->hiz_sets, &ssr->hiz, ssr->hiz_views, depth_view,
                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, nearest);
    write_chain_sets(ctx, ssr->blur_sets, &ssr->blur, ssr->blur_views, hdr_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     linear);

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
        /* Both chains stay in GENERAL: each step reads one mip while writing
         * the next. */
        [SSR_BINDING_HIZ] = {.sampler = nearest, .imageView = ssr->hiz.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
        [SSR_BINDING_BLUR] = {.sampler = linear, .imageView = ssr->blur.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
    };
    VkWriteDescriptorSet writes[SSR_BINDING_COUNT];
    for (uint32_t i = 0; i < SSR_BINDING_COUNT; ++i) {
        writes[i] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = ssr->set,
            .dstBinding = i,
            .descriptorCount = 1,
            .descriptorType = binding_type(i),
            .pImageInfo = &infos[i],
        };
    }
    vkUpdateDescriptorSets(ctx->device, (uint32_t)ARRAY_COUNT(writes), writes, 0, NULL);
}

/* Builds a mip chain, one dispatch per mip, each waiting for the one before.
 * With `push_first`, each step is told whether it's the first (a push
 * constant: 1 for mip 0, else 0). */
static void record_chain(VkCommandBuffer cmd, const Pipeline* pipeline, const VkDescriptorSet* sets,
                         const GpuImage* image, bool push_first) {
    /* Shared by the frames in flight: the previous frame's reflections may
     * still be reading it. */
    gpu_image_barrier(cmd, image, 0, image->mip_levels, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_GENERAL);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->handle);
    for (uint32_t i = 0; i < image->mip_levels; ++i) {
        uint32_t w = image->extent.width >> i, h = image->extent.height >> i;
        w = w ? w : 1;
        h = h ? h : 1;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->layout, 0, 1, &sets[i], 0, NULL);
        if (push_first) {
            int32_t first = i == 0 ? 1 : 0;
            vkCmdPushConstants(cmd, pipeline->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(first), &first);
        }
        vkCmdDispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
        gpu_image_barrier(cmd, image, i, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                          VK_IMAGE_LAYOUT_GENERAL);
    }
}

void ssr_record(Ssr* ssr, VkCommandBuffer cmd, VkDescriptorSet scene_set) {
    record_chain(cmd, &ssr->hiz_pipeline, ssr->hiz_sets, &ssr->hiz, true);
    record_chain(cmd, &ssr->blur_pipeline, ssr->blur_sets, &ssr->blur, false);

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
