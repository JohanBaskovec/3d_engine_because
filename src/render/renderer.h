#ifndef ENGINE_RENDERER_H
#define ENGINE_RENDERER_H

#include "math/vmath.h"
#include "render/animation.h"
#include "render/environment.h"
#include "platform/window.h"
#include "render/gpu_context.h"
#include "render/light_clusters.h"
#include "render/model.h"
#include "render/overlay.h"
#include "render/pipeline.h"
#include "render/shadows.h"
#include "render/skinning.h"
#include "render/postfx.h"
#include "render/oit.h"
#include "render/particles.h"
#include "render/fog.h"
#include "render/probes.h"
#include "render/ssao.h"
#include "render/occlusion.h"
#include "render/ssr.h"
#include "render/swapchain.h"
#include "render/transmission.h"
#include "render/taa.h"
#include "render/texture.h"

/* How many frames the CPU may record ahead of the GPU. */
#define FRAMES_IN_FLIGHT 2

/* Matches `SceneData` in the shaders (std140: only mat4/vec4 members, so no padding surprises). */
typedef struct SceneData {
    Mat4 view;
    Mat4 proj;
    Mat4 view_proj;
    Vec4 camera_position; /* xyz; w unused */
    Vec4 sun_direction;   /* xyz, towards the sun */
    Vec4 sun_color;       /* rgb, premultiplied by intensity */
    Vec4 environment;     /* x: environment intensity, y: max LOD of the prefiltered map */
    Mat4 cascade_view_proj[SHADOW_CASCADE_COUNT]; /* world -> shadow map, per cascade */
    Vec4 cascade_splits;     /* view-space distance where each cascade ends */
    Vec4 cascade_texel_size; /* world-space size of a shadow map texel, per cascade */
    Vec4 shadow;             /* x: cascades in use (0 = off), y: 1 / map size, z: cascade blend band, w: tint cascades */
    Vec4 ao;                 /* x: radius, y: power, z: on */
    Vec4 light_info;         /* x: number of lights in the light buffer */
    Vec4 pre_rotation;       /* xy: cos, sin of the screen rotation drawn into the image (see swapchain.h) */
    Mat4 local_shadow_view_proj[LOCAL_SHADOW_LAYERS]; /* world -> each local shadow layer (see shadows.h) */
    Vec4 local_shadow;       /* x: 1 / layer size */
    Vec4 oit;                /* x: 1 / how far the scene reaches from the camera (OIT weights) */
    Vec4 fog;                /* x: density (per unit of distance), y: anisotropy, z: march distance, w: steps */
    Vec4 fog_shape;          /* x: height where the fog starts thinning, y: 1 / its falloff height (0 = even),
                                z: noise amount (0 = none), w: 1 / the noise texture's size in world units */
    Vec4 fog_wind;           /* xyz: how far the noise has drifted, in noise texture units */
    Vec4 probe_origin;       /* xyz: the first light probe; w: 1 = shade with the probes (see probes.h) */
    Vec4 probe_cell;         /* xyz: spacing between probes */
    Vec4 probe_dims;         /* xyz: probes along each axis; w: rows per z slice of the grid image */
    Vec4 clusters;           /* xy: 1 / render size; zw: view depth -> cluster slice (see light_clusters.h) */
} SceneData;

/* Per-draw push constants of the mesh shaders (mesh.vert, probe.vert). */
typedef struct MeshPushConstants {
    Mat4 model;
    /* Upper 3x3: transforms normals. Element [3][3] holds the sign of the
     * model matrix's determinant, which the shader needs to keep tangent
     * frames right-handed under mirroring transforms. */
    Mat4 normal_matrix;
} MeshPushConstants;

/* Push constants of mesh_velocity.vert, the prepass with TAA on (see
 * taa.h's motion vectors). The normal matrix makes way for last frame's
 * matrix; the shader builds it from `model` instead. */
