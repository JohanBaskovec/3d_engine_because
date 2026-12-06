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

/*
 * Shadows for spot and point lights ("local" lights, as they light one area)
 * use a second depth array image of LOCAL_SHADOW_LAYERS square layers, which
 * the lights in view share each frame. A spot light takes one layer: a
 * perspective view from the light down its cone. A point light shines every
 * way, so it takes six, one per face of a cube around it (a "cube shadow
 * map", stored as six plain layers). Layers go to the lights that matter
 * most (brightest and closest to the camera) until they run out; the others
 * cast no shadows.
 *
 * A layer is kept from one frame to the next when nothing it would draw
 * changed: the same view from the light, and the same casters in it, at the
 * same places. Lamps that stand still over furniture that stands still cost
 * nothing after their first frame. See shadow_record_local.
 */
#define LOCAL_SHADOW_LAYERS 16       /* must match scene.glsl */
#define LOCAL_SHADOW_SIZE 1024       /* default, in texels per side */
#define LOCAL_SHADOW_POINT_FACES 6

/* This frame's local shadow layers: what each one sees. */
typedef struct LocalShadows {
    uint32_t layer_count; /* in use */
    Mat4 view_proj[LOCAL_SHADOW_LAYERS];
    Vec3 light_position[LOCAL_SHADOW_LAYERS];
    float range[LOCAL_SHADOW_LAYERS]; /* the light's reach: its far plane */
    /* Which lights got layers: light index (into the renderer's lights) and
     * first layer. */
    uint32_t light_count;
    uint32_t light_index[LOCAL_SHADOW_LAYERS];
    uint32_t first_layer[LOCAL_SHADOW_LAYERS];
    float texel_scale[LOCAL_SHADOW_LAYERS]; /* a texel's world size, per unit of distance from the light */
    bool cube[LOCAL_SHADOW_LAYERS];         /* six layers (a point light, or a very wide spot) */
} LocalShadows;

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
    /* The cascades' cache, as the local layers' below: cascade_ready once
     * every layer is in the layout the shaders read, and what each cascade
     * was last drawn with, valid while cascade_kept[c]. */
    bool cascade_ready;
    bool cascade_kept[SHADOW_CASCADE_COUNT];
    uint64_t cascade_signature[SHADOW_CASCADE_COUNT];
    uint32_t cascades_drawn; /* last frame (the rest in use were kept) */
    Pipeline opaque_pipeline; /* depth only, no fragment shader */
    Pipeline masked_pipeline; /* alpha-tested */

    /* Local light shadows: same format, so the render pass, the pipelines
     * and the sampler are shared. */
    uint32_t local_size; /* texels per side; 0 = off (a tiny image is kept for the descriptor) */
    GpuImage local_image;
    VkImageView local_layer_views[LOCAL_SHADOW_LAYERS];
    VkFramebuffer local_framebuffers[LOCAL_SHADOW_LAYERS];
    /* The cache: what each layer was last drawn with (a hash of its view and
     * casters), valid while local_kept[layer]; local_ready once the image
     * has been put in the layout the shaders read it in. */
    bool cache; /* both caches: on unless --no-shadow-cache */
    bool local_ready;
    bool local_kept[LOCAL_SHADOW_LAYERS];
    uint64_t local_signature[LOCAL_SHADOW_LAYERS];
    uint32_t local_drawn; /* layers drawn last frame (the rest in use were kept) */
} ShadowMap;

void shadow_map_create(GpuContext* ctx, ShadowMap* out);
void shadow_map_destroy(GpuContext* ctx, ShadowMap* sm);
/* Changes how many cascades are drawn and their size. A new size makes a new
 * image: only call it while the GPU is idle, then point the descriptors that
 * sample the map at sm->image.view again. Returns whether the image changed. */
bool shadow_map_set_quality(GpuContext* ctx, ShadowMap* sm, uint32_t cascades, uint32_t size);
/* The size of each local shadow layer (0 = no local shadows). As above: a
 * new image, so only while the GPU is idle, then rewrite the descriptor. */
bool shadow_map_set_local_size(GpuContext* ctx, ShadowMap* sm, uint32_t size);
/* Every cascade and local layer is drawn again next frame (a model went
 * away, the shaders or a texture changed). */
void shadow_map_forget(ShadowMap* sm);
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

/* Gives light number `light_index` the layers it is shadowed in: one for a
 * spot light, six for a point light, from `first_layer` on. `range` is how
 * far its light reaches. */
void shadow_local_layers(const ShadowMap* sm, LocalShadows* out, uint32_t light_index, uint32_t first_layer,
                         bool point, Vec3 position, Vec3 direction, float outer_cone, float range);

/* Records the shadow pass for everything queued this frame, leaving the
 * shadow map ready for sampling. With `draw_casters` false (no sun, or
 * shadows off) it only puts the map in the right layout. Must be called
 * outside dynamic rendering. */
void shadow_record(struct Renderer* r, VkCommandBuffer cmd, const ShadowCascades* cascades, bool draw_casters);
/* The same for the local lights' layers. */
void shadow_record_local(struct Renderer* r, VkCommandBuffer cmd, const LocalShadows* local);
/* Draws every caster queued this frame into a one-layer depth image of the
 * same format (`framebuffer`, made with sm->render_pass), seen through
 * `view_proj`, and leaves it ready for sampling. The light probes' bake
 * uses it for a shadow map over the whole scene. */
void shadow_record_view(struct Renderer* r, VkCommandBuffer cmd, VkImage image, VkFramebuffer framebuffer,
                        uint32_t size, Mat4 view_proj);

#endif
