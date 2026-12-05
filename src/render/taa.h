#ifndef ENGINE_TAA_H
#define ENGINE_TAA_H

#include <stdbool.h>

#include "math/vmath.h"
#include "render/gpu_resources.h"
#include "render/pipeline.h"

/*
 * Temporal anti-aliasing (TAA): many samples per pixel, spread over frames.
 *
 * A pixel shows one sample of the scene, at its centre, so an edge crossing
 * it is either in or out: stairs, and thin things that flicker as they move.
 * More samples per pixel cost more shading every frame. TAA takes one per
 * frame, each at a different place inside the pixel, and keeps a running
 * average of them:
 *
 * 1. Jitter: the projection is shifted by a fraction of a pixel each frame
 *    (points 1..8 of the Halton sequence in bases 2 and 3, which cover the
 *    pixel evenly), so the same pixel samples the scene somewhere else.
 * 2. Reprojection: the camera moved since the last frame, so this pixel's
 *    surface was somewhere else on the screen then. The depth buffer gives
 *    its position; last frame's camera matrix (without its jitter) gives
 *    where it was. Only the camera's motion is known: something that moves
 *    by itself (an animation) is followed by step 3 alone.
 * 3. Clamping: the history there might show something else: what was behind
 *    an object that moved, or was off screen. Colours that can't belong to
 *    this pixel are pulled into the range its 3x3 neighbourhood has this
 *    frame (its mean, plus or minus about one standard deviation, in YCoCg,
 *    where that box fits colours better than in RGB). That stops ghosts, at
 *    the price of some of the smoothing.
 * 4. Blend: result = 90% history + 10% this frame, so about the last ten
 *    frames count. Very bright samples are tamed first (each weighted by
 *    1 / (1 + luma), Karis 2014): one sub-pixel highlight otherwise flickers
 *    the whole average.
 *
 * The history is read with a Catmull-Rom filter: bilinear filtering would
 * blur it a little more every frame. It runs on the HDR picture, before
 * auto exposure, bloom and tone mapping, which then read `resolved`; FXAA
 * is off with it. It's a compute shader (taa.comp) after the lighting pass.
 */
#define TAA_JITTER_PHASES 8

typedef struct Taa {
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool pool;
    VkDescriptorSet sets[2]; /* sets[i] writes history[i], reads the other */
    Pipeline pipeline;
    GpuImage history[2];     /* RGBA16F: last frame's result, and this frame's (GENERAL) */
    GpuImage resolved;       /* RGBA16F: what post-processing reads */
    uint32_t parity;         /* which history this frame writes */
    bool history_valid;      /* false until a frame has been resolved since the images were made */
    bool has_previous;
    Mat4 previous_view_proj; /* last frame's, without jitter */
    uint32_t phase;          /* counts frames, for the jitter */
} Taa;

void taa_create(GpuContext* ctx, Taa* out);
void taa_destroy(GpuContext* ctx, Taa* taa);
/* (Re)creates the images at the render resolution and points the
 * descriptors at them, at the HDR target and at depth. `nearest` and
 * `linear` are clamp-to-edge samplers. */
void taa_resize(GpuContext* ctx, Taa* taa, VkExtent2D extent, VkImageView hdr_view, VkImageView depth_view,
                VkSampler nearest, VkSampler linear);
void taa_destroy_targets(GpuContext* ctx, Taa* taa);

/* This frame's projection: `view_proj` shifted by a fraction of a pixel of
 * an image of `extent`. Moves the jitter on. */
Mat4 taa_jitter(Taa* taa, Mat4 view_proj, VkExtent2D extent);
/* Resolves this frame into `resolved` and the history. Expects the HDR
 * target and depth readable by compute shaders; leaves `resolved` in
 * SHADER_READ_ONLY_OPTIMAL for compute and fragment shaders. `view_proj` is
 * this frame's, without jitter. */
void taa_record(Taa* taa, VkCommandBuffer cmd, Mat4 view_proj);

#endif