typedef struct MeshVelocityPushConstants {
    Mat4 model;
    Mat4 previous; /* last frame's world matrix, then its view_proj with this frame's jitter */
} MeshVelocityPushConstants;

/* Matches `Light` in scene.glsl (std430). */
typedef struct GpuLight {
    Vec4 position_range;
    Vec4 direction_type;
    Vec4 color;
    Vec4 spot;
    Vec4 shadow; /* x: first local shadow layer (-1 = no shadow), y: texel size per unit of distance, z: 1 = six layers (a cube) */
} GpuLight;

#define MAX_LIGHTS 1024 /* per frame, after culling; scene.glsl's MAX_LIGHTS */
_Static_assert(MAX_LIGHTS == CLUSTER_MAX_LIGHTS, "the clusters must hold every light");
/* A frame's light buffer: MAX_LIGHTS GpuLights, then the light clusters
 * (CLUSTER_WORDS uints, see light_clusters.h), as scene.glsl's LightBuffer. */
#define LIGHT_BUFFER_SIZE (sizeof(GpuLight) * MAX_LIGHTS + sizeof(uint32_t) * CLUSTER_WORDS)

typedef struct Camera {
    Vec3 position;
    Vec3 target;
    Vec3 up;
    float fov_y_radians;
    float near_z;
    float far_z;
} Camera;

/* How the scene is lit. Light values are linear and can go above 1; the
 * shader tone-maps the result into displayable range. */
typedef struct Lighting {
    Vec3 sun_direction; /* towards the sun */
    Vec3 sun_color;
    float sun_intensity; /* 0 = no sun (e.g. the environment map already has one) */
    /* Light from the environment map (see renderer_load_environment):
     * diffuse light and reflections from every direction. */
    float environment_intensity;
    float exposure; /* overall brightness multiplier before tone mapping */
    /* Adapt the exposure to how bright the scene is, as eyes and cameras do;
     * `exposure` then brightens or darkens on top of that. */
    bool auto_exposure;
    /* How far from the camera the sun casts shadows; 0 = no shadows. Shorter
     * distances give sharper shadows. */
    float shadow_distance;
    /* Screen-space ambient occlusion darkens environment light in creases
     * and enclosed spaces. Radius in world units (0 = off); power > 1 makes
     * it stronger. */
    float ao_radius;
    float ao_power;
    /* Glow around bright areas: how much of the blurred image is mixed in
     * (0 = off). */
    float bloom_strength;
    /* Volumetric fog (see fog.h): the fraction of light the air scatters
     * per unit of distance (0 = off), how much of it carries on forwards
     * (anisotropy, -1..1; 0 = evenly every way), and how far from the camera
     * it reaches (0 = as far as the sun's shadows). */
    float fog_density;
    float fog_anisotropy;
    float fog_distance;
    /* Height fog: the density above fog_base thins by e every fog_falloff
     * (0 = the same everywhere). Noise: fog_noise (0..1) of it in patches
     * fog_noise_size across, drifted by fog_wind (world units, the total so
     * far: the app moves it with time). */
    float fog_base;
    float fog_falloff;
    float fog_noise;
    float fog_noise_size;
    Vec3 fog_wind;
} Lighting;

/* A renderer_draw_model call, recorded at the end of the frame. */
typedef struct QueuedDraw {
    const Model* model;
    const ModelPose* pose; /* NULL = rest pose, no skinning */
    Mat4 transform;
} QueuedDraw;

/* One primitive to draw this frame, resolved from the queue once and shared
 * by the shadow, prepass and lighting passes. */
