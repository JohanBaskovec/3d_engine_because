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
 *   fog.comp           at half resolution, marches each pixel's ray from the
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

typedef struct Fog {
    VkDescriptorSetLayout set_layout;           /* set 1 of both compute shaders */
    VkDescriptorSetLayout composite_set_layout; /* set 0 of the composite */
    VkDescriptorPool pool;
    VkDescriptorSet set, composite_set;
    Pipeline march_pipeline, upsample_pipeline;
    Pipeline composite_pipeline;
    /* Shared by the frames in flight. */
    GpuImage raw;      /* RGBA16F, half resolution: scattered light, transmittance */
    GpuImage distance; /* R32F, half resolution: each texel's view distance, for the upsample */
    GpuImage result;   /* RGBA16F, full resolution */
} Fog;

void fog_create(GpuContext* ctx, VkDescriptorSetLayout scene_set_layout, Fog* out);
void fog_destroy(GpuContext* ctx, Fog* fog);
/* The composite pipeline draws inside the lighting pass. */
void fog_create_pipelines(GpuContext* ctx, Fog* fog, VkRenderPass lighting_pass);
void fog_destroy_pipelines(GpuContext* ctx, Fog* fog);
/* (Re)creates the images at the render resolution and points the
 * descriptors at them and at the depth buffer. `sampler` must be a
 * nearest-filtering, clamp-to-edge sampler. */
void fog_resize(GpuContext* ctx, Fog* fog, VkExtent2D extent, VkImageView depth_view, VkSampler sampler);
/* Marches and upsamples (expects the depth buffer readable by compute
 * shaders), leaving `result` ready for the composite. */
void fog_record(Fog* fog, VkCommandBuffer cmd, VkDescriptorSet scene_set);
/* Inside the lighting pass, after everything else: blends the fog over it. */
void fog_composite(Fog* fog, VkCommandBuffer cmd);

#endif
