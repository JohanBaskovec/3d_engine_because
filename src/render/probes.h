#ifndef ENGINE_PROBES_H
#define ENGINE_PROBES_H

#include <stdbool.h>

#include "math/vmath.h"
#include "render/gpu_resources.h"
#include "render/pipeline.h"

struct Renderer;

/*
 * Light probes: indirect light, baked on the GPU.
 *
 * The environment map lights every surface as if it stood in the open: the
 * floor under a roof gets as much skylight as the roof itself. SSAO darkens
 * creases a few centimetres deep, but it can't see that a whole arcade is
 * covered. And nothing lights the underside of things with the sunlight that
 * the sunny floor next to them bounces.
 *
 * A light probe records the light arriving at one point from every
 * direction. A grid of them fills a box around the scene. To bake one, the
 * scene is drawn six times from its position, once per face of a cube, into
 * small tiles: what it sees there is lit by the sun (with shadows) and by
 * the light the previous round of probes recorded, and where it sees nothing
 * it sees the sky. A compute shader then sums each probe's six tiles into four
 * numbers per colour channel (first-order spherical harmonics, "L1 SH"): an
 * average and a direction in which the light is stronger. That's enough to
 * work out the light a surface facing any direction receives there (its
 * irradiance), which is all diffuse lighting needs. It also keeps how far
 * the probe can see in each direction, so that shading can leave out the
 * probes a wall hides from it.
 *
 * Shading a surface then reads the eight probes around it and blends them
 * (see mesh.glsl's probe_irradiance), instead of reading the environment's
 * irradiance map. The environment's reflections are dimmed where the probes
 * see less light than the open sky.
 *
 * Baking takes a few frames (PROBE_BATCH_MAX probes at most per frame), and
 * is done twice: the second round sees the surfaces lit by the first, so the
 * light has bounced twice. The finished grid is only used once it's
 * complete, and the bake starts again when the sun, the environment or the
 * box change. Spot and point lights aren't baked: they move and switch, and
 * would need baking again each time.
 */
#define PROBE_FACE_SIZE 16      /* texels per side of a probe's cube face */
#define PROBE_BATCH_MAX 16      /* probes baked per frame, at most */
#define PROBE_GRID_MAX 16       /* probes along each axis, at most */
#define PROBE_COUNT_MAX 512     /* probes in the grid, at most */
#define PROBE_BOUNCES 2         /* rounds of baking */
#define PROBE_TEXELS 4          /* texels per probe in the grid image */
/* What each probe can see, below the irradiance texels of the grid image:
 * per probe, the distance to the nearest surface in each direction of an
 * octahedral map, PROBE_VIS_SIZE texels square plus a one-texel border
 * (see probe_grid.glsl, which repeats these). */
#define PROBE_VIS_SIZE 16
#define PROBE_VIS_BLOCK (PROBE_VIS_SIZE + 2)
#define PROBE_VIS_PER_ROW 16
#define PROBE_VIS_TOP (PROBE_GRID_MAX * PROBE_GRID_MAX)
#define PROBE_SHADOW_SIZE 2048  /* the bake's own sun shadow map */
#define PROBE_DEFAULT_BATCH 16  /* probes per frame on the high preset */
#define PROBE_ATLAS_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT
#define PROBE_GRID_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT
#define PROBE_GRID_IMAGES 3

/* Matches `ProbeFaces` in probe_faces.glsl (std140). One batch of probes
 * being baked: the cube faces each one is drawn into. */
typedef struct ProbeFacesData {
    Mat4 view_proj[PROBE_BATCH_MAX * 6]; /* per probe, per face (+X, -X, +Y, -Y, +Z, -Z) */
    Vec4 eye[PROBE_BATCH_MAX];           /* xyz: the probe's position; w: its index in the grid */
    /* Each face's camera axes (see mat4_look_at): right, up and forward. */
    Vec4 face_right[6];
    Vec4 face_up[6];
    Vec4 face_forward[6];
    Vec4 batch; /* x: probes in this batch */
} ProbeFacesData;