typedef struct FrameDraw {
    const Primitive* primitive;
    const Material* material;
    Mat4 world;                  /* the vertices' space -> world */
    Vec3 local_min, local_max;   /* bounds in the vertices' space */
    Vec3 world_min, world_max;   /* bounds in world space */
    VkBuffer vertex_buffer;      /* the model's, or the posed vertices of a skinned primitive */
    VkBuffer index_buffer;
    int32_t vertex_offset;
    bool mirrored;               /* world has a negative determinant: triangle winding flips */
    bool deformed;               /* skinned or morphed: its vertices change every frame */
    /* With TAA, for motion vectors: the same draw last frame (see
     * match_previous_draws). Its world matrix, and its vertices: a skinned or
     * morphed primitive's posed ones of last frame, else the same as now. */
    Mat4 previous_world;
    VkBuffer previous_vertex_buffer;
    int32_t previous_vertex_offset;
} FrameDraw;

/* A skinning dispatch for this frame. */
typedef struct FrameSkinJob {
    SkinningJob job;
    VkDescriptorSet model_set;
} FrameSkinJob;

/* Parts of a frame the GPU's time is measured for (see renderer_take_gpu_times). */
typedef enum GpuTimer {
    GPU_TIMER_TEXTURES, /* compressing textures in the background (only while there are some) */
    GPU_TIMER_SHADOWS,  /* skinning and the shadow cascades */
    GPU_TIMER_PROBES,   /* baking light probes (only while they bake) */
    GPU_TIMER_PREPASS,  /* depth and normals */
    GPU_TIMER_SSAO,     /* ambient occlusion */
    GPU_TIMER_PARTICLES, /* moving and lighting the particles (drawing them is in oit, or lighting without OIT) */
    GPU_TIMER_FOG,      /* volumetric fog's march and upsample */
    GPU_TIMER_OIT,      /* transparency's accumulation: the blended primitives (only with OIT) */
    GPU_TIMER_OIT_PARTICLES, /* ...and then the particles, into the same targets (see record_oit_pass) */
    GPU_TIMER_LIGHTING, /* the lit scene and the sky, and transparency's composite (or, without OIT, all of it) */
    GPU_TIMER_SSR,      /* screen-space reflections (only with them on) */
    GPU_TIMER_TAA,      /* temporal anti-aliasing's resolve */
    GPU_TIMER_EXPOSURE, /* auto exposure: luminance histogram and adaptation */
    GPU_TIMER_BLOOM,
    GPU_TIMER_TONEMAP,
    GPU_TIMER_FINAL,    /* FXAA (or a copy) into the swapchain image, scaling up, and the overlay */
    GPU_TIMER_COUNT
} GpuTimer;

typedef struct FrameData {
    VkCommandPool command_pool;
    VkCommandBuffer cmd;
    VkSemaphore image_available;
    VkFence in_flight;
    GpuBuffer scene_buffer; /* persistently mapped uniform buffer */
    GpuBuffer light_buffer; /* persistently mapped, LIGHT_BUFFER_SIZE: the lights and their clusters */
    bool measured_exposure; /* its post-processing ran auto exposure */
    VkDescriptorSet scene_set;
    /* Set 0 for baking light probes: its own SceneData (the bake's shadow
     * map, no lights or SSAO), the bake's shadow map, and the previous
     * round's probes. */
    GpuBuffer probe_scene_buffer;
    VkDescriptorSet probe_set;
    VkImageView scene_grid_view, probe_grid_view; /* the probe grid image each set points at */
    /* GPU timestamps: one at the start, then one after each GpuTimer part. */
    VkQueryPool timestamps; /* VK_NULL_HANDLE if the GPU can't time graphics work */
    bool timestamps_written; /* its last submission wrote them */
    uint64_t texture_texels; /* what its background texture compression encoded */
} FrameData;

/* Variants of the mesh shader (its specialization constants: see
 * material.glsl and mesh.glsl). Each bit keeps a feature's code in the
 * shader; a draw uses the variant with only what it needs, so plain
 * materials in a frame without probes or light shadows run a much smaller
 * shader. */
