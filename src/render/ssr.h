#ifndef ENGINE_SSR_H
#define ENGINE_SSR_H

#include "render/gpu_resources.h"
#include "render/pipeline.h"

/*
 * Screen-space reflections (SSR): mirror images of what's on screen, on
 * smooth surfaces.
 *
 * Environment reflections come from the environment map, which can't know
 * what stands around a surface: a polished floor reflects the sky, not the
 * pillars beside it. The picture just drawn does know: for each pixel of a
 * smooth surface, ssr.comp follows the reflected ray across the image,
 * comparing its depth with the depth buffer's, and where the ray goes behind
 * a surface, that surface's colour is what the pixel reflects. That colour
 * then takes the place of the environment map's in the pixel: the
 * reflection the lighting pass added comes off, the found one goes on,
 * scaled by the same reflectance.
 *
 * What it can't do: reflect what's off screen or hidden behind something
 * (the ray leaves the picture or the depth buffer has nothing there: the
 * environment map stays), or blur for rough surfaces (they're left out,
 * fading in between). The prepass writes each surface's reflectance,
 * roughness and the environment's reflection for it (prepass_extra.frag),
 * worked out as the lighting pass does it, with the normal map's normal.
 * It runs after the lighting pass, in a compute shader, and writes a new
 * picture (`result`) that the passes after it read in place of the HDR
 * target. Off unless --ssr (or R).
 */
typedef struct Ssr {
    VkDescriptorSetLayout set_layout; /* set 1 */
    VkDescriptorPool pool;
    VkDescriptorSet set;
    Pipeline pipeline;
    GpuImage result; /* RGBA16F: the HDR picture with the reflections */
} Ssr;

void ssr_create(GpuContext* ctx, VkDescriptorSetLayout scene_set_layout, Ssr* out);
void ssr_destroy(GpuContext* ctx, Ssr* ssr);
/* (Re)creates `result` and points the descriptors at it and at the
 * prepass's and lighting pass's targets. `nearest` and `linear` are
 * clamp-to-edge samplers. */
void ssr_resize(GpuContext* ctx, Ssr* ssr, VkExtent2D extent, VkImageView hdr_view, VkImageView depth_view,
                VkImageView normal_view, VkImageView surface_view, VkImageView environment_view, VkSampler nearest,
                VkSampler linear);
void ssr_destroy_targets(GpuContext* ctx, Ssr* ssr);
/* Expects the HDR target, depth, normals, the surface and environment
 * targets readable by compute shaders; leaves `result` in SHADER_READ_ONLY_OPTIMAL for compute
 * and fragment shaders. */
void ssr_record(Ssr* ssr, VkCommandBuffer cmd, VkDescriptorSet scene_set);

#endif