typedef struct LightProbes {
    /* The box and how it's cut up: probes sit at the centres of the cells. */
    bool has_volume;
    Vec3 volume_min, volume_max;
    uint32_t dims[3];
    uint32_t count;
    Vec3 origin; /* the first probe */
    Vec3 cell;   /* spacing */

    /* Baking: which round, which probe next, and what it's lit by (a change
     * starts over). `shown` is the grid image of the last finished bake (-1:
     * none). Each round writes into an image neither shown nor read. */
    uint32_t batch;        /* probes per frame, 0 = off */
    bool baking;
    uint32_t bounce;       /* 0..PROBE_BOUNCES-1 */
    uint32_t next_probe;
    int32_t shown;
    int32_t writing;       /* this round's image */
    int32_t reading;       /* the previous round's, -1 for the first */
    bool shadow_drawn;     /* the bake's shadow map is up to date */
    Mat4 shadow_view_proj;
    float shadow_texel;    /* world size of one of its texels */
    Vec4 lighting_key[3];  /* sun direction, sun colour, environment: what the bake was lit by */
    uint32_t environment_version;
    uint32_t bake_frames;

    GpuImage grids[PROBE_GRID_IMAGES]; /* irradiance, then visibility (see probes_create), GENERAL */
    bool grids_ready;                  /* moved to GENERAL */
    GpuImage atlas, atlas_depth;       /* 6 faces wide, PROBE_BATCH_MAX probes tall */
    VkRenderPass pass;
    VkFramebuffer framebuffer;
    GpuImage shadow;                   /* one-layer array, for sampler2DArrayShadow */
    VkImageView shadow_layer_view;     /* 2D, to draw into */
    VkImageView shadow_array_view;     /* 2D array of one layer, as the shaders sample shadow maps */
    VkFramebuffer shadow_framebuffer;

    /* Set 2 of the bake pipeline (the faces), and the compute's set 1 (the
     * atlas in, a grid image out), per frame in flight. */
    VkDescriptorSetLayout faces_layout;
    VkDescriptorSetLayout compute_layout;
    VkDescriptorPool pool;
    VkDescriptorSet faces_sets[2];
    VkDescriptorSet compute_sets[2];
    VkImageView compute_target[2]; /* the grid image each compute set writes */
    GpuBuffer faces_buffers[2];    /* persistently mapped ProbeFacesData */
    Pipeline bake_pipeline;        /* probe.vert + probe.frag, into the atlas */
    Pipeline sh_pipeline;          /* probe_sh.comp */
    VkSampler nearest_sampler;     /* the renderer's */
    bool restart;                  /* the box changed: start over */
} LightProbes;

/* The bake draws with its own render pass, so nothing here depends on the
 * swapchain. set_layouts: the mesh pipelines' scene (set 0) and material
 * (set 1) layouts. The shadow format and pass are the sun's (shadows.h). */
void probes_create(GpuContext* ctx, VkFormat depth_format, VkFormat shadow_format, VkRenderPass shadow_pass,
                   VkSampler nearest_sampler, const VkDescriptorSetLayout set_layouts[2], LightProbes* out);
void probes_destroy(GpuContext* ctx, LightProbes* p);
/* Moves the grid images to the layout they stay in; records nothing after
 * the first call. Every frame's set 0 points at one of them. */
void probes_prepare(LightProbes* p, VkCommandBuffer cmd);

/* The box to fill with probes; a new one starts a bake. */
void probes_set_volume(LightProbes* p, Vec3 min, Vec3 max);
void probes_clear_volume(LightProbes* p);

/* Whether the shading uses a finished grid. */
bool probes_in_use(const LightProbes* p);

/* Called by renderer_end_frame before recording. Starts a bake if the
 * lighting changed, and returns how many probes to bake this frame (0 =
 * none). `scene_min`/`scene_max` bound everything drawn (for the shadow).
 * With `hold` (what is drawn is still changing: textures compressed in the
 * background), nothing is baked, and a bake starts over once it is let go. */
uint32_t probes_begin_frame(LightProbes* p, Vec3 sun_direction, Vec3 sun_color, float environment_intensity,
                            uint32_t environment_version, bool has_bounds, Vec3 scene_min, Vec3 scene_max,
                            bool hold);
/* Records this frame's batch: the shadow map if needed, the cube faces and
 * the sums into the grid. `bake_set` is the bake's set 0 (see renderer.c). */
void probes_record(struct Renderer* r, LightProbes* p, VkCommandBuffer cmd, uint32_t frame,
                   VkDescriptorSet bake_set, uint32_t batch);
/* Called after the batch is recorded: moves on, and finishes the round or
 * the bake. */
void probes_end_frame(LightProbes* p, uint32_t batch);

#endif