#define MESH_VARIANT_EXTENSIONS 1u    /* the material extensions (Material.extensions) */
#define MESH_VARIANT_PROBES 2u        /* light probes are in use this frame */
#define MESH_VARIANT_LIGHT_SHADOWS 4u /* a point or spot light has a shadow this frame */
#define MESH_VARIANTS 8
#define MESH_VARIANT_ALL (MESH_VARIANTS - 1)

/* Samplers are cached per (wrap_u, wrap_v) pair. The first three
 * VkSamplerAddressMode values (repeat, mirrored repeat, clamp to edge) are 0..2. */
#define SAMPLER_WRAP_MODES 3

typedef struct Renderer {
    Window* window;
    GpuContext ctx;
    Swapchain swapchain;
    VkFormat pipelines_format; /* the swapchain format the pipelines were built for */

    FrameData frames[FRAMES_IN_FLIGHT];
    uint32_t frame_index;  /* which FrameData is being recorded */
    uint32_t image_index;  /* which swapchain image is being rendered to */
    bool frame_active;

    VkDescriptorSetLayout scene_set_layout;    /* set 0: per frame */
    VkDescriptorSetLayout material_set_layout; /* set 1: per material */
    VkDescriptorPool descriptor_pool;
    /* The mesh shader's variants, indexed by MESH_VARIANT_* bits: each is
     * made the first time a draw needs it (mesh_pipeline). */
    Pipeline opaque_pipeline[MESH_VARIANTS]; /* opaque and alpha-masked materials */
    Pipeline blend_pipeline[MESH_VARIANTS];  /* alpha-blended materials, sorted and blended in the lighting pass */
    Pipeline oit_pipeline[MESH_VARIANTS];    /* alpha-blended materials, into the OIT targets instead */
    uint32_t frame_mesh_variant;             /* this frame's MESH_VARIANT_PROBES and _LIGHT_SHADOWS */
    Pipeline transmission_pipeline; /* transmissive materials, over a copy of the picture (transmission.h) */
    Pipeline skybox_pipeline; /* environment behind everything */
    Pipeline prepass_pipeline; /* depth + normals of opaque surfaces */
    Pipeline prepass_extra_pipeline; /* the same plus motion vectors and reflectance, with TAA or SSR (made when first needed) */
    /* What those draw into (see render_pass.h). The passes are made with the
     * pipelines, the framebuffers with the screen-sized targets. */
    VkRenderPass prepass_pass;  /* normals and depth, both cleared */
    VkRenderPass lighting_pass; /* HDR colour, plus the prepass's depth (read-only) */
    VkRenderPass prepass_extra_pass; /* normals, motion vectors, reflectance and depth, all cleared (with TAA or SSR) */
    /* The same two, loading what the first draws of the frame left: occlusion
     * culling's second phase (see occlusion.h). Compatible with the
     * framebuffers above. */
    VkRenderPass prepass_load_pass, prepass_extra_load_pass;
    VkFramebuffer prepass_framebuffer;
    VkFramebuffer prepass_extra_framebuffer; /* only with TAA or SSR */
    VkFramebuffer lighting_framebuffer;

    /* Screen-sized render targets, recreated with the swapchain and when the
     * render scale changes. Their size is render_extent: the swapchain's
     * times render_scale. Drawing fewer pixels is the biggest saving on a
     * phone; the final pass scales the picture up to the screen. */
    float render_scale;       /* 1 = full resolution */
    VkExtent2D render_extent;
    VkExtent2D post_extent;   /* what post-processing runs at: the render size, or with TAA the screen's (it upscales) */
    VkFormat depth_format;
    GpuImage depth;
    GpuImage hdr_target;    /* lit scene in linear HDR, before tone mapping */
    GpuImage normal_target; /* view-space normals from the prepass, for SSAO */
    GpuImage velocity_target; /* motion vectors from the prepass, for TAA (with TAA or SSR: see prepass_extra) */
    GpuImage surface_target;  /* reflectance and roughness from the prepass, for SSR (likewise) */
    GpuImage environment_target; /* the environment's reflection the lighting pass adds, for SSR (likewise) */
    VkSampler nearest_sampler;
    VkSampler environment_sampler; /* trilinear, clamped, no anisotropy (see create_nearest_sampler) */
    Ssao ssao;
    Oit oit;       /* weighted blended order-independent transparency */
    Transmission transmission;
    Fog fog;       /* volumetric fog */
    Particles particles; /* what every particle system shares */
    float particle_density; /* fraction of each system's particles simulated and drawn (1 = all) */
    LightProbes probes; /* indirect light (set probes.batch to 0 to turn off) */
    uint32_t environment_version; /* counts environment changes: the probes bake again */
    Taa taa;       /* temporal anti-aliasing (see renderer_set_taa) */
    bool use_taa;
    Ssr ssr;       /* screen-space reflections (see renderer_set_ssr) */
    bool use_ssr;
    /* Occlusion culling (see occlusion.h): on unless --no-occlusion-culling.
     * It needs last frame's depth (depth_history: the depth buffer holds a
     * frame's depth, in DEPTH_STENCIL_READ_ONLY_OPTIMAL) and the camera it
     * was drawn with; frame_occlusion says whether this frame culls. */
    Occlusion occlusion;
    bool use_occlusion;
    bool depth_history;
    bool frame_occlusion;
    Mat4 occlusion_view_proj;          /* this frame's camera, without TAA's jitter */
    Mat4 occlusion_previous_view_proj; /* last frame's */
    OcclusionDraw* occlusion_draws;
    uint32_t occlusion_draw_capacity;
    double shader_check_time;         /* when renderer_watch_shaders last looked */
    uint32_t cache_saved_built;          /* ctx.pipelines_built when the pipeline cache was last saved */
    uint32_t frames_since_new_pipelines; /* see PIPELINE_CACHE_SAVE_FRAMES */
    /* Frames recorded so far, plus FRAMES_IN_FLIGHT: when one is recorded,
     * every frame up to frame_serial - FRAMES_IN_FLIGHT has finished (its
     * fence was waited for). Textures compressed in the background count on
     * it (texture_job_step). */
    uint64_t frame_serial;
    /* How many texels the background compression may encode in a frame,
     * worked out from what it took the GPU before (see read_timestamps),
     * and its measure of that, in milliseconds per texel (0: none yet). */
    uint64_t texture_budget;
    double texture_ms_per_texel;
    PostFx postfx; /* bloom, tone mapping, anti-aliasing: HDR target -> swapchain */

    VkSampler samplers[SAMPLER_WRAP_MODES][SAMPLER_WRAP_MODES];
    Texture white_texture;       /* bound for missing colour/data textures */
    Texture flat_normal_texture; /* bound for missing normal maps */

    GpuImage brdf_lut;       /* image-based lighting lookup table, environment independent */
    Environment environment; /* skybox and the lighting maps baked from it */
    ShadowMap shadows;       /* sun shadow cascades */
    bool show_cascades;      /* debug: tint each shadow cascade */
    bool show_ao;            /* debug: display the ambient occlusion buffer */
    bool fxaa;               /* smooth jagged edges (on by default) */
    bool use_oit;            /* blended materials by weighted blended OIT, else sorted (on by default) */
    uint32_t fog_steps;      /* steps of the fog's march (0 = no fog, whatever the lighting says) */
    uint32_t fog_scale;      /* the march's resolution divisor, 2 or 4 (see renderer_set_fog_scale) */
    bool fog_light_shadows;  /* the march looks up point and spot lights' shadows (on by default) */
    bool ssao_lean;          /* half of SSAO's samples (see ssao.h) */
    uint32_t bloom_scale;    /* the bloom chain starts at 1/bloom_scale of the render size, 2 or 4 */
    double last_frame_time;  /* window_time() at the last end_frame, 0 = none */

    /* Primitives drawn in the lighting pass last frame, and how many were
     * queued: the rest were outside the view. */
    uint32_t stats_drawn;
    uint32_t stats_total;
    uint32_t stats_occluded; /* of the drawn, those occlusion culling left out (a frame or two ago) */
    uint32_t stats_lights; /* lights that reached the GPU last frame (the rest were out of view) */
    float stats_exposure_stops; /* auto exposure correction a frame or two ago, + = brighter */
    /* GPU time per part, summed over the frames since renderer_take_gpu_times. */
    double gpu_time_sum[GPU_TIMER_COUNT]; /* milliseconds */
    uint32_t gpu_time_frames;
    double timestamp_period_ms; /* milliseconds per timestamp tick */
    uint64_t timestamp_mask;    /* the bits a timestamp actually has */

    Overlay overlay; /* text over the picture, drawn last */

    /* The frame being built: begin_frame stores the view, draw_model queues,
     * end_frame records everything (shadows need all casters up front). */
    Camera frame_camera;
    Lighting frame_lighting;
    Vec4 frustum[6]; /* camera frustum planes (inside: dot(xyz, p) + w >= 0) */
    QueuedDraw* queue;
    uint32_t queue_count;
    uint32_t queue_capacity;
    FrameDraw* draws;
    uint32_t draw_count, draw_capacity;
    FrameSkinJob* skin_jobs;
    uint32_t skin_job_count, skin_job_capacity;
    Light* lights; /* queued by renderer_draw_light and with models */
    uint32_t light_count, light_capacity;
    ClusterLight cluster_lights[MAX_LIGHTS]; /* the uploaded lights' reach, for the clusters */
    LightClusters clusters;
    ParticleSystem* particle_queue[PARTICLE_SYSTEMS_MAX]; /* queued by renderer_draw_particles */
    uint32_t particle_queue_count;
    /* Last frame's queue and draws, kept with TAA to find where each draw
     * was (match_previous_draws): the arrays are swapped with the current
     * ones at the end of a frame. previous_first[q] is the first draw of
     * queued draw q. */
    QueuedDraw* previous_queue;
    uint32_t previous_queue_count, previous_queue_capacity;
    uint32_t* previous_first;
    uint32_t previous_first_capacity;
    FrameDraw* previous_draws;
    uint32_t previous_draw_count, previous_draw_capacity;
    Mat4 velocity_previous_view_proj; /* last frame's view_proj, with this frame's jitter */
    struct SortedDraw* sorted; /* draw order within a pass */
    uint32_t sorted_capacity;
    Skinning skinning;
} Renderer;

