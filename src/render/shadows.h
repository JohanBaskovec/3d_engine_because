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
#define SHADOW_CASCADE_COUNT 4 /* must match the arrays in scene.glsl */
#define SHADOW_MAP_SIZE 2048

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
    VkFormat format;
    GpuImage image; /* SHADOW_CASCADE_COUNT layers; image.view covers them all */
    VkImageView layer_views[SHADOW_CASCADE_COUNT];
    VkSampler sampler; /* depth comparison sampler (sampler2DArrayShadow) */
    Pipeline opaque_pipeline; /* depth only, no fragment shader */
    Pipeline masked_pipeline; /* alpha-tested */
} ShadowMap;

void shadow_map_create(GpuContext* ctx, ShadowMap* out);
void shadow_map_destroy(GpuContext* ctx, ShadowMap* sm);
/* Pipelines use the mesh pipelines' descriptor set layouts (set 1 = material). */
void shadow_map_create_pipelines(GpuContext* ctx, ShadowMap* sm, const VkDescriptorSetLayout set_layouts[2]);
void shadow_map_destroy_pipelines(GpuContext* ctx, ShadowMap* sm);

/* Fits the cascades to the camera's view up to `distance`. The scene bounds
 * (if any) make sure every caster between the sun and a cascade is inside
 * its depth range. */
void shadow_compute_cascades(const struct Camera* camera, float aspect, Vec3 sun_direction, float distance,
                             bool has_scene_bounds, Vec3 scene_min, Vec3 scene_max, ShadowCascades* out);

/* Records the shadow pass for everything queued this frame, leaving the
 * shadow map ready for sampling. With `draw_casters` false (no sun, or
 * shadows off) it only puts the map in the right layout. Must be called
 * outside dynamic rendering. */
void shadow_record(struct Renderer* r, VkCommandBuffer cmd, const ShadowCascades* cascades, bool draw_casters);

/* World-space bounding box of a local box under `m`. */
void aabb_transform(Mat4 m, Vec3 local_min, Vec3 local_max, Vec3* out_min, Vec3* out_max);

#endif
