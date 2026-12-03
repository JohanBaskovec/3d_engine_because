#ifndef ENGINE_RENDERER_H
#define ENGINE_RENDERER_H

#include "math/vmath.h"
#include "platform/window.h"
#include "render/gpu_context.h"
#include "render/model.h"
#include "render/pipeline.h"
#include "render/swapchain.h"
#include "render/texture.h"

/* How many frames the CPU may record ahead of the GPU. */
#define FRAMES_IN_FLIGHT 2

/* Matches `SceneData` in the shaders (std140: only mat4/vec4 members, so no padding surprises). */
typedef struct SceneData {
    Mat4 view;
    Mat4 proj;
    Mat4 view_proj;
    Vec4 camera_position; /* xyz; w = exposure */
    Vec4 sun_direction;   /* xyz, towards the sun */
    Vec4 sun_color;       /* rgb, premultiplied by intensity */
    Vec4 sky_color;       /* rgb, premultiplied by ambient intensity */
    Vec4 ground_color;    /* rgb, premultiplied by ambient intensity */
} SceneData;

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
    float sun_intensity;
    /* Ambient light from all around: surfaces facing up see the sky colour,
     * surfaces facing down see the ground colour. A stand-in for proper
     * image-based lighting; it also gives metals something to reflect. */
    Vec3 sky_color;
    Vec3 ground_color;
    float ambient_intensity;
    float exposure; /* overall brightness multiplier before tone mapping */
} Lighting;

typedef struct FrameData {
    VkCommandPool command_pool;
    VkCommandBuffer cmd;
    VkSemaphore image_available;
    VkFence in_flight;
    GpuBuffer scene_buffer; /* persistently mapped uniform buffer */
    VkDescriptorSet scene_set;
} FrameData;

/* Samplers are cached per (wrap_u, wrap_v) pair. The first three
 * VkSamplerAddressMode values (repeat, mirrored repeat, clamp to edge) are 0..2. */
#define SAMPLER_WRAP_MODES 3

typedef struct Renderer {
    Window* window;
    GpuContext ctx;
    Swapchain swapchain;

    FrameData frames[FRAMES_IN_FLIGHT];
    uint32_t frame_index;  /* which FrameData is being recorded */
    uint32_t image_index;  /* which swapchain image is being rendered to */
    bool frame_active;

    VkDescriptorSetLayout scene_set_layout;    /* set 0: per frame */
    VkDescriptorSetLayout material_set_layout; /* set 1: per material */
    VkDescriptorPool descriptor_pool;
    Pipeline opaque_pipeline; /* opaque and alpha-masked materials */
    Pipeline blend_pipeline;  /* alpha-blended materials */

    VkSampler samplers[SAMPLER_WRAP_MODES][SAMPLER_WRAP_MODES];
    Texture white_texture;       /* bound for missing colour/data textures */
    Texture flat_normal_texture; /* bound for missing normal maps */
} Renderer;

void renderer_init(Renderer* r, Window* window, bool enable_validation);
void renderer_shutdown(Renderer* r);

float renderer_aspect_ratio(const Renderer* r);
VkSampler renderer_get_sampler(Renderer* r, VkSamplerAddressMode wrap_u, VkSamplerAddressMode wrap_v);

/* Returns false if no frame can be drawn right now (e.g. minimised window);
 * in that case skip drawing and renderer_end_frame. */
bool renderer_begin_frame(Renderer* r, const Camera* camera, const Lighting* lighting);
/* Draws every primitive of the model, placed by `transform`. Opaque parts are
 * drawn first, then blended ones. */
void renderer_draw_model(Renderer* r, const Model* model, Mat4 transform);
void renderer_end_frame(Renderer* r);

#endif