void renderer_init(Renderer* r, Window* window, bool enable_validation);
/* Android: the platform is taking the window away (the app goes to the
 * background). Drops the swapchain and surface; renderer_begin_frame returns
 * false until renderer_attach_surface is called with the window back. */
void renderer_release_surface(Renderer* r);
void renderer_attach_surface(Renderer* r);
void renderer_shutdown(Renderer* r);
/* Desktop: shader hot reload. Called every frame, it looks at the SPIR-V
 * files twice a second and makes the pipelines whose files changed again
 * (see pipeline_reload_changed). */
void renderer_watch_shaders(Renderer* r);

float renderer_aspect_ratio(const Renderer* r);
/* Draws the scene at `scale` (0.25 to 1) times the screen's resolution in
 * each direction. Call between frames. */
void renderer_set_render_scale(Renderer* r, float scale);
/* Sun shadows: how many cascades (1..SHADOW_CASCADE_COUNT) and their size in
 * texels (default: all, SHADOW_MAP_SIZE). Waits for the GPU if it changes. */
void renderer_set_shadow_quality(Renderer* r, uint32_t cascades, uint32_t size);
/* Shadows for spot and point lights: each layer's size (0 = none). Waits for
 * the GPU when it changes. */
void renderer_set_light_shadow_size(Renderer* r, uint32_t size);
/* Temporal anti-aliasing (see taa.h), instead of FXAA. Waits for the GPU
 * when it changes (its images are only made while it's on). */
