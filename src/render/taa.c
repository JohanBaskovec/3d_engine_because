#include "render/taa.h"

#include <string.h>

#include "core/array.h"
#include "core/log.h"

#define TAA_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT /* a guaranteed storage-image format */
#define TAA_BLEND 0.1f /* how much of this frame goes into the average */

enum {
    TAA_BINDING_CURRENT,     /* sampled: the HDR target, jittered */
    TAA_BINDING_DEPTH,       /* sampled */
    TAA_BINDING_HISTORY,     /* sampled, bilinear: last frame's result */
    TAA_BINDING_HISTORY_OUT, /* storage */
    TAA_BINDING_RESOLVED,    /* storage */
    TAA_BINDING_VELOCITY,    /* sampled: the prepass's motion vectors */
    TAA_BINDING_COUNT
};

static bool is_storage(uint32_t binding) {
    return binding == TAA_BINDING_HISTORY_OUT || binding == TAA_BINDING_RESOLVED;
}

/* taa.comp's push constants. */
typedef struct TaaPush {
    Mat4 reproject; /* this frame's image (NDC and depth) -> last frame's, both without jitter */
    Vec4 params;    /* x: 1 = the history is valid; y: how much of this frame to blend in; zw: the jitter, in uv */
} TaaPush;

void taa_create(GpuContext* ctx, Taa* out) {
    memset(out, 0, sizeof(*out));
    VkDescriptorSetLayoutBinding bindings[TAA_BINDING_COUNT];
    for (uint32_t i = 0; i < TAA_BINDING_COUNT; ++i) {
        bindings[i] = (VkDescriptorSetLayoutBinding){
            .binding = i,
            .descriptorType = is_storage(i) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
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

    /* Two sets, one per history image being written: four samplers and two
     * storage images each. */
    VkDescriptorPoolSize sizes[2] = {
        {.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 4 * 2},
        {.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 2 * 2},
    };
    VkDescriptorPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 2,
        .poolSizeCount = (uint32_t)ARRAY_COUNT(sizes),
        .pPoolSizes = sizes,
    };
    VK_CHECK(vkCreateDescriptorPool(ctx->device, &pool_info, NULL, &out->pool));
    VkDescriptorSetLayout layouts[2] = {out->set_layout, out->set_layout};
    VkDescriptorSetAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = out->pool,
        .descriptorSetCount = 2,
        .pSetLayouts = layouts,
    };
    VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, out->sets));
    pipeline_create_compute(ctx, SHADER_DIR "/taa.comp.spv", &out->set_layout, 1, sizeof(TaaPush), &out->pipeline);
}

void taa_destroy(GpuContext* ctx, Taa* taa) {
    taa_destroy_targets(ctx, taa);
    pipeline_destroy(ctx, &taa->pipeline);
    vkDestroyDescriptorPool(ctx->device, taa->pool, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, taa->set_layout, NULL);
    memset(taa, 0, sizeof(*taa));
}

void taa_destroy_targets(GpuContext* ctx, Taa* taa) {
    for (uint32_t i = 0; i < 2; ++i) {
        if (taa->history[i].handle) gpu_image_destroy(ctx, &taa->history[i]);
    }
    if (taa->resolved.handle) gpu_image_destroy(ctx, &taa->resolved);
}

