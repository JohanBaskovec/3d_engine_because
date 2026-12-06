#ifndef ENGINE_GPU_CONTEXT_H
#define ENGINE_GPU_CONTEXT_H

#include <stdbool.h>
#include <vulkan/vulkan.h>

#include "platform/window.h"

/* Everything that lives for the whole program: instance, device, queues. */
typedef struct GpuContext {
    VkInstance instance;
    VkDebugUtilsMessengerEXT debug_messenger;
    VkSurfaceKHR surface;

    VkPhysicalDevice physical_device;
    VkPhysicalDeviceProperties properties;
    VkPhysicalDeviceMemoryProperties memory_properties;

    VkDevice device;
    uint32_t graphics_family;
    uint32_t present_family;
    VkQueue graphics_queue;
    VkQueue present_queue;

    /* Pool for short-lived command buffers (uploads, one-off transfers). */
    VkCommandPool immediate_pool;

    bool validation_enabled;
    float max_anisotropy; /* 0 if anisotropic filtering is unsupported */

    /* Pipelines (see pipeline.h): the cache every one is made through, the
     * file it's kept in ("" = none) and how big it was when last read or
     * written; every live pipeline's recipe, for hot reload; and how many
     * were made, in how long (seconds of CPU time spent compiling). */
    VkPipelineCache pipeline_cache;
    char pipeline_cache_path[WINDOW_PATH_MAX + 32];
    size_t pipeline_cache_saved_size;
    struct PipelineRecipe* pipelines;
    uint32_t pipelines_built;
    double pipeline_seconds;
    struct PipelineWorker* pipeline_worker; /* the thread making pipelines in the background (NULL until needed) */

    /* Material textures (see texture_compress.h): the compressed format family
     * in use (a TextureCompression; NONE keeps them RGBA8), the encoder
     * (NULL until needed), and what the textures made so far take, against
     * what they would as RGBA8. Also the time spent so far decoding their
     * images (PNG, JPEG) on the CPU, making them on the GPU (upload, mip
     * chain, compression), and of that the compute shader's encoding, for the
     * loader's log. */
    uint32_t texture_compression;
    bool texture_etc2;    /* ETC2 enabled too (with ASTC: for normal maps) */
    uint32_t astc_block;  /* ASTC's footprint for opaque textures: 4, 5, 6 or 8 (texels square) */
    bool astc_check;      /* also encode each texture to ASTC and log its PSNR (texture_astc_check) */
    struct TextureEncoder* texture_encoder;
    uint32_t texture_encoder_hash;      /* of its SPIR-V: the guard and the cache key on it */
    struct TextureCache* texture_cache; /* compressed textures on disk (texture_cache.h; NULL = none) */
    uint32_t texture_cache_hits;        /* textures it gave so far, for the loader's log */
    uint64_t texture_bytes, texture_bytes_rgba8;
    double texture_decode_seconds, texture_create_seconds, texture_encode_seconds;
    /* Compress a model's textures in the background, over the frames after
     * it loads (texture_create_for_use_later), and how that is going: jobs
     * not swapped in yet, those swapped in since the count was last 0, and
     * when it last left 0. */
    bool texture_background;
    uint32_t texture_jobs_pending, texture_jobs_finished;
    double texture_jobs_started;
    /* The marker file kept while compressed textures are unproven on this
     * device ("" = none), its contents, and how many more frames must finish
     * before it goes (0 = it isn't there). See texture_compression_guard_open. */
    char texture_guard_path[WINDOW_PATH_MAX + 32];
    char texture_guard_key[64];
    uint32_t texture_guard_frames;
} GpuContext;

void gpu_context_init(GpuContext* ctx, Window* window, bool enable_validation);
void gpu_context_shutdown(GpuContext* ctx);
/* On Android the window, and with it the surface, goes away while the app is
 * in the background and comes back as a new one. The device stays. */
void gpu_context_destroy_surface(GpuContext* ctx);
void gpu_context_create_surface(GpuContext* ctx, const Window* window);

/* Record and synchronously submit a one-off command buffer. */
VkCommandBuffer gpu_immediate_begin(GpuContext* ctx);
void gpu_immediate_submit(GpuContext* ctx, VkCommandBuffer cmd);

#endif
