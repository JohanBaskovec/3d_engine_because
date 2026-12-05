#ifndef ENGINE_TRANSMISSION_H
#define ENGINE_TRANSMISSION_H

#include <stdbool.h>

#include "render/gpu_resources.h"

/*
 * Transmission: surfaces that let light through, like glass and water (glTF
 * KHR_materials_transmission, with KHR_materials_volume for thick ones).
 *
 * Alpha blending fades a surface out evenly: right for a thin veil, but glass
 * bends what's behind it, blurs it when frosted and tints it by its colour.
 * Doing that means reading the picture behind the surface at another place
 * than the pixel being drawn, so it has to exist already:
 *
 * 1. The lighting pass draws everything else (sky, opaque surfaces, blended
 *    ones, fog). Transmissive materials stay out of the depth prepass, the
 *    shadows and the light probes, like blended ones.
 * 2. The picture is copied into `background`, and its mips are made by
 *    halving it again and again: each mip is a blurrier copy.
 * 3. The transmission pass draws the transmissive surfaces over the
 *    picture, farthest first, writing depth so the nearest one wins
 *    (mesh_transmission.frag). Each reads the copy
 *    where the light it lets through comes from: straight behind it for a
 *    thin surface, offset by refraction through a thick one, from a blurrier
 *    mip the rougher it is.
 *
 * What one transmissive surface sees through another is only the copy, made
 * before either was drawn: a glass behind a glass disappears. Light from
 * spot and point lights seen through the surface (its highlights from
 * behind) is left out too.
 *
 * Nothing is copied when no transmissive surface is in view.
 */

typedef struct Transmission {
    VkRenderPass pass;      /* the HDR target (kept) and depth (tested and written) */
    GpuImage background;    /* the picture before the pass, with mips; GENERAL */
    VkFramebuffer framebuffer;
    VkFormat color_format;
} Transmission;

void transmission_create(GpuContext* ctx, VkFormat color_format, VkFormat depth_format, Transmission* out);
void transmission_destroy(GpuContext* ctx, Transmission* t);
/* (Re)creates the copy at the render resolution, and the framebuffer around
 * the HDR target and depth. */
void transmission_resize(GpuContext* ctx, Transmission* t, VkExtent2D extent, VkImageView hdr_view,
                         VkImageView depth_view);
void transmission_destroy_targets(GpuContext* ctx, Transmission* t);

/* Copies the HDR target (in COLOR_ATTACHMENT_OPTIMAL, just drawn) into the
 * background, makes its mips, and begins the pass. The HDR target must have
 * been created with TRANSFER_SRC usage; depth must be in
 * DEPTH_STENCIL_ATTACHMENT_OPTIMAL. */
void transmission_begin(Transmission* t, VkCommandBuffer cmd, VkImage hdr, VkExtent2D extent);
/* Ends the pass; the HDR target is in COLOR_ATTACHMENT_OPTIMAL again. */
void transmission_end(Transmission* t, VkCommandBuffer cmd);

#endif
