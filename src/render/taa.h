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
 * 2. Reprojection: things moved since the last frame (the camera, or the
 *    objects themselves), so this pixel's surface was somewhere else on the
 *    screen then. The prepass writes that motion per pixel, as a motion
 *    vector: each vertex goes through this frame's matrices and through
 *    last frame's (its model's world matrix then, and for a skinned mesh
 *    its posed position then), and the fragment shader stores the
 *    difference between the two places on the image. Where nothing was
 *    drawn (the sky), only the camera moves it: the pixel's direction goes
 *    through last frame's camera matrix.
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
 * Motion vectors need last frame's state of every draw: the renderer keeps
 * last frame's draws and finds each one again by its model and its order
 * among that model's draws (the demo's cubes are one model drawn many
 * times), and a skinned mesh's posed vertices of last frame are still in
 * the other frame in flight's buffer. Both positions are projected with
 * this frame's jitter, which cancels out of the difference.
 *
 * Upscaling: the history can be bigger than the picture rendered (with a
 * render scale below 1, it's the screen's size). Each output pixel then
 * works out this frame's colour from the samples around it, knowing where
 * the jitter put each one, weighted by how close it landed, and takes in
 * more of it where one landed close. Over the eight jitter phases, the
 * samples fill in the output's pixels between them: a picture rendered at
 * half the size gets most of the detail of a full one, where a plain
 * upscale only blurs. Everything after (auto exposure, bloom, tone mapping)
 * then runs at the output's size.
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
    GpuImage history[2];     /* RGBA16F: last frame's result, and this frame's (GENERAL), at the output size */
    GpuImage resolved;       /* RGBA16F: what post-processing reads, at the output size */
    uint32_t parity;         /* which history this frame writes */
    bool history_valid;      /* false until a frame has been resolved since the images were made */
    bool has_previous;
    Mat4 previous_view_proj; /* last frame's, without jitter */
    float jitter_x, jitter_y; /* this frame's jitter, in normalised device coordinates */
    uint32_t phase;          /* counts frames, for the jitter */
} Taa;

void taa_create(GpuContext* ctx, Taa* out);
void taa_destroy(GpuContext* ctx, Taa* taa);
/* (Re)creates the images at `output_extent` (the picture's, `extent`, or
 * bigger: then it upscales) and points the descriptors at them, at the HDR
 * target, at depth and at the motion vectors (all three of `extent`).
 * `nearest` and `linear` are clamp-to-edge samplers. */
void taa_resize(GpuContext* ctx, Taa* taa, VkExtent2D extent, VkExtent2D output_extent, VkImageView hdr_view,
                VkImageView depth_view, VkImageView velocity_view, VkSampler nearest, VkSampler linear);
void taa_destroy_targets(GpuContext* ctx, Taa* taa);

/* This frame's projection: `view_proj` shifted by a fraction of a pixel of
 * an image of `extent`. Moves the jitter on. */
Mat4 taa_jitter(Taa* taa, Mat4 view_proj, VkExtent2D extent);
/* Last frame's view_proj (this frame's `view_proj` if there was none),
 * shifted by this frame's jitter: what motion vectors measure from. */
Mat4 taa_previous_view_proj(const Taa* taa, Mat4 view_proj);
/* Resolves this frame into `resolved` and the history. Expects the HDR
 * target, depth and the motion vectors readable by compute shaders; leaves `resolved` in
 * SHADER_READ_ONLY_OPTIMAL for compute and fragment shaders. `view_proj` is
 * this frame's, without jitter. */
void taa_record(Taa* taa, VkCommandBuffer cmd, Mat4 view_proj);

#endif
