#include "render/postfx.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/array.h"
#include "core/log.h"
#include "render/render_pass.h"

#define BLOOM_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT /* storage + linear filtering guaranteed */
#define LDR_FORMAT VK_FORMAT_R8G8B8A8_UNORM

/* Auto exposure. The histogram spans 24 stops of luminance, from about
 * 0.0002 to 4096; brighter and darker pixels count in the end bins. A scene
 * whose average luminance is KEY is left as is (calibrated on the demo scene,
 * so it looks as it did with a fixed exposure of 1); others are corrected by
 * ADAPTATION of their difference from it in stops, up to PARTIAL_STOPS, and
 * fully beyond. Fully correcting everything would make the dim Sponza
 * interior (3.8 stops darker) as bright as a sunlit square; not correcting
 * fully far out would leave scenes lit in physical units (10 stops brighter)
 * blown out. No scene ends up more than 0.6 * 4 = 2.4 stops off. */
#define HISTOGRAM_BINS 256 /* twice over: geometry, then sky */
#define HISTOGRAM_MIN_LOG2 -12.0f
#define HISTOGRAM_LOG2_RANGE 24.0f
#define AUTO_EXPOSURE_KEY 0.38f
#define AUTO_EXPOSURE_ADAPTATION 0.4f
#define AUTO_EXPOSURE_PARTIAL_STOPS 4.0f
#define ADAPT_SPEED_UP 3.0f   /* to a brighter scene: about a third of a second */
#define ADAPT_SPEED_DOWN 1.5f /* to a darker one: slower, like eyes */
#define METER_LOW_CUT 0.10f   /* ignore the darkest 10% of pixels... */
#define METER_HIGH_CUT 0.95f  /* ...and the brightest 5% */

typedef struct BloomPush {
    float source_texel[2];
    uint32_t first;
} BloomPush;

typedef struct TonemapPush {
    float exposure;
    uint32_t view;
    float bloom_strength;
    float bloom_scale;
    float key; /* 0 = auto exposure off */
    float adaptation;
    float partial_stops;
} TonemapPush;

typedef struct HistogramPush {
    float min_log2;
    float inv_log2_range;
} HistogramPush;

typedef struct ExposurePush {
    float min_log2;
    float log2_range;
    float dt;
    float speed_up;
    float speed_down;
    float low_cut;
    float high_cut;
} ExposurePush;

typedef struct FinalPush {
    float texel[2];        /* 1 / the LDR image's size */
    float output_texel[2]; /* 1 / the size drawn at */
    uint32_t flags;        /* FINAL_* (keep in step with fxaa.frag) */
} FinalPush;

#define FINAL_FXAA 1u      /* anti-alias, else copy */
#define FINAL_KEEP_SRGB 2u /* write sRGB-encoded values (into `aa`), not linear ones for the swapchain */

