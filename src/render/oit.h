#ifndef ENGINE_OIT_H
#define ENGINE_OIT_H

#include <stdbool.h>

#include "render/gpu_resources.h"
#include "render/pipeline.h"

/*
 * Weighted blended order-independent transparency (McGuire and Bavoil, 2013).
 *
 * Blending one transparent surface over another gives the right colour only
 * if the farther one is drawn first, and sorting whole primitives can't order
 * ones that cross or interleave. Weighted blended OIT gives up on exact order:
 * every transparent fragment adds to two screen-sized targets, with blend
 * operations that don't care about order:
 *
 *   accum.rgb  (RGBA16F) += colour * alpha * weight
 *   accum.a              *= 1 - alpha      ("revealage")
 *   weight.r   (R16F)    += alpha * weight
 *
 * The revealage ends up as how much of the background still shows through
 * all the layers. accum.rgb / weight.r is the layers' average colour,
 * weighted by alpha and by `weight`, which favours fragments near the camera
 * (they are more likely to be in front). A full-screen pass then blends that
 * average over the opaque picture with coverage 1 - revealage.
 *
 * (The paper keeps alpha * weight in accum.a and the revealage in a target of
 * its own. That needs different blending per target, an optional feature
 * phones don't all have; with this layout every target adds up its colour
 * channels and multiplies its alpha.)
 *
 * The coverage is exact; the colour is an approximation, close when layers
 * have similar colours or very different depths, and it never pops as the
 * camera moves (sorting does, when two primitives swap order).
 *
 * The accumulation pass draws the transparent primitives with mesh_oit.frag
 * after the depth prepass, testing against its depth without writing it. The
 * composite is drawn at the end of the lighting pass (oit_composite.frag).
 */
#define OIT_ACCUM_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT
#define OIT_WEIGHT_FORMAT VK_FORMAT_R16_SFLOAT

typedef struct Oit {
    VkRenderPass pass;                /* accum and weight, plus the prepass depth (read only) */
    VkDescriptorSetLayout set_layout; /* the composite's set 0: accum, weight */
    VkDescriptorPool pool;
    VkDescriptorSet set;
    Pipeline composite_pipeline;
    GpuImage accum, weight; /* render resolution, shared by the frames in flight */
    VkFramebuffer framebuffer;
} Oit;

void oit_create(GpuContext* ctx, VkFormat depth_format, Oit* out);
void oit_destroy(GpuContext* ctx, Oit* oit);
/* The composite pipeline draws inside the lighting pass. */
void oit_create_pipelines(GpuContext* ctx, Oit* oit, VkRenderPass lighting_pass);
void oit_destroy_pipelines(GpuContext* ctx, Oit* oit);
/* (Re)creates the targets at the render resolution, with the framebuffer
 * around them and the depth buffer, and points the descriptors at them.
 * `sampler` must be a nearest-filtering sampler. */
void oit_resize(GpuContext* ctx, Oit* oit, VkExtent2D extent, VkImageView depth_view, VkSampler sampler);
void oit_destroy_targets(GpuContext* ctx, Oit* oit);

/* Starts the accumulation pass, clearing both targets; expects depth in
 * DEPTH_STENCIL_READ_ONLY_OPTIMAL, readable by the depth test. */
void oit_begin(Oit* oit, VkCommandBuffer cmd, VkExtent2D extent);
/* Ends it and makes the targets readable by the composite. */
void oit_end(Oit* oit, VkCommandBuffer cmd);
/* Inside the lighting pass, after the opaque surfaces: blends the
 * transparent layers over them. */
void oit_composite(Oit* oit, VkCommandBuffer cmd);

#endif