void renderer_set_taa(Renderer* r, bool on);
/* Screen-space reflections (see ssr.h). Waits for the GPU when it changes. */
void renderer_set_ssr(Renderer* r, bool on);
/* The fog's march at 1/`scale` of the render resolution (2, the default, or
 * 4). Waits for the GPU when it changes. */
void renderer_set_fog_scale(Renderer* r, uint32_t scale);
/* Where the bloom chain starts (2: half size, 4: a quarter); recreates the targets if it changes. */
void renderer_set_bloom_scale(Renderer* r, uint32_t scale);
VkSampler renderer_get_sampler(Renderer* r, VkSamplerAddressMode wrap_u, VkSamplerAddressMode wrap_v);
/* Forgets last frame's draws (kept for motion vectors): model_destroy calls
 * it, as they hold the model's buffers, and a model loaded next can get the
 * same address, which is what last frame's draws are matched by. */
void renderer_forget_previous_draws(Renderer* r);
/* Forgets the light shadow layers kept from earlier frames (see
 * shadow_record_local): model_destroy calls it, for the same reason. */
void renderer_forget_cached_shadows(Renderer* r);

/* Replace the environment (skybox + image-based lighting). The renderer
 * starts with a procedural sky; these swap in another. Not during a frame. */
void renderer_set_sky_environment(Renderer* r, Vec3 sun_direction);
bool renderer_load_environment(Renderer* r, const char* hdr_path);

