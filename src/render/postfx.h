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
 *   fxaa      only when rendered smaller than the screen: FXAA at the render
 *             size, LDR image -> `aa`
 *   final     FXAA anti-aliasing (or a plain copy, scaled up) -> swapchain
 */
#define BLOOM_MAX_MIPS 6
#define POSTFX_FRAMES 2 /* frames in flight */

/* The steps postfx_record reports as they're recorded (for GPU timing). */
typedef enum PostFxStep { POSTFX_STEP_EXPOSURE, POSTFX_STEP_BLOOM, POSTFX_STEP_TONEMAP } PostFxStep;

typedef struct PostFxSettings {
    float exposure;     /* multiplier; with auto exposure, compensation on top of it */
    bool auto_exposure; /* adapt to the scene's brightness */
    float dt;           /* seconds since the last frame, for adaptation */
    uint32_t frame;     /* frame-in-flight index, for the exposure readback */
    float bloom_strength; /* 0 = off */
    bool fxaa;
    bool show_ao; /* debug view */
    /* Optional: called after each step's commands are recorded. */
    void (*step_done)(void* user, PostFxStep step);
    void* step_user;
} PostFxSettings;

typedef struct PostFx {
    VkSampler linear_sampler; /* bilinear, clamp to edge, no anisotropy */
    VkDescriptorPool pool;

    VkDescriptorSetLayout bloom_set_layout;
    Pipeline bloom_down;
    Pipeline bloom_up;
    GpuImage bloom; /* RGBA16F, half (or a quarter of) the render size, bloom_mips mips */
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
    GpuBuffer histogram_bins;    /* 2 x 256 uints (geometry, sky), cleared by the exposure pass */
    GpuBuffer adapted_luminance; /* one float, persists across frames */
    bool exposure_reset;         /* zero both buffers before the next use */
    GpuBuffer exposure_readback[POSTFX_FRAMES]; /* host copy of the adapted luminance, per frame */

    VkDescriptorSetLayout tonemap_set_layout;
    VkDescriptorSet tonemap_set;
    Pipeline tonemap;
    GpuImage ldr; /* RGBA8, tone mapped */
    VkRenderPass tonemap_pass;
    VkFramebuffer ldr_framebuffer;

    VkDescriptorSetLayout final_set_layout;
    VkDescriptorSet final_set;    /* samples `ldr` */
    VkDescriptorSet final_aa_set; /* samples `aa` */
    Pipeline final;
    Pipeline fxaa;       /* fxaa.frag into `aa` */
    GpuImage aa;         /* RGBA8, like `ldr`; only when the render size isn't the screen's */
    VkFramebuffer aa_framebuffer;
    VkRenderPass final_pass;               /* into a swapchain image */
    VkFramebuffer* swapchain_framebuffers; /* one per swapchain image */
    uint32_t swapchain_image_count;
} PostFx;

void postfx_create(GpuContext* ctx, PostFx* out);
void postfx_destroy(GpuContext* ctx, PostFx* pfx);
/* Render passes and the pipelines built against them. */
void postfx_create_pipelines(GpuContext* ctx, PostFx* pfx, VkFormat swapchain_format);
void postfx_destroy_pipelines(GpuContext* ctx, PostFx* pfx);
/* (Re)creates the screen-sized images and framebuffers (including one per
 * swapchain image) and points the descriptors at them and at the renderer's
 * HDR, AO and depth images. Only while no frame is in flight, and after
 * postfx_create_pipelines. */
/* `extent` is the size the scene is rendered at, `output_extent` the
 * swapchain's: the final pass scales from one to the other. The bloom chain
 * starts at 1/bloom_scale of `extent` (2 or 4). */
void postfx_resize(GpuContext* ctx, PostFx* pfx, VkExtent2D extent, VkExtent2D output_extent, uint32_t bloom_scale,
                   VkImageView hdr_view, VkImageView ao_view, VkImageView depth_view, VkSampler nearest_sampler,
                   const VkImageView* swapchain_views, uint32_t swapchain_image_count);
void postfx_destroy_targets(GpuContext* ctx, PostFx* pfx);
/* The auto exposure correction (in stops, + = brighter) applied by frame
 * `frame`'s tone mapping. Only once that frame has finished on the GPU, and
 * only meaningful if it had auto exposure on. */
float postfx_exposure_stops(const PostFx* pfx, uint32_t frame);
/* Expects the HDR and AO images readable by compute and fragment shaders,
 * and depth in DEPTH_STENCIL_READ_ONLY_OPTIMAL, readable by compute shaders.
 * Leaves the final pass open on the swapchain image (in
 * COLOR_ATTACHMENT_OPTIMAL), so the caller can draw over the picture (the
 * stats overlay) before ending it with vkCmdEndRenderPass. */
void postfx_record(PostFx* pfx, VkCommandBuffer cmd, VkImage swapchain_image, uint32_t image_index,
                   VkExtent2D extent, VkExtent2D output_extent, const PostFxSettings* settings);

#endif
