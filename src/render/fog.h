#ifndef ENGINE_FOG_H
#define ENGINE_FOG_H

#include <stdbool.h>

#include "render/gpu_resources.h"
#include "render/pipeline.h"

/*
 * Volumetric fog: light scattered towards the camera by the air between it
 * and each surface, with the shadow maps deciding which parts of the air the
 * sun and the lights reach. Where something blocks the light, the air behind
 * it stays dark, which draws visible shafts ("god rays").
 *
 * Three steps, like SSAO's:
 *
 *   fog.comp           at half resolution (a quarter on the medium preset:
 *                      fog changes slowly across the picture, and the march
 *                      is the costliest step), marches each pixel's ray from the
 *                      camera to its surface (or to the march distance) in a
 *                      few dozen steps, adding up the light scattered at each
 *                      step and how much of what's behind still gets through
 *                      (the transmittance). Each pixel of a 4x4 tile starts
 *                      its steps at a different offset.
 *   fog_upsample.comp  averages each 4x4 tile (which removes that pattern,
 *                      as if every pixel had taken 16 times the steps) up to
 *                      full resolution, skipping texels across depth edges.
 *   fog_composite.frag at the end of the lighting pass, blends it over the
 *                      picture: colour * transmittance + scattered light.
 */
#define FOG_DEFAULT_STEPS 32 /* steps per ray, on the high quality preset */
#define FOG_DEFAULT_SCALE 2  /* the march runs at 1/2 of the render resolution, on the high preset */

typedef struct Fog {
    VkDescriptorSetLayout set_layout;           /* set 1 of both compute shaders */
    VkDescriptorSetLayout composite_set_layout; /* set 0 of the composite */
    VkDescriptorPool pool;
    VkDescriptorSet set, composite_set;
    /* [1] looks up the point and spot lights' shadow maps at every step;
     * [0] lets their light through everywhere: no shafts from them, but
     * one shadow lookup per step (the sun's) instead of one per light. */
    Pipeline march_pipeline[2];
    Pipeline upsample_pipeline;
    Pipeline composite_pipeline;
    /* Shared by the frames in flight. */
    GpuImage raw;      /* RGBA16F, 1/scale resolution: scattered light, transmittance */
    GpuImage distance; /* R32F, 1/scale resolution: each texel's view distance, for the upsample */
    GpuImage result;   /* RGBA16F, full resolution */
    uint32_t scale;    /* the march's resolution: 1/2 or 1/4 of the render resolution */
    GpuImage noise;    /* R8, 32^3, repeating: where the fog is thicker (see create_noise) */
    VkSampler noise_sampler; /* trilinear, repeat */
} Fog;

void fog_create(GpuContext* ctx, VkDescriptorSetLayout scene_set_layout, Fog* out);
void fog_destroy(GpuContext* ctx, Fog* fog);
/* The composite pipeline draws inside the lighting pass. */
void fog_create_pipelines(GpuContext* ctx, Fog* fog, VkRenderPass lighting_pass);
void fog_destroy_pipelines(GpuContext* ctx, Fog* fog);
/* (Re)creates the images for the render resolution `extent`, the march's at
 * 1/`scale` of it (2 or 4), and points the descriptors at them and at the
 * depth buffer. `sampler` must be a nearest-filtering, clamp-to-edge sampler. */
void fog_resize(GpuContext* ctx, Fog* fog, VkExtent2D extent, uint32_t scale, VkImageView depth_view,
                VkSampler sampler);
/* Marches and upsamples (expects the depth buffer readable by compute
 * shaders), leaving `result` ready for the composite. `light_shadows`: the
 * march looks up the point and spot lights' shadows (see march_pipeline). */
void fog_record(Fog* fog, VkCommandBuffer cmd, VkDescriptorSet scene_set, bool light_shadows);
/* Inside the lighting pass, after everything else: blends the fog over it. */
void fog_composite(Fog* fog, VkCommandBuffer cmd);

#endif