/* Returns false if no frame can be drawn right now (e.g. minimised window);
 * in that case skip drawing and renderer_end_frame. */
bool renderer_begin_frame(Renderer* r, const Camera* camera, const Lighting* lighting);
/* Draws every primitive of the model, placed by `transform`. Draws are queued
 * and recorded by renderer_end_frame (opaque parts of every model first, then
 * blended ones), so the model must stay alive until then. */
void renderer_draw_model(Renderer* r, const Model* model, Mat4 transform);
/* Same, in a pose (see animation.h), which must also stay alive until
 * renderer_end_frame. Skinned primitives are deformed by it. */
void renderer_draw_model_posed(Renderer* r, const Model* model, const ModelPose* pose, Mat4 transform);
/* Adds a light (see light.h) to this frame. Models' own lights are added by
 * renderer_draw_model. Lights don't cast shadows; only the sun does. */
void renderer_draw_light(Renderer* r, const Light* light);
/* GPU particles (see particles.h). A system lives on the GPU: create it once,
 * then queue it each frame it should move and be seen (it stands still in
 * the frames it isn't queued). Its emitter may be changed between frames.
 * Destroying waits for the GPU. */
void renderer_create_particles(Renderer* r, const ParticleEmitter* emitter, ParticleSystem* out);
void renderer_destroy_particles(Renderer* r, ParticleSystem* system);
void renderer_draw_particles(Renderer* r, ParticleSystem* system);
void renderer_end_frame(Renderer* r);

/* Average GPU milliseconds per GpuTimer part since the last call. Returns
 * false (and leaves `ms` alone) if the GPU can't measure them or no frame
 * finished since. */
bool renderer_take_gpu_times(Renderer* r, float ms[GPU_TIMER_COUNT]);
const char* renderer_gpu_timer_name(GpuTimer timer);
/* Text drawn over the top left of the picture; NULL or "" for none. */
void renderer_set_overlay_text(Renderer* r, const char* text);
/* A menu drawn over the picture (copied; NULL or closed: none). */
void renderer_set_overlay_menu(Renderer* r, const Menu* menu);
/* Segments drawn over the picture, in pixels (copied; 0 for none). */
void renderer_set_overlay_lines(Renderer* r, const OverlayLine* lines, uint32_t count);

#endif
