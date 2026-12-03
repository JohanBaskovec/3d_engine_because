#ifndef ENGINE_POSTFX_H
#define ENGINE_POSTFX_H

#include <stdbool.h>

#include "render/gpu_resources.h"
#include "render/pipeline.h"

/*
 * Everything after lighting, from the HDR image to the swapchain:
 *
 *   exposure  compute: luminance histogram of the HDR image, then the adapted
 *             average luminance (luminance_histogram.comp, auto_exposure.comp)
 *   bloom     compute: a chain of ever smaller blurred copies of the HDR image,
 *             summed back up (bloom_down.comp, bloom_up.comp)
 *   tonemap   HDR + bloom -> 8-bit sRGB-encoded image, luma in alpha
 *   final     FXAA anti-aliasing (or a plain copy) -> swapchain
 */
#define BLOOM_MAX_MIPS 6

typedef struct PostFxSettings {
    float exposure;     /* multiplier; with auto exposure, compensation on top of it */
    bool auto_exposure; /* adapt to the scene's brightness */
    float dt;           /* seconds since the last frame, for adaptation */
    float bloom_strength; /* 0 = off */
    bool fxaa;
    bool show_ao; /* debug view */
} PostFxSettings;

typedef struct PostFx {
    VkSampler linear_sampler; /* bilinear, clamp to edge, no anisotropy */
    VkDescriptorPool pool;

    VkDescriptorSetLayout bloom_set_layout;
    Pipeline bloom_down;
    Pipeline bloom_up;
    GpuImage bloom; /* RGBA16F, half the screen size, bloom_mips mips */
    uint32_t bloom_mips;
    VkImageView bloom_mip_views[BLOOM_MAX_MIPS];
    VkDescriptorSet bloom_down_sets[BLOOM_MAX_MIPS]; /* writes mip i */
    VkDescriptorSet bloom_up_sets[BLOOM_MAX_MIPS];   /* mip i += mip i + 1 */

    VkDescriptorSetLayout histogram_set_layout;
    VkDescriptorSet histogram_set;
    Pipeline histogram;
    VkDescriptorSetLayout exposure_set_layout;
    VkDescriptorSet exposure_set;
    Pipeline exposure;
    GpuBuffer histogram_bins;    /* 256 uints, cleared by the exposure pass */
    GpuBuffer adapted_luminance; /* one float, persists across frames */
    bool exposure_reset;         /* zero both buffers before the next use */

    VkDescriptorSetLayout tonemap_set_layout;
    VkDescriptorSet tonemap_set;
    Pipeline tonemap;
    GpuImage ldr; /* RGBA8, tone mapped */

    VkDescriptorSetLayout final_set_layout;
    VkDescriptorSet final_set;
    Pipeline final;
} PostFx;

void postfx_create(GpuContext* ctx, PostFx* out);
void postfx_destroy(GpuContext* ctx, PostFx* pfx);
void postfx_create_pipelines(GpuContext* ctx, PostFx* pfx, VkFormat swapchain_format);
void postfx_destroy_pipelines(GpuContext* ctx, PostFx* pfx);
/* (Re)creates the screen-sized images and points the descriptors at them
 * and at the renderer's HDR and AO images. Only while no frame is in flight. */
void postfx_resize(GpuContext* ctx, PostFx* pfx, VkExtent2D extent, VkImageView hdr_view, VkImageView ao_view,
                   VkSampler nearest_sampler);
void postfx_destroy_targets(GpuContext* ctx, PostFx* pfx);
/* Expects the HDR and AO images readable by compute and fragment shaders.
 * Leaves the swapchain image in COLOR_ATTACHMENT_OPTIMAL. */
void postfx_record(PostFx* pfx, VkCommandBuffer cmd, VkImage swapchain_image, VkImageView swapchain_view,
                   VkExtent2D extent, const PostFxSettings* settings);

#endif
