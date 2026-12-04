#ifndef ENGINE_SHADOWS_H
#define ENGINE_SHADOWS_H

#include <stdbool.h>

#include "math/vmath.h"
#include "render/gpu_resources.h"
#include "render/pipeline.h"

struct Camera;
struct Renderer;

/*
 * Cascaded shadow maps for the sun. The view frustum, up to the shadow
 * distance, is cut into slices, nearest first; each slice gets its own
 * square shadow map (a layer of one depth array image), rendered with an
 * orthographic projection looking along the sun's direction. Near slices
 * are small, so close-up shadows get many texels; far ones cover more ground
 * at lower detail.
 */
#define SHADOW_CASCADE_COUNT 4 /* at most; must match the arrays in scene.glsl */
#define SHADOW_MAP_SIZE 2048   /* default, in texels per side */

typedef struct ShadowCascades {
    Mat4 light_view; /* rotation only: world -> light space (looking along -sun_direction) */
    Mat4 view_proj[SHADOW_CASCADE_COUNT];
    float split_far[SHADOW_CASCADE_COUNT];  /* view-space distance where each cascade ends */
    float texel_size[SHADOW_CASCADE_COUNT]; /* world-space size of one shadow map texel */
    /* For culling casters: each cascade's light-space box. */
    Vec2 box_min[SHADOW_CASCADE_COUNT];
    Vec2 box_max[SHADOW_CASCADE_COUNT];
    float far_z[SHADOW_CASCADE_COUNT]; /* light-space z of the farthest receiver */
} ShadowCascades;

typedef struct ShadowMap {
    /* Fewer, smaller cascades are cheaper: each is a depth pass over the
     * casters it sees, and on a phone every texel cleared and written is
     * memory traffic. See shadow_map_set_quality. */
    uint32_t cascades; /* in use, 1..SHADOW_CASCADE_COUNT */
    uint32_t size;     /* texels per side */
    VkFormat format;
    GpuImage image; /* SHADOW_CASCADE_COUNT layers (unused ones are never drawn or read); image.view covers them all */
    VkImageView layer_views[SHADOW_CASCADE_COUNT];
    VkRenderPass render_pass; /* depth only, cleared and kept */
    VkFramebuffer framebuffers[SHADOW_CASCADE_COUNT]; /* one per layer */
    VkSampler sampler; /* depth comparison sampler (sampler2DArrayShadow) */
    Pipeline opaque_pipeline; /* depth only, no fragment shader */
    Pipeline masked_pipeline; /* alpha-tested */
} ShadowMap;

void shadow_map_create(GpuContext* ctx, ShadowMap* out);
void shadow_map_destroy(GpuContext* ctx, ShadowMap* sm);
/* Changes how many cascades are drawn and their size. A new size makes a new
 * image: only call it while the GPU is idle, then point the descriptors that
 * sample the map at sm->image.view again. Returns whether the image changed. */
bool shadow_map_set_quality(GpuContext* ctx, ShadowMap* sm, uint32_t cascades, uint32_t size);
/* Pipelines use the mesh pipelines' descriptor set layouts (set 1 = material). */
void shadow_map_create_pipelines(GpuContext* ctx, ShadowMap* sm, const VkDescriptorSetLayout set_layouts[2]);
void shadow_map_destroy_pipelines(GpuContext* ctx, ShadowMap* sm);

/* Fits sm->cascades cascades to the camera's view up to `distance`. The
 * scene bounds (if any) make sure every caster between the sun and a cascade
 * is inside its depth range. Entries past the cascades in use repeat the
 * last one. */
void shadow_compute_cascades(const ShadowMap* sm, const struct Camera* camera, float aspect, Vec3 sun_direction,
                             float distance, bool has_scene_bounds, Vec3 scene_min, Vec3 scene_max,
                             ShadowCascades* out);

/* Records the shadow pass for everything queued this frame, leaving the
 * shadow map ready for sampling. With `draw_casters` false (no sun, or
 * shadows off) it only puts the map in the right layout. Must be called
 * outside dynamic rendering. */
void shadow_record(struct Renderer* r, VkCommandBuffer cmd, const ShadowCascades* cascades, bool draw_casters);

#endif