void taa_resize(GpuContext* ctx, Taa* taa, VkExtent2D extent, VkExtent2D output_extent, VkImageView hdr_view,
                VkImageView depth_view, VkImageView velocity_view, VkSampler nearest, VkSampler linear) {
    (void)extent; /* the inputs' size: the shader reads it from them */
    taa_destroy_targets(ctx, taa);
    VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    for (uint32_t i = 0; i < 2; ++i) {
        gpu_image_create(ctx, output_extent, 1, TAA_FORMAT, usage, VK_IMAGE_ASPECT_COLOR_BIT, &taa->history[i]);
    }
    gpu_image_create(ctx, output_extent, 1, TAA_FORMAT, usage, VK_IMAGE_ASPECT_COLOR_BIT, &taa->resolved);
    /* The histories stay in GENERAL, where they can be written and read. */
    VkCommandBuffer cmd = gpu_immediate_begin(ctx);
    for (uint32_t i = 0; i < 2; ++i) {
        gpu_image_barrier(cmd, &taa->history[i], 0, 1, 0, 0, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                          VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    }
    gpu_immediate_submit(ctx, cmd);
    taa->history_valid = false;

    for (uint32_t s = 0; s < 2; ++s) {
        VkDescriptorImageInfo infos[TAA_BINDING_COUNT] = {
            [TAA_BINDING_CURRENT] = {.sampler = nearest, .imageView = hdr_view,
                                     .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
            [TAA_BINDING_DEPTH] = {.sampler = nearest, .imageView = depth_view,
                                   .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
            [TAA_BINDING_HISTORY] = {.sampler = linear, .imageView = taa->history[1 - s].view,
                                     .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
            [TAA_BINDING_HISTORY_OUT] = {.imageView = taa->history[s].view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
            [TAA_BINDING_RESOLVED] = {.imageView = taa->resolved.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
            [TAA_BINDING_VELOCITY] = {.sampler = nearest, .imageView = velocity_view,
                                      .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        };
        VkWriteDescriptorSet writes[TAA_BINDING_COUNT];
        for (uint32_t i = 0; i < TAA_BINDING_COUNT; ++i) {
            writes[i] = (VkWriteDescriptorSet){
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = taa->sets[s],
                .dstBinding = i,
                .descriptorCount = 1,
                .descriptorType =
                    is_storage(i) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &infos[i],
            };
        }
        vkUpdateDescriptorSets(ctx->device, (uint32_t)ARRAY_COUNT(writes), writes, 0, NULL);
    }
}

/* Shifts what `view_proj` projects by (ox, oy) in normalised device
 * coordinates. */
static Mat4 shift(Mat4 view_proj, float ox, float oy) {
    for (int col = 0; col < 4; ++col) {
        MAT4_AT(view_proj, 0, col) += ox * MAT4_AT(view_proj, 3, col);
        MAT4_AT(view_proj, 1, col) += oy * MAT4_AT(view_proj, 3, col);
    }
    return view_proj;
}

Mat4 taa_jitter(Taa* taa, Mat4 view_proj, VkExtent2D extent) {
    /* Halton points 1..8, centred on the pixel: -0.5..0.5 pixels each way. */
    uint32_t index = taa->phase % TAA_JITTER_PHASES + 1;
    ++taa->phase;
    float jx = vm_halton(index, 2) - 0.5f;
    float jy = vm_halton(index, 3) - 0.5f;
    /* A pixel is 2 / size in normalised device coordinates. Shifting x by o
     * after the division by w means adding o * w to clip-space x: row 0 of
     * the matrix gains o times row 3 (the one that makes w). Done on the
     * image (after the pre-rotation), so it moves by image pixels. */
    taa->jitter_x = 2.0f * jx / (float)extent.width;
    taa->jitter_y = 2.0f * jy / (float)extent.height;
    return shift(view_proj, taa->jitter_x, taa->jitter_y);
}

Mat4 taa_previous_view_proj(const Taa* taa, Mat4 view_proj) {
    return shift(taa->has_previous ? taa->previous_view_proj : view_proj, taa->jitter_x, taa->jitter_y);
}

void taa_record(Taa* taa, VkCommandBuffer cmd, Mat4 view_proj) {
    uint32_t cur = taa->parity;
    GpuImage* out = &taa->history[cur];
    GpuImage* in = &taa->history[1 - cur];
    /* Shared by the frames in flight: the previous frame's post-processing
     * may still be reading `resolved`, and its resolve reading the history
     * this one overwrites; the other history it wrote is read now. */
    gpu_image_barrier(cmd, &taa->resolved, 0, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      0, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_GENERAL);
    gpu_image_barrier(cmd, out, 0, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
    gpu_image_barrier(cmd, in, 0, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                      VK_IMAGE_LAYOUT_GENERAL);

    /* From this frame's image back to the world (inverse), then into last
     * frame's image. Neither has jitter: the history is the steady average,
     * and a still camera must find each pixel where it was. */
    Mat4 previous = taa->has_previous ? taa->previous_view_proj : view_proj;
    TaaPush push = {
        .reproject = mat4_mul(previous, mat4_inverse(view_proj)),
        /* The jitter from normalised device coordinates (-1..1) to uv (0..1). */
        .params = vec4(taa->history_valid ? 1.0f : 0.0f, TAA_BLEND, 0.5f * taa->jitter_x, 0.5f * taa->jitter_y),
    };
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, taa->pipeline.handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, taa->pipeline.layout, 0, 1, &taa->sets[cur], 0, NULL);
    vkCmdPushConstants(cmd, taa->pipeline.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, (out->extent.width + 7) / 8, (out->extent.height + 7) / 8, 1);

    gpu_image_barrier(cmd, &taa->resolved, 0, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    taa->previous_view_proj = view_proj;
    taa->has_previous = true;
    taa->history_valid = true;
    taa->parity = 1 - cur;
}