/* Bindings in order: samplers, then storage images, then storage buffers. */
static VkDescriptorSetLayout create_set_layout(GpuContext* ctx, uint32_t sampler_count, uint32_t storage_count,
                                               uint32_t buffer_count, VkShaderStageFlags stages) {
    VkDescriptorSetLayoutBinding bindings[4];
    uint32_t count = sampler_count + storage_count + buffer_count;
    for (uint32_t i = 0; i < count; ++i) {
        bindings[i] = (VkDescriptorSetLayoutBinding){
            .binding = i,
            .descriptorType = i < sampler_count                   ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                              : i < sampler_count + storage_count ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                                                  : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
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

static VkWriteDescriptorSet buffer_write(VkDescriptorSet set, uint32_t binding, const VkDescriptorBufferInfo* info) {
    return (VkWriteDescriptorSet){
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = set,
        .dstBinding = binding,
        .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .pBufferInfo = info,
    };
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

    out->bloom_set_layout = create_set_layout(ctx, 1, 1, 0, VK_SHADER_STAGE_COMPUTE_BIT);
    out->histogram_set_layout = create_set_layout(ctx, 2, 0, 1, VK_SHADER_STAGE_COMPUTE_BIT);
    out->exposure_set_layout = create_set_layout(ctx, 0, 0, 2, VK_SHADER_STAGE_COMPUTE_BIT);
    out->tonemap_set_layout = create_set_layout(ctx, 3, 0, 1, VK_SHADER_STAGE_FRAGMENT_BIT);
    out->final_set_layout = create_set_layout(ctx, 1, 0, 0, VK_SHADER_STAGE_FRAGMENT_BIT);

    VkDescriptorPoolSize sizes[3] = {
        /* Bloom: one per set (2 per mip); histogram 2, tone mapping 3, the
         * final pass's two sets 1 each. */
        {.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 2 * BLOOM_MAX_MIPS + 7},
        {.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 2 * BLOOM_MAX_MIPS},
        {.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 4},
    };
    VkDescriptorPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 2 * BLOOM_MAX_MIPS + 5,
        .poolSizeCount = (uint32_t)ARRAY_COUNT(sizes),
        .pPoolSizes = sizes,
    };
    VK_CHECK(vkCreateDescriptorPool(ctx->device, &pool_info, NULL, &out->pool));
    for (uint32_t i = 0; i < BLOOM_MAX_MIPS; ++i) {
        out->bloom_down_sets[i] = allocate_set(ctx, out->pool, out->bloom_set_layout);
        out->bloom_up_sets[i] = allocate_set(ctx, out->pool, out->bloom_set_layout);
    }
    out->histogram_set = allocate_set(ctx, out->pool, out->histogram_set_layout);
    out->exposure_set = allocate_set(ctx, out->pool, out->exposure_set_layout);
    out->tonemap_set = allocate_set(ctx, out->pool, out->tonemap_set_layout);
    out->final_set = allocate_set(ctx, out->pool, out->final_set_layout);
    out->final_aa_set = allocate_set(ctx, out->pool, out->final_set_layout);

    /* Auto exposure buffers, and the descriptors that only point at them. */
    VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    gpu_buffer_create(ctx, 2 * HISTOGRAM_BINS * sizeof(uint32_t), usage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                      &out->histogram_bins);
    gpu_buffer_create(ctx, sizeof(float), usage | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                      &out->adapted_luminance);
    out->exposure_reset = true;
    for (uint32_t i = 0; i < POSTFX_FRAMES; ++i) {
        gpu_buffer_create(ctx, sizeof(float), VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          &out->exposure_readback[i]);
        *(float*)out->exposure_readback[i].mapped = 0.0f;
    }
    VkDescriptorBufferInfo bins = {out->histogram_bins.handle, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo adapted = {out->adapted_luminance.handle, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet writes[4] = {
        buffer_write(out->histogram_set, 2, &bins),
        buffer_write(out->exposure_set, 0, &bins),
        buffer_write(out->exposure_set, 1, &adapted),
        buffer_write(out->tonemap_set, 3, &adapted),
    };
    vkUpdateDescriptorSets(ctx->device, 4, writes, 0, NULL);

    pipeline_create_compute(ctx, SHADER_DIR "/bloom_down.comp.spv", &out->bloom_set_layout, 1, sizeof(BloomPush),
                            &out->bloom_down);
    pipeline_create_compute(ctx, SHADER_DIR "/bloom_up.comp.spv", &out->bloom_set_layout, 1, sizeof(BloomPush),
                            &out->bloom_up);
    pipeline_create_compute(ctx, SHADER_DIR "/luminance_histogram.comp.spv", &out->histogram_set_layout, 1,
                            sizeof(HistogramPush), &out->histogram);
    pipeline_create_compute(ctx, SHADER_DIR "/auto_exposure.comp.spv", &out->exposure_set_layout, 1,
                            sizeof(ExposurePush), &out->exposure);
}

void postfx_create_pipelines(GpuContext* ctx, PostFx* pfx, VkFormat swapchain_format) {
    /* Both passes draw a full-screen triangle over every pixel, so neither
     * needs the image's old contents. */
    AttachmentDesc ldr = {LDR_FORMAT, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE,
                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    pfx->tonemap_pass = render_pass_create(ctx, &ldr, NULL);
    AttachmentDesc swapchain = ldr;
    swapchain.format = swapchain_format;
    pfx->final_pass = render_pass_create(ctx, &swapchain, NULL);

    VkPushConstantRange tonemap_push = {.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT, .size = sizeof(TonemapPush)};
    PipelineDesc desc = {
        .vertex_shader_path = SHADER_DIR "/fullscreen.vert.spv",
        .fragment_shader_path = SHADER_DIR "/tonemap.frag.spv",
        .set_layouts = &pfx->tonemap_set_layout,
        .set_layout_count = 1,
        .push_constant_ranges = &tonemap_push,
        .push_constant_range_count = 1,
        .render_pass = pfx->tonemap_pass,
        .has_color = true,
    };
    pipeline_create(ctx, &desc, &pfx->tonemap);

    VkPushConstantRange final_push = {.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT, .size = sizeof(FinalPush)};
    desc.fragment_shader_path = SHADER_DIR "/fxaa.frag.spv";
    desc.set_layouts = &pfx->final_set_layout;
    desc.push_constant_ranges = &final_push;
    desc.render_pass = pfx->final_pass;
    pipeline_create(ctx, &desc, &pfx->final);
    /* The same shader into the LDR format, for FXAA before scaling up. */
    desc.render_pass = pfx->tonemap_pass;
    pipeline_create(ctx, &desc, &pfx->fxaa);
}

void postfx_destroy_pipelines(GpuContext* ctx, PostFx* pfx) {
    pipeline_destroy(ctx, &pfx->tonemap);
    pipeline_destroy(ctx, &pfx->final);
    pipeline_destroy(ctx, &pfx->fxaa);
    vkDestroyRenderPass(ctx->device, pfx->tonemap_pass, NULL);
    vkDestroyRenderPass(ctx->device, pfx->final_pass, NULL);
}

void postfx_destroy_targets(GpuContext* ctx, PostFx* pfx) {
    for (uint32_t i = 0; i < pfx->bloom_mips; ++i) vkDestroyImageView(ctx->device, pfx->bloom_mip_views[i], NULL);
    if (pfx->bloom.handle) gpu_image_destroy(ctx, &pfx->bloom);
    if (pfx->ldr.handle) gpu_image_destroy(ctx, &pfx->ldr);
    if (pfx->aa.handle) gpu_image_destroy(ctx, &pfx->aa);
    pfx->bloom_mips = 0;
    vkDestroyFramebuffer(ctx->device, pfx->ldr_framebuffer, NULL);
    vkDestroyFramebuffer(ctx->device, pfx->aa_framebuffer, NULL);
    pfx->aa_framebuffer = VK_NULL_HANDLE;
    for (uint32_t i = 0; i < pfx->swapchain_image_count; ++i) {
        vkDestroyFramebuffer(ctx->device, pfx->swapchain_framebuffers[i], NULL);
    }
    free(pfx->swapchain_framebuffers);
    pfx->ldr_framebuffer = VK_NULL_HANDLE;
    pfx->swapchain_framebuffers = NULL;
    pfx->swapchain_image_count = 0;
}

void postfx_destroy(GpuContext* ctx, PostFx* pfx) {
    postfx_destroy_targets(ctx, pfx);
    pipeline_destroy(ctx, &pfx->bloom_down);
    pipeline_destroy(ctx, &pfx->bloom_up);
    pipeline_destroy(ctx, &pfx->histogram);
    pipeline_destroy(ctx, &pfx->exposure);
    gpu_buffer_destroy(ctx, &pfx->histogram_bins);
    gpu_buffer_destroy(ctx, &pfx->adapted_luminance);
    for (uint32_t i = 0; i < POSTFX_FRAMES; ++i) gpu_buffer_destroy(ctx, &pfx->exposure_readback[i]);
    vkDestroyDescriptorPool(ctx->device, pfx->pool, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, pfx->bloom_set_layout, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, pfx->histogram_set_layout, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, pfx->exposure_set_layout, NULL);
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

void postfx_resize(GpuContext* ctx, PostFx* pfx, VkExtent2D extent, VkExtent2D output_extent, uint32_t bloom_scale,
                   VkImageView hdr_view, VkImageView ao_view, VkImageView depth_view, VkSampler nearest_sampler,
                   const VkImageView* swapchain_views, uint32_t swapchain_image_count) {
    postfx_destroy_targets(ctx, pfx);

    /* Bloom chain: half size (or a quarter) down to a few pixels. The whole
     * image stays in GENERAL: each pass reads one mip while writing another.
     * The first downsample's 13 taps, two pixels apart, each a bilinear read
     * of 2x2 pixels, cover 6x6 pixels of the HDR image around each texel's
     * centre: at a quarter size, where a texel stands for 4x4 pixels, that
     * still reads every one of them (no bright pixel slips between taps and
     * flickers), for a quarter of the work, and the same for the last
     * upsample. The glow loses a little of its finest scale. */
    uint32_t s = bloom_scale >= 4 ? 4 : 2;
    VkExtent2D half = {extent.width >= s ? extent.width / s : 1, extent.height >= s ? extent.height / s : 1};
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
    pfx->ldr_framebuffer = framebuffer_create(ctx, pfx->tonemap_pass, pfx->ldr.view, VK_NULL_HANDLE, extent);
    /* Rendered smaller than the screen: FXAA runs at the render size, into
     * `aa`, which the final pass then only scales up (see postfx_record). */
    bool upscale = extent.width != output_extent.width || extent.height != output_extent.height;
    if (upscale) {
        gpu_image_create(ctx, extent, 1, LDR_FORMAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, &pfx->aa);
        pfx->aa_framebuffer = framebuffer_create(ctx, pfx->tonemap_pass, pfx->aa.view, VK_NULL_HANDLE, extent);
    }
    pfx->swapchain_framebuffers = malloc(swapchain_image_count * sizeof(VkFramebuffer));
    if (!pfx->swapchain_framebuffers) FATAL("Out of memory");
    pfx->swapchain_image_count = swapchain_image_count;
    for (uint32_t i = 0; i < swapchain_image_count; ++i) {
        pfx->swapchain_framebuffers[i] =
            framebuffer_create(ctx, pfx->final_pass, swapchain_views[i], VK_NULL_HANDLE, output_extent);
    }

    /* Image infos must outlive the vkUpdateDescriptorSets call. */
    VkDescriptorImageInfo infos[4 * BLOOM_MAX_MIPS];
    VkWriteDescriptorSet writes[4 * BLOOM_MAX_MIPS + 6];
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
    writes[n++] = image_write(pfx->histogram_set, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &tonemap_infos[0]);
    VkDescriptorImageInfo depth_info = {.sampler = nearest_sampler, .imageView = depth_view,
                                        .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
    writes[n++] = image_write(pfx->histogram_set, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &depth_info);
    VkDescriptorImageInfo final_info = {.sampler = pfx->linear_sampler,
                                        .imageView = pfx->ldr.view,
                                        .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    writes[n++] = image_write(pfx->final_set, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &final_info);
    VkDescriptorImageInfo final_aa_info = final_info;
    if (upscale) {
        final_aa_info.imageView = pfx->aa.view;
        writes[n++] = image_write(pfx->final_aa_set, 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &final_aa_info);
    }
    vkUpdateDescriptorSets(ctx->device, n, writes, 0, NULL);
}

/* Compute writes finished before the next stage's reads (and writes). */
static void memory_barrier(VkCommandBuffer cmd, VkPipelineStageFlags dst_stage, VkAccessFlags dst_access) {
    gpu_memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, dst_stage, dst_access);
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
    gpu_image_barrier(cmd, &pfx->bloom, 0, pfx->bloom_mips, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    if (!enabled) return; /* tonemap.frag skips it; the layout is all it needs */

    for (uint32_t i = 0; i < pfx->bloom_mips; ++i) {
        VkExtent2D source = i == 0 ? extent : mip_extent(pfx->bloom.extent, i - 1);
        bloom_dispatch(cmd, &pfx->bloom_down, pfx->bloom_down_sets[i], mip_extent(pfx->bloom.extent, i), source,
                       i == 0);
        memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    }
    for (uint32_t i = pfx->bloom_mips - 1; i-- > 0;) {
        bloom_dispatch(cmd, &pfx->bloom_up, pfx->bloom_up_sets[i], mip_extent(pfx->bloom.extent, i),
                       mip_extent(pfx->bloom.extent, i + 1), false);
        memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    }
}

static void buffer_barrier(VkCommandBuffer cmd, VkPipelineStageFlags src_stage, VkAccessFlags src_access,
                           VkPipelineStageFlags dst_stage, VkAccessFlags dst_access) {
    gpu_memory_barrier(cmd, src_stage, src_access, dst_stage, dst_access);
}

/* Measures the HDR image's brightness and updates the adapted luminance
 * that tone mapping reads. Both buffers are shared by the frames in flight,
 * so each frame waits for the previous one's use of them. */
/* The correction tonemap.frag applies for an adapted luminance (keep in step). */
static float exposure_stops(float adapted_luminance) {
    if (!(adapted_luminance > 0.0f)) return 0.0f;
    float stops = log2f(AUTO_EXPOSURE_KEY / fmaxf(adapted_luminance, 1e-6f));
    float a = fabsf(stops);
    float corrected = AUTO_EXPOSURE_ADAPTATION * fminf(a, AUTO_EXPOSURE_PARTIAL_STOPS) +
                      fmaxf(a - AUTO_EXPOSURE_PARTIAL_STOPS, 0.0f);
    return stops < 0.0f ? -corrected : corrected;
}

float postfx_exposure_stops(const PostFx* pfx, uint32_t frame) {
    return exposure_stops(*(const float*)pfx->exposure_readback[frame % POSTFX_FRAMES].mapped);
}

static void record_auto_exposure(PostFx* pfx, VkCommandBuffer cmd, VkExtent2D extent, float dt, uint32_t frame) {
    const VkAccessFlags rw = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    if (pfx->exposure_reset) {
        /* The previous frame's passes may still be using them. */
        buffer_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                       0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        vkCmdFillBuffer(cmd, pfx->histogram_bins.handle, 0, VK_WHOLE_SIZE, 0);
        vkCmdFillBuffer(cmd, pfx->adapted_luminance.handle, 0, VK_WHOLE_SIZE, 0);
        buffer_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, rw);
        pfx->exposure_reset = false;
    }
    /* Last frame's exposure pass cleared the histogram (and its tone mapping
     * read the luminance, which this frame's exposure pass overwrites). */
    buffer_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                   VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, rw);

    HistogramPush hp = {HISTOGRAM_MIN_LOG2, 1.0f / HISTOGRAM_LOG2_RANGE};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pfx->histogram.handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pfx->histogram.layout, 0, 1, &pfx->histogram_set,
                            0, NULL);
    vkCmdPushConstants(cmd, pfx->histogram.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(hp), &hp);
    /* One thread per 2x2 pixels, 16x16 threads per group. */
    vkCmdDispatch(cmd, (extent.width + 31) / 32, (extent.height + 31) / 32, 1);
    buffer_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, rw);

    ExposurePush ep = {HISTOGRAM_MIN_LOG2, HISTOGRAM_LOG2_RANGE, dt, ADAPT_SPEED_UP, ADAPT_SPEED_DOWN,
                       METER_LOW_CUT, METER_HIGH_CUT};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pfx->exposure.handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pfx->exposure.layout, 0, 1, &pfx->exposure_set, 0,
                            NULL);
    vkCmdPushConstants(cmd, pfx->exposure.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(ep), &ep);
    vkCmdDispatch(cmd, 1, 1, 1);
    buffer_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                   VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                   VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT);

    /* A copy for the CPU (to show the exposure), read once this frame is done. */
    VkBufferCopy copy = {.size = sizeof(float)};
    vkCmdCopyBuffer(cmd, pfx->adapted_luminance.handle, pfx->exposure_readback[frame % POSTFX_FRAMES].handle, 1,
                    &copy);
    buffer_barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                   VK_ACCESS_HOST_READ_BIT);
}

static void begin_fullscreen(VkCommandBuffer cmd, VkRenderPass pass, VkFramebuffer framebuffer, VkExtent2D extent,
                             const Pipeline* pipeline, VkDescriptorSet set) {
    render_pass_begin(cmd, pass, framebuffer, extent, NULL, 0);
    VkViewport viewport = {.width = (float)extent.width, .height = (float)extent.height, .maxDepth = 1.0f};
    VkRect2D scissor = {{0, 0}, extent};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->layout, 0, 1, &set, 0, NULL);
}

