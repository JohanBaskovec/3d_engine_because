#ifndef ENGINE_SSAO_H
#define ENGINE_SSAO_H

#include <stdbool.h>

#include "render/gpu_resources.h"
#include "render/pipeline.h"

/*
 * Screen-space ambient occlusion: from the depth prepass's depth and normals,
 * estimates how enclosed each pixel's surface is (ssao.comp, at half
 * resolution), then smooths and upsamples the result without blurring across
 * depth edges (ssao_blur.comp). mesh.frag darkens environment light with it.
 */
#define SSAO_SAMPLES 16
#define SSAO_LEAN_SAMPLES 8

typedef struct Ssao {
    VkDescriptorSetLayout set_layout; /* set 1 of both compute shaders */
    VkDescriptorPool pool;
    VkDescriptorSet set;
    Pipeline pipeline;      /* SSAO_SAMPLES samples per pixel */
    Pipeline lean_pipeline; /* SSAO_LEAN_SAMPLES, for the medium preset */
    Pipeline blur_pipeline;
    GpuImage raw;    /* RGBA16F: occlusion (noisy) and view distance, half resolution */
    GpuImage result; /* R32F, blurred, full resolution; sampled by mesh.frag */
} Ssao;

void ssao_create(GpuContext* ctx, VkDescriptorSetLayout scene_set_layout, Ssao* out);
void ssao_destroy(GpuContext* ctx, Ssao* ssao);
/* (Re)creates the screen-sized images and points the descriptors at them and
 * at the prepass outputs. `sampler` must be a nearest-filtering sampler. */
void ssao_resize(GpuContext* ctx, Ssao* ssao, VkExtent2D extent, VkImageView depth_view, VkImageView normal_view,
                 VkSampler sampler);
/* Records both passes (expects the depth and normal buffers to be readable
 * by compute shaders), leaving `result` ready for fragment shaders, with
 * half the samples if `lean`. When disabled it only moves `result` to that
 * layout. */
void ssao_record(Ssao* ssao, VkCommandBuffer cmd, VkDescriptorSet scene_set, bool enabled, bool lean);

#endif