void postfx_record(PostFx* pfx, VkCommandBuffer cmd, VkImage swapchain_image, uint32_t image_index,
                   VkExtent2D extent, VkExtent2D output_extent, const PostFxSettings* settings) {
    bool bloom = settings->bloom_strength > 0.0f && !settings->show_ao;
    bool auto_exposure = settings->auto_exposure && !settings->show_ao;
    if (auto_exposure) record_auto_exposure(pfx, cmd, extent, settings->dt, settings->frame);
    if (settings->step_done) settings->step_done(settings->step_user, POSTFX_STEP_EXPOSURE);
    record_bloom(pfx, cmd, extent, bloom);
    if (settings->step_done) settings->step_done(settings->step_user, POSTFX_STEP_BLOOM);

    /* Tone mapping into the LDR image (the previous frame's FXAA pass may
     * still be reading it). */
    gpu_image_barrier(cmd, &pfx->ldr, 0, 1, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    begin_fullscreen(cmd, pfx->tonemap_pass, pfx->ldr_framebuffer, extent, &pfx->tonemap, pfx->tonemap_set);
    TonemapPush tp = {settings->exposure, settings->show_ao ? 1u : 0u, bloom ? settings->bloom_strength : 0.0f,
                      1.0f / (float)pfx->bloom_mips, auto_exposure ? AUTO_EXPOSURE_KEY : 0.0f,
                      AUTO_EXPOSURE_ADAPTATION, AUTO_EXPOSURE_PARTIAL_STOPS};
    vkCmdPushConstants(cmd, pfx->tonemap.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(tp), &tp);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    vkCmdEndRenderPass(cmd);
    gpu_image_barrier(cmd, &pfx->ldr, 0, 1, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                      VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (settings->step_done) settings->step_done(settings->step_user, POSTFX_STEP_TONEMAP);

    /* Rendered smaller than the screen, FXAA runs first, at the render size,
     * into `aa`: anti-aliasing at the screen's size would run its edge
     * analysis on every screen pixel, 1.8 times as many at a 0.75 render
     * scale, though it only finds the staircases on the smaller image's
     * grid anyway. The final pass then only scales the result up. */
    VkDescriptorSet final_set = pfx->final_set;
    uint32_t final_flags = settings->fxaa ? FINAL_FXAA : 0u;
    if (settings->fxaa && pfx->aa.handle) {
        /* The previous frame's final pass may still be reading it. */
        gpu_image_barrier(cmd, &pfx->aa, 0, 1, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        begin_fullscreen(cmd, pfx->tonemap_pass, pfx->aa_framebuffer, extent, &pfx->fxaa, pfx->final_set);
        FinalPush ap = {{1.0f / (float)extent.width, 1.0f / (float)extent.height},
                        {1.0f / (float)extent.width, 1.0f / (float)extent.height},
                        FINAL_FXAA | FINAL_KEEP_SRGB};
        vkCmdPushConstants(cmd, pfx->fxaa.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ap), &ap);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRenderPass(cmd);
        gpu_image_barrier(cmd, &pfx->aa, 0, 1, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                          VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        final_set = pfx->final_aa_set;
        final_flags = 0u;
    }

    /* FXAA (or a copy) into the swapchain image, scaling the picture up to
     * it if it was rendered smaller (with bilinear filtering). */
    gpu_image_barrier_raw(cmd, swapchain_image, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1,
                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    begin_fullscreen(cmd, pfx->final_pass, pfx->swapchain_framebuffers[image_index], output_extent, &pfx->final,
                     final_set);
    FinalPush fp = {{1.0f / (float)extent.width, 1.0f / (float)extent.height},
                    {1.0f / (float)output_extent.width, 1.0f / (float)output_extent.height}, final_flags};
    vkCmdPushConstants(cmd, pfx->final.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(fp), &fp);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    /* The pass stays open: see postfx.h. */
}
