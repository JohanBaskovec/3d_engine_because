#include "render/renderer.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "core/array.h"
#include "core/log.h"
#include "render/render_pass.h"
#include "render/texture_compress.h"
#include "render/texture_cache.h"

_Static_assert(SKINNING_FRAMES == FRAMES_IN_FLIGHT, "skinning keeps buffers per frame in flight");
_Static_assert(POSTFX_FRAMES == FRAMES_IN_FLIGHT, "post-processing keeps readbacks per frame in flight");
_Static_assert(OVERLAY_FRAMES == FRAMES_IN_FLIGHT, "the overlay keeps a vertex buffer per frame in flight");

_Static_assert(ARRAY_COUNT(((LightProbes*)0)->faces_sets) == FRAMES_IN_FLIGHT,
               "light probes keep a batch per frame in flight");

static VkImageAspectFlags depth_aspect(VkFormat format) {
    bool has_stencil = format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT;
    return VK_IMAGE_ASPECT_DEPTH_BIT | (has_stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
}

/* ---------------------------------------------------------------------------
 * Setup
 * ------------------------------------------------------------------------- */

/* GPU timing. vkCmdWriteTimestamp records the GPU's clock once all the work
 * before it reaches a pipeline stage; the difference between two is how long
 * the commands between them took. The counter ticks every timestampPeriod
 * nanoseconds and only has timestampValidBits bits, so it wraps around.
 *
 * On a phone's tiling GPU the passes overlap and the driver may reorder work
 * between them, so the split between parts is approximate; the total is
 * right. */
#define TIMESTAMP_COUNT (GPU_TIMER_COUNT + 1)

static void init_timestamps(Renderer* r) {
    GpuContext* ctx = &r->ctx;
    uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(ctx->physical_device, &count, NULL);
    VkQueueFamilyProperties* families = calloc(count, sizeof(*families));
    if (!families) FATAL("Out of memory");
    vkGetPhysicalDeviceQueueFamilyProperties(ctx->physical_device, &count, families);
    uint32_t bits = ctx->graphics_family < count ? families[ctx->graphics_family].timestampValidBits : 0;
    free(families);
    if (bits == 0 || ctx->properties.limits.timestampPeriod <= 0.0f) {
        LOG_INFO("GPU timing: not supported");
        return;
    }
    r->timestamp_mask = bits >= 64 ? ~0ull : (1ull << bits) - 1;
    r->timestamp_period_ms = (double)ctx->properties.limits.timestampPeriod * 1e-6;
    VkQueryPoolCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_TIMESTAMP,
        .queryCount = TIMESTAMP_COUNT,
    };
    for (uint32_t i = 0; i < FRAMES_IN_FLIGHT; ++i) {
        VK_CHECK(vkCreateQueryPool(ctx->device, &info, NULL, &r->frames[i].timestamps));
    }
}

/* How much background texture compression a frame takes (see
 * texture_job_step). Encoding is slow on a phone (the Adreno 618 takes
 * about a tenth of a second for a million texels), fast on a desktop GPU,
 * and its cost depends on the format: rather than guess, it is timed. A
 * frame that encoded some gives the cost of a texel (averaged over the
 * frames), and the next frames get as many as fit in a quarter of what the
 * rest of the frame takes, but at least 2 ms: the frame rate drops by a
 * fifth at most while textures are compressed. */
#define TEXTURE_BUDGET_FIRST (1u << 16) /* before anything is measured, or without timestamps: small */
#define TEXTURE_BUDGET_MIN (1u << 14)
#define TEXTURE_BUDGET_MAX (1u << 24)
static void update_texture_budget(Renderer* r, uint64_t texels, double texture_ms, double frame_ms) {
    if (texels < 4096) return; /* too few to time */
    double rate = texture_ms / (double)texels;
    r->texture_ms_per_texel = r->texture_ms_per_texel > 0.0 ? 0.7 * r->texture_ms_per_texel + 0.3 * rate : rate;
    double target = fmax(2.0, 0.25 * frame_ms);
    double budget = r->texture_ms_per_texel > 0.0 ? target / r->texture_ms_per_texel : TEXTURE_BUDGET_MAX;
    r->texture_budget = budget < TEXTURE_BUDGET_MIN   ? TEXTURE_BUDGET_MIN
                        : budget > TEXTURE_BUDGET_MAX ? TEXTURE_BUDGET_MAX
                                                      : (uint64_t)budget;
}

/* After the frame's fence: adds the times its last submission measured. */
static void read_timestamps(Renderer* r, FrameData* f) {
    if (!f->timestamps_written) return;
    f->timestamps_written = false;
    uint64_t ticks[TIMESTAMP_COUNT];
    /* No WAIT flag: the fence says they're done. Anything else (VK_NOT_READY)
     * just skips a frame. */
    VkResult result = vkGetQueryPoolResults(r->ctx.device, f->timestamps, 0, TIMESTAMP_COUNT, sizeof(ticks), ticks,
                                            sizeof(ticks[0]), VK_QUERY_RESULT_64_BIT);
    if (result != VK_SUCCESS) return;
    double ms[GPU_TIMER_COUNT], frame_ms = 0.0;
    for (uint32_t i = 0; i < GPU_TIMER_COUNT; ++i) {
        /* Masking the difference handles a counter that wrapped around. */
        uint64_t elapsed = (ticks[i + 1] - ticks[i]) & r->timestamp_mask;
        ms[i] = (double)elapsed * r->timestamp_period_ms;
        r->gpu_time_sum[i] += ms[i];
        if (i != GPU_TIMER_TEXTURES) frame_ms += ms[i];
    }
    ++r->gpu_time_frames;
    update_texture_budget(r, f->texture_texels, ms[GPU_TIMER_TEXTURES], frame_ms);
}

/* Marks the end of `timer`'s part (or, for -1, the start of the frame). */
static void write_timestamp(Renderer* r, FrameData* f, int timer) {
    if (!f->timestamps) return;
    if (timer < 0) {
        /* Queries must be reset before they're written again (in Vulkan 1.1,
         * on the GPU and outside a render pass). */
        vkCmdResetQueryPool(f->cmd, f->timestamps, 0, TIMESTAMP_COUNT);
        vkCmdWriteTimestamp(f->cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, f->timestamps, 0);
        return;
    }
    /* BOTTOM_OF_PIPE: once everything recorded so far has finished. */
    vkCmdWriteTimestamp(f->cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, f->timestamps, (uint32_t)timer + 1);
    if (timer == GPU_TIMER_COUNT - 1) f->timestamps_written = true;
}

bool renderer_take_gpu_times(Renderer* r, float ms[GPU_TIMER_COUNT]) {
    if (r->gpu_time_frames == 0) return false;
    for (uint32_t i = 0; i < GPU_TIMER_COUNT; ++i) {
        ms[i] = (float)(r->gpu_time_sum[i] / r->gpu_time_frames);
        r->gpu_time_sum[i] = 0.0;
    }
    r->gpu_time_frames = 0;
    return true;
}

const char* renderer_gpu_timer_name(GpuTimer timer) {
    static const char* const names[GPU_TIMER_COUNT] = {
        "textures", "shadows",  "probes", "prepass", "ssao",     "particles", "fog",     "oit",
        "oit particles", "lighting", "ssr", "taa", "exposure", "bloom", "tonemap", "fxaa"};
    return (uint32_t)timer < GPU_TIMER_COUNT ? names[timer] : "?";
}

void renderer_set_overlay_text(Renderer* r, const char* text) { overlay_set_text(&r->overlay, text); }
void renderer_set_overlay_menu(Renderer* r, const Menu* menu) { overlay_set_menu(&r->overlay, menu); }
void renderer_set_overlay_lines(Renderer* r, const OverlayLine* lines, uint32_t count) {
    overlay_set_lines(&r->overlay, lines, count);
}

/* postfx_record's steps, timed as they're recorded. */
static void postfx_step_done(void* user, PostFxStep step) {
    Renderer* r = user;
    static const GpuTimer timers[] = {[POSTFX_STEP_EXPOSURE] = GPU_TIMER_EXPOSURE,
                                      [POSTFX_STEP_BLOOM] = GPU_TIMER_BLOOM,
                                      [POSTFX_STEP_TONEMAP] = GPU_TIMER_TONEMAP};
    write_timestamp(r, &r->frames[r->frame_index], (int)timers[step]);
}

static void create_frames(Renderer* r) {
    GpuContext* ctx = &r->ctx;
    init_timestamps(r);
    VkCommandPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = ctx->graphics_family,
    };
    VkSemaphoreCreateInfo sem_info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    /* Created signalled so the first wait in begin_frame doesn't block forever. */
    VkFenceCreateInfo fence_info = {
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .flags = VK_FENCE_CREATE_SIGNALED_BIT,
    };

    for (uint32_t i = 0; i < FRAMES_IN_FLIGHT; ++i) {
        FrameData* f = &r->frames[i];
        VK_CHECK(vkCreateCommandPool(ctx->device, &pool_info, NULL, &f->command_pool));
        VkCommandBufferAllocateInfo alloc = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = f->command_pool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        VK_CHECK(vkAllocateCommandBuffers(ctx->device, &alloc, &f->cmd));
        VK_CHECK(vkCreateSemaphore(ctx->device, &sem_info, NULL, &f->image_available));
        VK_CHECK(vkCreateFence(ctx->device, &fence_info, NULL, &f->in_flight));

        gpu_buffer_create(ctx, sizeof(SceneData), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          &f->scene_buffer);
        gpu_buffer_create(ctx, LIGHT_BUFFER_SIZE, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          &f->light_buffer);
        gpu_buffer_create(ctx, sizeof(SceneData), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          &f->probe_scene_buffer);
    }
}

#define SCENE_ENVIRONMENT_BINDINGS 4 /* bindings 1..4 */
#define SCENE_SHADOW_BINDING 5
#define SCENE_AO_BINDING 6
#define SCENE_LIGHT_BINDING 7
#define SCENE_LOCAL_SHADOW_BINDING 8
#define SCENE_PROBE_BINDING 9
#define SCENE_TRANSMISSION_BINDING 10
#define SCENE_BINDING_COUNT 11
/* Every binding but the scene data and the lights is an image. With the
 * material's, that's what a mesh's fragment shader sees: no more than some
 * phones allow (see MATERIAL_SAMPLER_BUDGET in model.h). */
#define SCENE_SAMPLER_COUNT (SCENE_BINDING_COUNT - 2)
_Static_assert(SCENE_SAMPLER_COUNT + MATERIAL_TEXTURE_COUNT <= MATERIAL_SAMPLER_BUDGET,
               "too many samplers for some phones' fragment shaders");
#define HDR_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT
#define NORMAL_FORMAT VK_FORMAT_A2B10G10R10_UNORM_PACK32
/* Motion vectors: a fraction of the image per frame, small numbers that
 * half floats keep fine (to about 1/2000 of a pixel at 1920 wide). A colour
 * attachment format every device supports. */
#define VELOCITY_FORMAT VK_FORMAT_R16G16_SFLOAT
/* Reflectance and roughness, for SSR: half floats, as a dielectric's few
 * percent of reflectance would lose too much in 8 bits. The environment's
 * reflection is a colour in HDR: half floats too. */
#define SURFACE_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT
#define ENVIRONMENT_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT

/* The prepass writes motion vectors and reflectance too (prepass_extra.frag)
 * when TAA or SSR needs them. Both together: one pipeline more, not three. */
static bool prepass_extra(const Renderer* r) { return r->use_taa || r->use_ssr; }

#define SHADER_CHECK_INTERVAL 0.5      /* seconds between hot reload's looks at the shader files */
#define PIPELINE_CACHE_SAVE_FRAMES 60 /* frames after new pipelines before the cache is saved */

#define CASCADE_BLEND_BAND 0.1f /* fraction of each cascade that fades into the next */

/* Points one image binding of every frame's set 0 at `view`: its scene set
 * and, with `bake_too`, its light probe bake set. Only while those frames
 * aren't in flight. */
static void write_scene_image(Renderer* r, uint32_t binding, VkSampler sampler, VkImageView view, VkImageLayout layout,
                              bool bake_too) {
    VkDescriptorImageInfo info = {.sampler = sampler, .imageView = view, .imageLayout = layout};
    for (uint32_t f = 0; f < FRAMES_IN_FLIGHT; ++f) {
        for (uint32_t bake = 0; bake <= (bake_too ? 1u : 0u); ++bake) {
            VkWriteDescriptorSet write = {
                .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                .dstSet = bake ? r->frames[f].probe_set : r->frames[f].scene_set,
                .dstBinding = binding,
                .descriptorCount = 1,
                .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                .pImageInfo = &info,
            };
            vkUpdateDescriptorSets(r->ctx.device, 1, &write, 0, NULL);
        }
    }
}

/* Points every frame's set 0 at the current environment maps. Only call
 * while no frame is in flight. */
static void write_environment_descriptors(Renderer* r) {
    const GpuImage* images[SCENE_ENVIRONMENT_BINDINGS] = {
        &r->environment.irradiance,
        &r->environment.prefiltered,
        &r->brdf_lut,
        &r->environment.skybox,
    };
    /* One write per binding. Vulkan lets a single write with descriptorCount 4
     * spill over into bindings 2, 3 and 4 ("consecutive binding updates"),
     * but on one phone (Adreno 618) only the first map was found: the sky,
     * the reflections and the BRDF table read black while the diffuse sky
     * light worked, though a compute shader read all four maps back fine.
     * Spelling each binding out is just as cheap, and leaves a driver
     * nothing to get wrong. */
    for (uint32_t i = 0; i < SCENE_ENVIRONMENT_BINDINGS; ++i) {
        /* Baked maps stay in GENERAL (see environment.c). */
        write_scene_image(r, 1 + i, r->environment_sampler, images[i]->view, VK_IMAGE_LAYOUT_GENERAL, true);
    }
}

static void create_descriptors(Renderer* r) {
    GpuContext* ctx = &r->ctx;

    /* Set 1: one per material. Bindings 0..4 = the material's textures (see
     * MaterialTextureSlot), binding 5 = MaterialData. */
    VkDescriptorSetLayoutBinding material_bindings[MATERIAL_TEXTURE_COUNT + 1];
    for (uint32_t i = 0; i <= MATERIAL_TEXTURE_COUNT; ++i) {
        material_bindings[i] = (VkDescriptorSetLayoutBinding){
            .binding = i,
            .descriptorType = i < MATERIAL_TEXTURE_COUNT ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                                         : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
        };
    }
    VkDescriptorSetLayoutCreateInfo material_layout_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = MATERIAL_TEXTURE_COUNT + 1,
        .pBindings = material_bindings,
    };
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &material_layout_info, NULL, &r->material_set_layout));

    /* Set 0: per-frame scene data (binding 0), the environment maps
     * (bindings 1..4), the sun's shadow map (binding 5), the ambient
     * occlusion (binding 6), the lights (binding 7) and their shadow maps
     * (binding 8), and the light probes (binding 9); see scene.glsl. The
     * SSAO and fog compute shaders use it too. */
    VkDescriptorSetLayoutBinding bindings[SCENE_BINDING_COUNT];
    for (uint32_t i = 0; i < SCENE_BINDING_COUNT; ++i) {
        bindings[i] = (VkDescriptorSetLayoutBinding){
            .binding = i,
            .descriptorType = i == 0                     ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                              : i == SCENE_LIGHT_BINDING ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                                                         : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT,
        };
    }
    VkDescriptorSetLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = SCENE_BINDING_COUNT,
        .pBindings = bindings,
    };
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &layout_info, NULL, &r->scene_set_layout));

    /* Two sets per frame in flight (the scene set and the probe bake set),
     * each with one uniform buffer, one storage buffer and the rest images. */
    const uint32_t sets = 2 * FRAMES_IN_FLIGHT;
    VkDescriptorPoolSize pool_sizes[3] = {
        {.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = sets},
        {.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = sets * SCENE_SAMPLER_COUNT},
        {.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = sets},
    };
    VkDescriptorPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = sets,
        .poolSizeCount = (uint32_t)ARRAY_COUNT(pool_sizes),
        .pPoolSizes = pool_sizes,
    };
    VK_CHECK(vkCreateDescriptorPool(ctx->device, &pool_info, NULL, &r->descriptor_pool));

    for (uint32_t i = 0; i < FRAMES_IN_FLIGHT; ++i) {
        FrameData* f = &r->frames[i];
        VkDescriptorSetAllocateInfo alloc = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = r->descriptor_pool,
            .descriptorSetCount = 1,
            .pSetLayouts = &r->scene_set_layout,
        };
        VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, &f->scene_set));
        VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, &f->probe_set));

        VkDescriptorBufferInfo buffer_info = {
            .buffer = f->scene_buffer.handle,
            .offset = 0,
            .range = sizeof(SceneData),
        };
        VkDescriptorImageInfo shadow_info = {
            .sampler = r->shadows.sampler,
            .imageView = r->shadows.image.view,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };
        VkDescriptorBufferInfo light_info = {.buffer = f->light_buffer.handle, .offset = 0, .range = VK_WHOLE_SIZE};
        VkDescriptorImageInfo local_shadow_info = {
            .sampler = r->shadows.sampler,
            .imageView = r->shadows.local_image.view,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        };
        VkWriteDescriptorSet writes[4] = {
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = f->scene_set, .dstBinding = 0,
             .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &buffer_info},
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = f->scene_set,
             .dstBinding = SCENE_SHADOW_BINDING, .descriptorCount = 1,
             .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &shadow_info},
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = f->scene_set,
             .dstBinding = SCENE_LIGHT_BINDING, .descriptorCount = 1,
             .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &light_info},
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = f->scene_set,
             .dstBinding = SCENE_LOCAL_SHADOW_BINDING, .descriptorCount = 1,
             .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &local_shadow_info},
        };
        vkUpdateDescriptorSets(ctx->device, (uint32_t)ARRAY_COUNT(writes), writes, 0, NULL);

        /* The bake set: its own scene data, the same lights and local
         * shadows (bound, though the bake doesn't read them). Its shadow map
         * and probes are written once the probes exist. */
        VkDescriptorBufferInfo probe_buffer_info = {.buffer = f->probe_scene_buffer.handle, .range = sizeof(SceneData)};
        writes[0].dstSet = writes[2].dstSet = writes[3].dstSet = f->probe_set;
        writes[0].pBufferInfo = &probe_buffer_info;
        VkWriteDescriptorSet bake_writes[3] = {writes[0], writes[2], writes[3]};
        vkUpdateDescriptorSets(ctx->device, (uint32_t)ARRAY_COUNT(bake_writes), bake_writes, 0, NULL);
    }
}

/* Screen-space buffers are read texel by texel; some of their formats can't
 * be filtered linearly anyway. */
static void create_nearest_sampler(Renderer* r) {
    VkSamplerCreateInfo sampler = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST,
        .minFilter = VK_FILTER_NEAREST,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    VK_CHECK(vkCreateSampler(r->ctx.device, &sampler, NULL, &r->nearest_sampler));

    /* The environment maps: trilinear, clamped, and no anisotropic
     * filtering. Anisotropy sharpens textures seen at a grazing angle, which
     * a sky or a blurred reflection never needs. */
    sampler.magFilter = VK_FILTER_LINEAR;
    sampler.minFilter = VK_FILTER_LINEAR;
    sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sampler.maxLod = VK_LOD_CLAMP_NONE;
    VK_CHECK(vkCreateSampler(r->ctx.device, &sampler, NULL, &r->environment_sampler));
}

/* Screen-sized targets and everything that points at them. Only call while
 * no frame is in flight. */
/* The probe bake set's own shadow map, and both sets' probe grid binding
 * (any grid image until one is finished; see probe_grid_views). */
static void write_probe_descriptors(Renderer* r) {
    LightProbes* p = &r->probes;
    VkDescriptorImageInfo shadow = {.sampler = r->shadows.sampler, .imageView = p->shadow_array_view,
                                    .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    for (uint32_t f = 0; f < FRAMES_IN_FLIGHT; ++f) {
        VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                      .dstSet = r->frames[f].probe_set,
                                      .dstBinding = SCENE_SHADOW_BINDING,
                                      .descriptorCount = 1,
                                      .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                      .pImageInfo = &shadow};
        vkUpdateDescriptorSets(r->ctx.device, 1, &write, 0, NULL);
        r->frames[f].scene_grid_view = r->frames[f].probe_grid_view = p->grids[0].view;
    }
    /* Bilinear: the visibility maps are filtered (the irradiance texels are
     * read with texelFetch, which ignores the sampler). */
    write_scene_image(r, SCENE_PROBE_BINDING, r->environment_sampler, p->grids[0].view, VK_IMAGE_LAYOUT_GENERAL, true);
}

static VkFormat choose_depth_format(GpuContext* ctx) {
    const VkFormat candidates[] = {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT};
    for (size_t i = 0; i < ARRAY_COUNT(candidates); ++i) {
        VkFormatProperties props;
        vkGetPhysicalDeviceFormatProperties(ctx->physical_device, candidates[i], &props);
        /* Sampled too: ambient occlusion reads the depth buffer. */
        VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        if ((props.optimalTilingFeatures & needed) == needed) return candidates[i];
    }
    FATAL("No supported depth format");
}

static uint32_t scaled_size(uint32_t size, float scale) {
    uint32_t scaled = (uint32_t)((float)size * scale + 0.5f);
    return scaled > 0 ? scaled : 1;
}

static void create_targets(Renderer* r) {
    GpuContext* ctx = &r->ctx;
    VkExtent2D extent = {scaled_size(r->swapchain.extent.width, r->render_scale),
                         scaled_size(r->swapchain.extent.height, r->render_scale)};
    r->render_extent = extent;
    gpu_image_create(ctx, extent, 1, r->depth_format,
                     VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_DEPTH_BIT, &r->depth);
    /* Copied from by the transmission pass. */
    gpu_image_create(ctx, extent, 1, HDR_FORMAT,
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &r->hdr_target);
    gpu_image_create(ctx, extent, 1, NORMAL_FORMAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &r->normal_target);
    r->prepass_framebuffer =
        framebuffer_create(ctx, r->prepass_pass, r->normal_target.view, r->depth.view, extent);
    r->lighting_framebuffer = framebuffer_create(ctx, r->lighting_pass, r->hdr_target.view, r->depth.view, extent);
    ssao_resize(ctx, &r->ssao, extent, r->depth.view, r->normal_target.view, r->nearest_sampler);
    oit_resize(ctx, &r->oit, extent, r->depth.view, r->nearest_sampler);
    /* A new depth buffer holds no frame yet. */
    occlusion_resize(ctx, &r->occlusion, extent, r->depth.view, r->nearest_sampler);
    r->depth_history = false;
    fog_resize(ctx, &r->fog, extent, r->fog_scale, r->depth.view, r->nearest_sampler);
    particles_resize(ctx, &r->particles, r->depth.view, r->normal_target.view, r->nearest_sampler);
    transmission_resize(ctx, &r->transmission, extent, r->hdr_target.view, r->depth.view);
    /* With TAA, post-processing reads its result instead of the HDR target. */
    if (prepass_extra(r)) {
        VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        gpu_image_create(ctx, extent, 1, VELOCITY_FORMAT, usage, VK_IMAGE_ASPECT_COLOR_BIT, &r->velocity_target);
        gpu_image_create(ctx, extent, 1, SURFACE_FORMAT, usage, VK_IMAGE_ASPECT_COLOR_BIT, &r->surface_target);
        gpu_image_create(ctx, extent, 1, ENVIRONMENT_FORMAT, usage, VK_IMAGE_ASPECT_COLOR_BIT,
                         &r->environment_target);
        VkImageView views[5] = {r->normal_target.view, r->velocity_target.view, r->surface_target.view,
                                r->environment_target.view, r->depth.view};
        r->prepass_extra_framebuffer =
            framebuffer_create_multi(ctx, r->prepass_extra_pass, views, (uint32_t)ARRAY_COUNT(views), extent);
    }
    /* With SSR, the steps after it read its picture instead of the HDR
     * target; with TAA, its result (from SSR's picture, or the HDR target). */
    VkImageView post_input = r->hdr_target.view;
    if (r->use_ssr) {
        ssr_resize(ctx, &r->ssr, extent, r->hdr_target.view, r->depth.view, r->normal_target.view,
                   r->surface_target.view, r->environment_target.view, r->nearest_sampler, r->environment_sampler);
        post_input = r->ssr.result.view;
    }
    /* TAA resolves to the screen's size, from a picture rendered smaller
     * with a render scale below 1 (TAA upscaling: see taa.h), and the steps
     * after it run at that size. */
    r->post_extent = extent;
    if (r->use_taa) {
        r->post_extent = r->swapchain.extent;
        taa_resize(ctx, &r->taa, extent, r->post_extent, post_input, r->depth.view, r->velocity_target.view,
                   r->nearest_sampler, r->environment_sampler);
        post_input = r->taa.resolved.view;
    }

    postfx_resize(ctx, &r->postfx, r->post_extent, r->swapchain.extent, r->bloom_scale, post_input, r->ssao.result.view,
                  r->depth.view, r->nearest_sampler, r->swapchain.views, r->swapchain.image_count);

    write_scene_image(r, SCENE_AO_BINDING, r->nearest_sampler, r->ssao.result.view,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, true);
    /* Trilinear and clamped, like the environment maps. */
    write_scene_image(r, SCENE_TRANSMISSION_BINDING, r->environment_sampler, r->transmission.background.view,
                      VK_IMAGE_LAYOUT_GENERAL, true);
}

static void destroy_targets(Renderer* r) {
    vkDestroyFramebuffer(r->ctx.device, r->prepass_framebuffer, NULL);
    vkDestroyFramebuffer(r->ctx.device, r->lighting_framebuffer, NULL);
    if (r->prepass_extra_framebuffer) {
        vkDestroyFramebuffer(r->ctx.device, r->prepass_extra_framebuffer, NULL);
        r->prepass_extra_framebuffer = VK_NULL_HANDLE;
    }
    if (r->velocity_target.handle) gpu_image_destroy(&r->ctx, &r->velocity_target);
    if (r->surface_target.handle) gpu_image_destroy(&r->ctx, &r->surface_target);
    if (r->environment_target.handle) gpu_image_destroy(&r->ctx, &r->environment_target);
    ssr_destroy_targets(&r->ctx, &r->ssr);
    oit_destroy_targets(&r->ctx, &r->oit);
    transmission_destroy_targets(&r->ctx, &r->transmission);
    taa_destroy_targets(&r->ctx, &r->taa);
    gpu_image_destroy(&r->ctx, &r->hdr_target);
    gpu_image_destroy(&r->ctx, &r->normal_target);
    gpu_image_destroy(&r->ctx, &r->depth);
}

void renderer_set_render_scale(Renderer* r, float scale) {
    scale = scale < 0.25f ? 0.25f : scale > 1.0f ? 1.0f : scale;
    if (scale == r->render_scale) return;
    r->render_scale = scale;
    /* With no targets or no swapchain (Android, in the background), the next
     * swapchain brings targets at this scale. */
    if (!r->hdr_target.handle || !r->swapchain.handle) return;
    vkDeviceWaitIdle(r->ctx.device);
    destroy_targets(r);
    create_targets(r);
    LOG_INFO("Rendering at %ux%u (%.0f%%)", r->render_extent.width, r->render_extent.height, scale * 100.0f);
}

void renderer_set_fog_scale(Renderer* r, uint32_t scale) {
    scale = scale >= 4 ? 4 : 2;
    if (scale == r->fog_scale) return;
    r->fog_scale = scale;
    if (!r->hdr_target.handle || !r->swapchain.handle) return;
    vkDeviceWaitIdle(r->ctx.device);
    destroy_targets(r);
    create_targets(r);
}

void renderer_set_bloom_scale(Renderer* r, uint32_t scale) {
    scale = scale >= 4 ? 4 : 2;
    if (scale == r->bloom_scale) return;
    r->bloom_scale = scale;
    if (!r->hdr_target.handle || !r->swapchain.handle) return;
    vkDeviceWaitIdle(r->ctx.device);
    destroy_targets(r);
    create_targets(r);
}

void renderer_set_ssr(Renderer* r, bool on) {
    if (on == r->use_ssr) return;
    r->use_ssr = on;
    if (!r->hdr_target.handle || !r->swapchain.handle) return;
    vkDeviceWaitIdle(r->ctx.device);
    destroy_targets(r);
    create_targets(r);
}

void renderer_forget_previous_draws(Renderer* r) { r->previous_queue_count = r->previous_draw_count = 0; }
void renderer_forget_cached_shadows(Renderer* r) { shadow_map_forget(&r->shadows); }

void renderer_set_taa(Renderer* r, bool on) {
    if (on == r->use_taa) return;
    r->use_taa = on;
    if (!r->hdr_target.handle || !r->swapchain.handle) return;
    vkDeviceWaitIdle(r->ctx.device);
    destroy_targets(r);
    create_targets(r);
}

/* The passes that draw the queued primitives. */
typedef enum DrawPass { DRAW_PREPASS, DRAW_OPAQUE, DRAW_BLENDED, DRAW_OIT, DRAW_TRANSMISSION } DrawPass;

/* The lighting pass's pipeline for `pass` (opaque, blended or OIT) with the
 * mesh shader variant `variant` (MESH_VARIANT_* bits). Only the variants a
 * scene uses are ever made (usually one or two of the eight), so starting up
 * stays quick. The one with every feature in is made at the start; the
 * others the first time they're asked for, on the pipeline worker thread
 * (pipeline_create_async): compiling takes longer than a frame on a phone.
 * Until a variant is ready, its draws use the full one, which gives exactly
 * the same picture (a feature switched off gives what it gives unused), only
 * at a higher cost for those few frames. */
static const Pipeline* mesh_pipeline(Renderer* r, DrawPass pass, uint32_t variant) {
    Pipeline* pipeline = pass == DRAW_OPAQUE    ? &r->opaque_pipeline[variant]
                         : pass == DRAW_BLENDED ? &r->blend_pipeline[variant]
                                                : &r->oit_pipeline[variant];
    if (pipeline->layout) return pipeline->handle ? pipeline : mesh_pipeline(r, pass, MESH_VARIANT_ALL);

    /* Specialization constants 0, 1 and 2 (material.glsl, mesh.glsl): booleans,
     * which Vulkan passes as VkBool32. */
    VkBool32 values[3] = {
        (variant & MESH_VARIANT_EXTENSIONS) ? VK_TRUE : VK_FALSE,
        (variant & MESH_VARIANT_PROBES) ? VK_TRUE : VK_FALSE,
        (variant & MESH_VARIANT_LIGHT_SHADOWS) ? VK_TRUE : VK_FALSE,
    };
    VkSpecializationMapEntry entries[3];
    for (uint32_t i = 0; i < ARRAY_COUNT(entries); ++i) {
        entries[i] = (VkSpecializationMapEntry){
            .constantID = i, .offset = i * (uint32_t)sizeof(VkBool32), .size = sizeof(VkBool32)};
    }
    VkSpecializationInfo specialization = {
        .mapEntryCount = (uint32_t)ARRAY_COUNT(entries),
        .pMapEntries = entries,
        .dataSize = sizeof(values),
        .pData = values,
    };
    VkPushConstantRange push_range = {
        .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
        .offset = 0,
        .size = sizeof(MeshPushConstants),
    };
    VkDescriptorSetLayout set_layouts[2] = {r->scene_set_layout, r->material_set_layout};
    PipelineDesc desc = {
        .vertex_shader_path = SHADER_DIR "/mesh.vert.spv",
        .fragment_shader_path = pass == DRAW_OIT ? SHADER_DIR "/mesh_oit.frag.spv" : SHADER_DIR "/mesh.frag.spv",
        .fragment_specialization = &specialization,
        .vertex_bindings = &k_vertex_binding,
        .vertex_binding_count = 1,
        .vertex_attributes = k_vertex_attributes,
        .vertex_attribute_count = VERTEX_ATTRIBUTE_COUNT,
        .set_layouts = set_layouts,
        .set_layout_count = (uint32_t)ARRAY_COUNT(set_layouts),
        .push_constant_ranges = &push_range,
        .push_constant_range_count = 1,
        /* With OIT, blended surfaces go into the accumulation targets (see
         * oit.h), after the prepass and before lighting. */
        .render_pass = pass == DRAW_OIT ? r->oit.pass : r->lighting_pass,
        .has_color = true,
        .face_variants = true,
        .depth_test = true,
        /* Re-use the prepass's depth: only what ended up in front is shaded.
         * Nothing here writes depth, so what's behind a transparent surface
         * still gets drawn. */
        .depth_equal_ok = true,
        .depth_write = false,
        .alpha_blend = pass == DRAW_BLENDED,
        .oit_accumulate = pass == DRAW_OIT,
    };
    if (variant == MESH_VARIANT_ALL) {
        pipeline_create(&r->ctx, &desc, pipeline);
        return pipeline;
    }
    pipeline_create_async(&r->ctx, &desc, pipeline);
    return mesh_pipeline(r, pass, MESH_VARIANT_ALL);
}

/* Render passes and the pipelines built against them. They depend on the
 * attachment formats only, so they survive resizes. */
/* The prepass's pipeline with TAA on: mesh_velocity.vert and
 * prepass_extra.frag, which also write motion vectors. Made the first
 * time TAA is on (it's off by default, and phones are slow to compile). It
 * reads a second vertex buffer, binding 1: last frame's position of each
 * vertex (FrameDraw.previous_vertex_buffer). */
static const Pipeline* prepass_extra_pipeline(Renderer* r) {
    Pipeline* pipeline = &r->prepass_extra_pipeline;
    if (pipeline->layout) return pipeline;
    VkVertexInputBindingDescription bindings[2] = {
        k_vertex_binding,
        {.binding = 1, .stride = sizeof(Vertex), .inputRate = VK_VERTEX_INPUT_RATE_VERTEX},
    };
    VkVertexInputAttributeDescription attributes[VERTEX_ATTRIBUTE_COUNT + 1];
    memcpy(attributes, k_vertex_attributes, sizeof(k_vertex_attributes));
    attributes[VERTEX_ATTRIBUTE_COUNT] = (VkVertexInputAttributeDescription){
        .location = VERTEX_ATTRIBUTE_COUNT,
        .binding = 1,
        .format = VK_FORMAT_R32G32B32_SFLOAT,
        .offset = offsetof(Vertex, position),
    };
    /* The same layout as the other mesh pipelines (push constants of the
     * same size), so set 0 stays bound across them. */
    _Static_assert(sizeof(MeshVelocityPushConstants) == sizeof(MeshPushConstants), "mesh push constants differ");
    VkPushConstantRange push_range = {
        .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
        .offset = 0,
        .size = sizeof(MeshVelocityPushConstants),
    };
    VkDescriptorSetLayout set_layouts[2] = {r->scene_set_layout, r->material_set_layout};
    PipelineDesc desc = {
        .vertex_shader_path = SHADER_DIR "/mesh_velocity.vert.spv",
        .fragment_shader_path = SHADER_DIR "/prepass_extra.frag.spv",
        .vertex_bindings = bindings,
        .vertex_binding_count = (uint32_t)ARRAY_COUNT(bindings),
        .vertex_attributes = attributes,
        .vertex_attribute_count = (uint32_t)ARRAY_COUNT(attributes),
        .set_layouts = set_layouts,
        .set_layout_count = (uint32_t)ARRAY_COUNT(set_layouts),
        .push_constant_ranges = &push_range,
        .push_constant_range_count = 1,
        .render_pass = r->prepass_extra_pass,
        .has_color = true,
        .color_count = 4,
        .face_variants = true,
        .depth_test = true,
        .depth_write = true,
    };
    pipeline_create(&r->ctx, &desc, pipeline);
    return pipeline;
}

static void create_pipelines(Renderer* r) {
    r->pipelines_format = r->swapchain.format;
    VkFormat depth_format = r->depth_format;
    /* Prepass: both targets start from scratch and are kept for SSAO and
     * the lighting pass. */
    AttachmentDesc normal = {NORMAL_FORMAT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
                             VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    AttachmentDesc prepass_depth = {depth_format, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
                                    VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    r->prepass_pass = render_pass_create(&r->ctx, &normal, &prepass_depth);
    /* The same with motion vectors and reflections, for TAA and SSR. */
    AttachmentDesc extra_colors[4] = {
        normal,
        {VELOCITY_FORMAT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
        {SURFACE_FORMAT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
        {ENVIRONMENT_FORMAT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
    };
    r->prepass_extra_pass =
        render_pass_create_multi(&r->ctx, extra_colors, (uint32_t)ARRAY_COUNT(extra_colors), &prepass_depth);
    /* Occlusion culling's second phase draws on top of the first's. */
    normal.load_op = prepass_depth.load_op = VK_ATTACHMENT_LOAD_OP_LOAD;
    for (uint32_t i = 0; i < ARRAY_COUNT(extra_colors); ++i) extra_colors[i].load_op = VK_ATTACHMENT_LOAD_OP_LOAD;
    r->prepass_load_pass = render_pass_create(&r->ctx, &normal, &prepass_depth);
    r->prepass_extra_load_pass =
        render_pass_create_multi(&r->ctx, extra_colors, (uint32_t)ARRAY_COUNT(extra_colors), &prepass_depth);
    /* Lighting: the sky covers every pixel, so the HDR target's old contents
     * don't matter. Depth is the prepass's, tested but not written. It is
     * still stored: Vulkan 1.1 has no "leave it as it is" store op (1.3's
     * STORE_OP_NONE), and DONT_CARE would allow the GPU to throw it away,
     * while auto exposure reads it afterwards. */
    AttachmentDesc hdr = {HDR_FORMAT, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE,
                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    AttachmentDesc lighting_depth = {depth_format, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE,
                                     VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
    r->lighting_pass = render_pass_create(&r->ctx, &hdr, &lighting_depth);

    VkPushConstantRange push_range = {
        .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
        .offset = 0,
        .size = sizeof(MeshPushConstants),
    };
    VkDescriptorSetLayout set_layouts[2] = {r->scene_set_layout, r->material_set_layout};
    PipelineDesc desc = {
        .vertex_shader_path = SHADER_DIR "/mesh.vert.spv",
        .fragment_shader_path = SHADER_DIR "/mesh.frag.spv",
        .vertex_bindings = &k_vertex_binding,
        .vertex_binding_count = 1,
        .vertex_attributes = k_vertex_attributes,
        .vertex_attribute_count = VERTEX_ATTRIBUTE_COUNT,
        .set_layouts = set_layouts,
        .set_layout_count = 2,
        .push_constant_ranges = &push_range,
        .push_constant_range_count = 1,
        .render_pass = r->prepass_pass,
        .has_color = true,
        .face_variants = true,
        .depth_test = true,
        .depth_write = true,
        .alpha_blend = false,
    };
    /* The prepass writes depth (and normals); the lighting pass then only
     * shades the surfaces that ended up in front. */
    desc.fragment_shader_path = SHADER_DIR "/prepass.frag.spv";
    pipeline_create(&r->ctx, &desc, &r->prepass_pipeline);

    /* The lighting pass's pipelines (opaque, blended, OIT), with every
     * feature in; the leaner variants are made when first needed. */
    mesh_pipeline(r, DRAW_OPAQUE, MESH_VARIANT_ALL);
    mesh_pipeline(r, DRAW_BLENDED, MESH_VARIANT_ALL);
    mesh_pipeline(r, DRAW_OIT, MESH_VARIANT_ALL);

    /* Transmissive surfaces after the lighting pass, over a copy of its
     * picture, writing depth so the nearest wins (see transmission.h).
     * Blending only matters for those that are also alpha-blended. They
     * always need the material extensions, and are few: one variant. */
    desc.fragment_shader_path = SHADER_DIR "/mesh_transmission.frag.spv";
    desc.render_pass = r->transmission.pass;
    desc.depth_equal_ok = true;
    desc.alpha_blend = true;
    pipeline_create(&r->ctx, &desc, &r->transmission_pipeline);
    oit_create_pipelines(&r->ctx, &r->oit, r->lighting_pass);
    fog_create_pipelines(&r->ctx, &r->fog, r->lighting_pass);
    particles_create_pipelines(&r->ctx, &r->particles, r->scene_set_layout, r->oit.pass, r->lighting_pass);

    /* The skybox is a full-screen triangle drawn before everything else, so
     * it needs no depth at all. It keeps the same layout as the mesh
     * pipelines so set 0 stays bound across the switch. */
    PipelineDesc sky = {
        .vertex_shader_path = SHADER_DIR "/skybox.vert.spv",
        .fragment_shader_path = SHADER_DIR "/skybox.frag.spv",
        .set_layouts = set_layouts,
        .set_layout_count = 2,
        .push_constant_ranges = &push_range,
        .push_constant_range_count = 1,
        .render_pass = r->lighting_pass,
        .has_color = true,
    };
    pipeline_create(&r->ctx, &sky, &r->skybox_pipeline);

    postfx_create_pipelines(&r->ctx, &r->postfx, r->swapchain.format);
    overlay_create_pipeline(&r->ctx, &r->overlay, r->postfx.final_pass);

    shadow_map_create_pipelines(&r->ctx, &r->shadows, set_layouts);
}

static void destroy_pipelines(Renderer* r) {
    for (uint32_t v = 0; v < MESH_VARIANTS; ++v) {
        if (r->opaque_pipeline[v].layout) pipeline_destroy(&r->ctx, &r->opaque_pipeline[v]);
        if (r->blend_pipeline[v].layout) pipeline_destroy(&r->ctx, &r->blend_pipeline[v]);
        if (r->oit_pipeline[v].layout) pipeline_destroy(&r->ctx, &r->oit_pipeline[v]);
    }
    pipeline_destroy(&r->ctx, &r->transmission_pipeline);
    oit_destroy_pipelines(&r->ctx, &r->oit);
    fog_destroy_pipelines(&r->ctx, &r->fog);
    particles_destroy_pipelines(&r->ctx, &r->particles);
    pipeline_destroy(&r->ctx, &r->skybox_pipeline);
    pipeline_destroy(&r->ctx, &r->prepass_pipeline);
    if (r->prepass_extra_pipeline.layout) pipeline_destroy(&r->ctx, &r->prepass_extra_pipeline);
    overlay_destroy_pipeline(&r->ctx, &r->overlay);
    postfx_destroy_pipelines(&r->ctx, &r->postfx);
    shadow_map_destroy_pipelines(&r->ctx, &r->shadows);
    vkDestroyRenderPass(r->ctx.device, r->prepass_pass, NULL);
    vkDestroyRenderPass(r->ctx.device, r->prepass_extra_pass, NULL);
    vkDestroyRenderPass(r->ctx.device, r->prepass_load_pass, NULL);
    vkDestroyRenderPass(r->ctx.device, r->prepass_extra_load_pass, NULL);
    vkDestroyRenderPass(r->ctx.device, r->lighting_pass, NULL);
}

void renderer_set_shadow_quality(Renderer* r, uint32_t cascades, uint32_t size) {
    if (cascades == r->shadows.cascades && size == r->shadows.size) return;
    /* A new size is a new image, and the frames in flight may be using the old one. */
    vkDeviceWaitIdle(r->ctx.device);
    if (!shadow_map_set_quality(&r->ctx, &r->shadows, cascades, size)) return;
    /* The bake set keeps its own shadow map. */
    write_scene_image(r, SCENE_SHADOW_BINDING, r->shadows.sampler, r->shadows.image.view,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false);
}

void renderer_set_light_shadow_size(Renderer* r, uint32_t size) {
    if (size == r->shadows.local_size) return;
    vkDeviceWaitIdle(r->ctx.device); /* as above: a new image */
    if (!shadow_map_set_local_size(&r->ctx, &r->shadows, size)) return;
    write_scene_image(r, SCENE_LOCAL_SHADOW_BINDING, r->shadows.sampler, r->shadows.local_image.view,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, true);
}

VkSampler renderer_get_sampler(Renderer* r, VkSamplerAddressMode wrap_u, VkSamplerAddressMode wrap_v) {
    if ((uint32_t)wrap_u >= SAMPLER_WRAP_MODES) wrap_u = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    if ((uint32_t)wrap_v >= SAMPLER_WRAP_MODES) wrap_v = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    VkSampler* slot = &r->samplers[wrap_u][wrap_v];
    if (!*slot) {
        VkSamplerCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .magFilter = VK_FILTER_LINEAR,
            .minFilter = VK_FILTER_LINEAR,
            .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
            .addressModeU = wrap_u,
            .addressModeV = wrap_v,
            .addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT,
            .anisotropyEnable = r->ctx.max_anisotropy > 0.0f,
            .maxAnisotropy = r->ctx.max_anisotropy > 16.0f ? 16.0f : r->ctx.max_anisotropy,
            .maxLod = VK_LOD_CLAMP_NONE,
        };
        VK_CHECK(vkCreateSampler(r->ctx.device, &info, NULL, slot));
    }
    return *slot;
}

static void recreate_swapchain(Renderer* r) {
    if (!r->ctx.surface) return; /* Android, in the background */
    uint32_t w, h;
    window_framebuffer_size(r->window, &w, &h);
    if (w == 0 || h == 0) return; /* minimised: try again later */

    vkDeviceWaitIdle(r->ctx.device);
    Swapchain old = r->swapchain;
    swapchain_create(&r->swapchain, &r->ctx, r->window, old.handle);
    swapchain_destroy(&old, &r->ctx);
    r->window->resized = false;
    destroy_targets(r);
    /* The render passes the new framebuffers are made for come first. */
    if (r->swapchain.format != r->pipelines_format) {
        destroy_pipelines(r);
        create_pipelines(r);
    }
    create_targets(r);
    LOG_INFO("Swapchain recreated: %ux%u", r->swapchain.extent.width, r->swapchain.extent.height);
}

void renderer_init(Renderer* r, Window* window, bool enable_validation) {
    memset(r, 0, sizeof(*r));
    r->window = window;
    r->frame_serial = FRAMES_IN_FLIGHT;
    r->texture_budget = TEXTURE_BUDGET_FIRST;
    gpu_context_init(&r->ctx, window, enable_validation);
    pipeline_cache_open(&r->ctx, window->cache_dir);
    texture_compression_guard_open(&r->ctx, window->cache_dir);
    texture_cache_open(&r->ctx, window->cache_dir);
    swapchain_create(&r->swapchain, &r->ctx, window, VK_NULL_HANDLE);
    r->depth_format = choose_depth_format(&r->ctx);
    r->render_scale = 1.0f;
    create_frames(r);
    shadow_map_create(&r->ctx, &r->shadows);
    create_descriptors(r);
    create_nearest_sampler(r);
    VkDescriptorSetLayout mesh_layouts[2] = {r->scene_set_layout, r->material_set_layout};
    probes_create(&r->ctx, r->depth_format, r->shadows.format, r->shadows.render_pass, r->nearest_sampler,
                  mesh_layouts, &r->probes);
    write_probe_descriptors(r);
    ssao_create(&r->ctx, r->scene_set_layout, &r->ssao);
    ssr_create(&r->ctx, r->scene_set_layout, &r->ssr);
    occlusion_create(&r->ctx, &r->occlusion);
    r->use_occlusion = true;
    oit_create(&r->ctx, r->depth_format, &r->oit);
    transmission_create(&r->ctx, HDR_FORMAT, r->depth_format, &r->transmission);
    fog_create(&r->ctx, r->scene_set_layout, &r->fog);
    r->fog_scale = FOG_DEFAULT_SCALE;
    r->bloom_scale = 2;
    r->fog_light_shadows = true;
    taa_create(&r->ctx, &r->taa);
    particles_create(&r->ctx, r->scene_set_layout, &r->particles);
    postfx_create(&r->ctx, &r->postfx);
    skinning_create(&r->ctx, &r->skinning);
    overlay_create(&r->ctx, &r->overlay);
    create_pipelines(r);
    create_targets(r);
    texture_create_solid(&r->ctx, 0xFFFFFFFFu, &r->white_texture);
    texture_create_flat_normal(&r->ctx, &r->flat_normal_texture);
    environment_create_brdf_lut(r, &r->brdf_lut);
    renderer_set_sky_environment(r, vec3(0.4f, 1.0f, 0.6f));
    r->fxaa = true;
    r->use_oit = true;
    r->fog_steps = FOG_DEFAULT_STEPS;
    r->particle_density = 1.0f;
    r->probes.batch = PROBE_DEFAULT_BATCH;
    LOG_INFO("Swapchain: %ux%u, %u images", r->swapchain.extent.width, r->swapchain.extent.height,
             r->swapchain.image_count);
    /* Most of a cold start on a phone; with the pipeline cache, a fraction. */
    LOG_INFO("Pipelines: %u made in %.2f s", r->ctx.pipelines_built, r->ctx.pipeline_seconds);
}

void renderer_watch_shaders(Renderer* r) {
    double now = window_time();
    if (now - r->shader_check_time < SHADER_CHECK_INTERVAL) return;
    r->shader_check_time = now;
    uint32_t rebuilt = pipeline_reload_changed(&r->ctx);
    if (rebuilt) {
        LOG_INFO("Shaders reloaded: %u pipeline%s made again", rebuilt, rebuilt == 1 ? "" : "s");
        shadow_map_forget(&r->shadows); /* the shadow pipelines may draw differently now */
    }
}

void renderer_release_surface(Renderer* r) {
    vkDeviceWaitIdle(r->ctx.device);
    /* The screen-sized targets stay until the next swapchain replaces them;
     * only what refers to the window has to go now. */
    swapchain_destroy(&r->swapchain, &r->ctx);
    gpu_context_destroy_surface(&r->ctx);
    /* On Android the app may now be stopped without being told: keep what
     * was compiled. */
    pipeline_cache_save(&r->ctx, true);
    LOG_INFO("Surface released");
}

void renderer_attach_surface(Renderer* r) {
    gpu_context_create_surface(&r->ctx, r->window);
    r->window->resized = true; /* builds the swapchain at the next frame */
    LOG_INFO("Surface attached");
}

void renderer_shutdown(Renderer* r) {
    GpuContext* ctx = &r->ctx;
    vkDeviceWaitIdle(ctx->device);

    destroy_targets(r);
    destroy_pipelines(r);
    ssao_destroy(ctx, &r->ssao);
    ssr_destroy(ctx, &r->ssr);
    occlusion_destroy(ctx, &r->occlusion);
    free(r->occlusion_draws);
    oit_destroy(ctx, &r->oit);
    transmission_destroy(ctx, &r->transmission);
    fog_destroy(ctx, &r->fog);
    particles_destroy(ctx, &r->particles);
    taa_destroy(ctx, &r->taa);
    probes_destroy(ctx, &r->probes);
    postfx_destroy(ctx, &r->postfx);
    skinning_destroy(ctx, &r->skinning);
    overlay_destroy(ctx, &r->overlay);
    vkDestroySampler(ctx->device, r->nearest_sampler, NULL);
    vkDestroySampler(ctx->device, r->environment_sampler, NULL);
    environment_destroy(ctx, &r->environment);
    gpu_image_destroy(ctx, &r->brdf_lut);
    shadow_map_destroy(ctx, &r->shadows);
    free(r->queue);
    free(r->draws);
    free(r->previous_queue);
    free(r->previous_first);
    free(r->previous_draws);
    free(r->skin_jobs);
    free(r->sorted);
    free(r->lights);
    texture_destroy(ctx, &r->white_texture);
    texture_destroy(ctx, &r->flat_normal_texture);
    for (uint32_t u = 0; u < SAMPLER_WRAP_MODES; ++u) {
        for (uint32_t v = 0; v < SAMPLER_WRAP_MODES; ++v) {
            if (r->samplers[u][v]) vkDestroySampler(ctx->device, r->samplers[u][v], NULL);
        }
    }
    vkDestroyDescriptorPool(ctx->device, r->descriptor_pool, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, r->scene_set_layout, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, r->material_set_layout, NULL);
    for (uint32_t i = 0; i < FRAMES_IN_FLIGHT; ++i) {
        FrameData* f = &r->frames[i];
        gpu_buffer_destroy(ctx, &f->scene_buffer);
        gpu_buffer_destroy(ctx, &f->light_buffer);
        gpu_buffer_destroy(ctx, &f->probe_scene_buffer);
        if (f->timestamps) vkDestroyQueryPool(ctx->device, f->timestamps, NULL);
        vkDestroyFence(ctx->device, f->in_flight, NULL);
        vkDestroySemaphore(ctx->device, f->image_available, NULL);
        vkDestroyCommandPool(ctx->device, f->command_pool, NULL);
    }
    swapchain_destroy(&r->swapchain, ctx);
    texture_encoder_destroy(ctx);
    texture_cache_close(ctx);
    pipeline_cache_close(ctx);
    gpu_context_shutdown(ctx);
}

static void replace_environment(Renderer* r, const Environment* env) {
    vkDeviceWaitIdle(r->ctx.device);
    environment_destroy(&r->ctx, &r->environment);
    r->environment = *env;
    write_environment_descriptors(r);
    ++r->environment_version; /* the light probes saw the old one */
}

void renderer_set_sky_environment(Renderer* r, Vec3 sun_direction) {
    Environment env;
    environment_create_sky(r, sun_direction, &env);
    replace_environment(r, &env);
}

bool renderer_load_environment(Renderer* r, const char* hdr_path) {
    Environment env;
    if (!environment_load_hdr(r, hdr_path, &env)) return false;
    replace_environment(r, &env);
    return true;
}

/* Whether the images are drawn rotated a quarter turn (see swapchain.h). */
static bool quarter_turned(const Renderer* r) {
    return (r->swapchain.transform &
            (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)) != 0;
}

float renderer_aspect_ratio(const Renderer* r) {
    /* As the user sees it, not as the images are stored. */
    VkExtent2D e = r->swapchain.extent;
    if (quarter_turned(r)) e = (VkExtent2D){e.height, e.width};
    return e.height ? (float)e.width / (float)e.height : 1.0f;
}

/* cos and sin of the rotation drawn into the images, exactly. */
static Vec2 pre_rotation(const Renderer* r) {
    switch (r->swapchain.transform) {
        case VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR: return (Vec2){0.0f, 1.0f};
        case VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR: return (Vec2){-1.0f, 0.0f};
        case VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR: return (Vec2){0.0f, -1.0f};
        default: return (Vec2){1.0f, 0.0f};
    }
}

/* ---------------------------------------------------------------------------
 * Per frame
 * ------------------------------------------------------------------------- */

static void image_barrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect,
                          VkPipelineStageFlags src_stage, VkAccessFlags src_access,
                          VkPipelineStageFlags dst_stage, VkAccessFlags dst_access,
                          VkImageLayout old_layout, VkImageLayout new_layout) {
    gpu_image_barrier_raw(cmd, image, aspect, 0, 1, 1, src_stage, src_access, dst_stage, dst_access, old_layout,
                          new_layout);
}

/* Where the shading finds the probe grid; `on` says whether to use it. */
static void set_probe_data(SceneData* s, const LightProbes* p, bool on) {
    s->probe_origin = vec4_from_vec3(p->origin, on ? 1.0f : 0.0f);
    s->probe_cell = vec4_from_vec3(p->cell, 0.0f);
    s->probe_dims = vec4((float)p->dims[0], (float)p->dims[1], (float)p->dims[2], (float)PROBE_GRID_MAX);
}

/* Set 0's data for baking probes: the frame's sun and environment, the
 * bake's own shadow map as the only cascade, and no lights or SSAO (the bake
 * shaders don't read them). */
static SceneData build_probe_scene_data(const SceneData* frame, const LightProbes* p) {
    SceneData s;
    memset(&s, 0, sizeof(s));
    s.view = mat4_identity(); /* picks the cascade: there's one, reaching everywhere */
    s.proj = frame->proj;
    s.view_proj = frame->view_proj;
    s.camera_position = frame->camera_position;
    s.sun_direction = frame->sun_direction;
    s.sun_color = frame->sun_color;
    s.environment = frame->environment;
    for (int i = 0; i < SHADOW_CASCADE_COUNT; ++i) s.cascade_view_proj[i] = p->shadow_view_proj;
    s.cascade_splits = vec4(INFINITY, INFINITY, INFINITY, INFINITY);
    s.cascade_texel_size = vec4(p->shadow_texel, p->shadow_texel, p->shadow_texel, p->shadow_texel);
    bool sun = frame->sun_color.x + frame->sun_color.y + frame->sun_color.z > 0.0f;
    s.shadow = vec4(sun ? 1.0f : 0.0f, 1.0f / (float)PROBE_SHADOW_SIZE, CASCADE_BLEND_BAND, 0.0f);
    s.pre_rotation = vec4(1.0f, 0.0f, 0.0f, 0.0f);
    set_probe_data(&s, p, p->reading >= 0);
    return s;
}

/* Points binding 9 of this frame's sets at the right grid images: the
 * finished grid for the shading, the previous round's for the bake. The
 * frame's last submission has finished, so its sets can be updated. */
static void bind_probe_grids(Renderer* r, FrameData* f) {
    const LightProbes* p = &r->probes;
    VkImageView shown = p->grids[p->shown >= 0 ? p->shown : 0].view;
    VkImageView read = p->grids[p->reading >= 0 ? p->reading : 0].view;
    VkDescriptorImageInfo infos[2] = {
        {.sampler = r->environment_sampler, .imageView = shown, .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
        {.sampler = r->environment_sampler, .imageView = read, .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
    };
    VkDescriptorSet sets[2] = {f->scene_set, f->probe_set};
    VkImageView* bound[2] = {&f->scene_grid_view, &f->probe_grid_view};
    for (uint32_t i = 0; i < 2; ++i) {
        if (*bound[i] == infos[i].imageView) continue;
        VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                      .dstSet = sets[i],
                                      .dstBinding = SCENE_PROBE_BINDING,
                                      .descriptorCount = 1,
                                      .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                      .pImageInfo = &infos[i]};
        vkUpdateDescriptorSets(r->ctx.device, 1, &write, 0, NULL);
        *bound[i] = infos[i].imageView;
    }
}

static SceneData build_scene_data(const Renderer* r, const Camera* camera, const Lighting* lighting, float aspect,
                                  const ShadowCascades* cascades, bool shadows_on) {
    SceneData s;
    memset(&s, 0, sizeof(s));
    s.view = mat4_look_at(camera->position, camera->target, camera->up);
    s.proj = mat4_perspective(camera->fov_y_radians, aspect, camera->near_z, camera->far_z);
    s.view_proj = mat4_mul(s.proj, s.view);
    /* Pre-rotation: turn the image in clip space, after the projection. Only
     * vertex positions use view_proj; shaders working in screen space convert
     * with image_to_camera_ndc (scene.glsl). */
    Vec2 cs = pre_rotation(r);
    if (cs.x != 1.0f) {
        Mat4 rotate = mat4_identity();
        MAT4_AT(rotate, 0, 0) = cs.x;
        MAT4_AT(rotate, 0, 1) = -cs.y;
        MAT4_AT(rotate, 1, 0) = cs.y;
        MAT4_AT(rotate, 1, 1) = cs.x;
        s.view_proj = mat4_mul(rotate, s.view_proj);
    }
    s.pre_rotation = vec4(cs.x, cs.y, 0.0f, 0.0f);
    s.camera_position = vec4_from_vec3(camera->position, 0.0f);
    s.sun_direction = vec4_from_vec3(vec3_normalize(lighting->sun_direction), 0.0f);
    s.sun_color = vec4_from_vec3(vec3_scale(lighting->sun_color, lighting->sun_intensity), 0.0f);
    s.environment = vec4(lighting->environment_intensity, (float)(r->environment.prefiltered.mip_levels - 1), 0.0f,
                         0.0f);
    float splits[4], texels[4];
    for (int i = 0; i < SHADOW_CASCADE_COUNT; ++i) {
        s.cascade_view_proj[i] = cascades->view_proj[i];
        splits[i] = cascades->split_far[i];
        texels[i] = cascades->texel_size[i];
    }
    s.cascade_splits = vec4(splits[0], splits[1], splits[2], splits[3]);
    s.cascade_texel_size = vec4(texels[0], texels[1], texels[2], texels[3]);
    s.shadow = vec4(shadows_on ? (float)r->shadows.cascades : 0.0f, 1.0f / (float)r->shadows.size, CASCADE_BLEND_BAND,
                    r->show_cascades ? 1.0f : 0.0f);
    /* w: the material textures' mip bias. With TAA upscaling, the picture
     * is smaller than the screen, and the mips the GPU picks for its pixels
     * are too blurry for the screen's: the bias (-1 at half size) reads the
     * screen's (surface.glsl). Without upscaling, it's 0. */
    float mip_bias = 0.0f;
    if (r->post_extent.width > r->render_extent.width && r->render_extent.width > 0)
        mip_bias = log2f((float)r->render_extent.width / (float)r->post_extent.width);
    s.ao = vec4(lighting->ao_radius, lighting->ao_power, lighting->ao_radius > 0.0f ? 1.0f : 0.0f, mip_bias);
    /* The fog reaches as far as the sun's shadows, where it can draw shafts. */
    float fog_distance = lighting->fog_distance > 0.0f       ? lighting->fog_distance
                         : lighting->shadow_distance > 0.0f ? lighting->shadow_distance
                                                            : camera->far_z;
    s.fog = vec4(lighting->fog_density, fmaxf(-0.95f, fminf(0.95f, lighting->fog_anisotropy)), fog_distance,
                 (float)r->fog_steps);
    float noise_scale = lighting->fog_noise_size > 0.0f ? 1.0f / lighting->fog_noise_size : 0.0f;
    s.fog_shape = vec4(lighting->fog_base, lighting->fog_falloff > 0.0f ? 1.0f / lighting->fog_falloff : 0.0f,
                       noise_scale > 0.0f ? fmaxf(0.0f, fminf(1.0f, lighting->fog_noise)) : 0.0f, noise_scale);
    /* The noise texture repeats every unit: only the fraction matters, and
     * keeping it small keeps the shader's coordinates precise. */
    Vec3 wind = vec3_scale(lighting->fog_wind, noise_scale);
    s.fog_wind = vec4(wind.x - floorf(wind.x), wind.y - floorf(wind.y), wind.z - floorf(wind.z), 0.0f);
    set_probe_data(&s, &r->probes, probes_in_use(&r->probes));
    return s;
}

bool renderer_begin_frame(Renderer* r, const Camera* camera, const Lighting* lighting) {
    GpuContext* ctx = &r->ctx;

    if (!r->ctx.surface) return false;
    if (r->window->resized) recreate_swapchain(r);
    if (!r->swapchain.handle) return false;
    uint32_t w, h;
    window_framebuffer_size(r->window, &w, &h);
    if (w == 0 || h == 0) return false;

    FrameData* f = &r->frames[r->frame_index];

    /* Wait until the GPU has finished with this frame's command buffer and uniforms. */
    VK_CHECK(vkWaitForFences(ctx->device, 1, &f->in_flight, VK_TRUE, UINT64_MAX));
    texture_compression_frame_done(ctx);
    if (f->measured_exposure) r->stats_exposure_stops = postfx_exposure_stops(&r->postfx, r->frame_index);
    read_timestamps(r, f);

    VkResult acquire = vkAcquireNextImageKHR(ctx->device, r->swapchain.handle, UINT64_MAX, f->image_available,
                                             VK_NULL_HANDLE, &r->image_index);
    if (acquire == VK_ERROR_OUT_OF_DATE_KHR) {
        recreate_swapchain(r);
        return false;
    }
    if (acquire != VK_SUCCESS && acquire != VK_SUBOPTIMAL_KHR) {
        FATAL("vkAcquireNextImageKHR failed: %s", vk_result_string(acquire));
    }

    /* Only reset the fence once we know we'll submit work that signals it. */
    VK_CHECK(vkResetFences(ctx->device, 1, &f->in_flight));

    r->frame_camera = *camera;
    r->frame_lighting = *lighting;
    r->queue_count = 0;
    r->light_count = 0;
    r->particle_queue_count = 0;
    r->frame_active = true;
    return true;
}

/* Grows a dynamic array to hold at least `needed` elements. */
static void* reserve(void* data, uint32_t* capacity, uint32_t needed, size_t elem_size) {
    if (needed <= *capacity) return data;
    uint32_t new_capacity = *capacity ? *capacity : 64;
    while (new_capacity < needed) new_capacity *= 2;
    data = realloc(data, new_capacity * elem_size);
    if (!data) FATAL("Out of memory");
    *capacity = new_capacity;
    return data;
}

void renderer_draw_light(Renderer* r, const Light* light) {
    if (!r->frame_active) return;
    r->lights = reserve(r->lights, &r->light_capacity, r->light_count + 1, sizeof(Light));
    r->lights[r->light_count++] = *light;
}

/* The model's lights, placed by its nodes (animated ones by the pose). */
static void draw_model_lights(Renderer* r, const Model* model, const ModelPose* pose, Mat4 transform) {
    for (uint32_t i = 0; i < model->light_count; ++i) {
        const ModelLight* ml = &model->lights[i];
        Mat4 node = pose && ml->node != MODEL_NO_NODE ? pose->node_world[ml->node] : ml->transform;
        Mat4 world = mat4_mul(transform, node);
        Light light = ml->light;
        light.position = vec3(MAT4_AT(world, 0, 3), MAT4_AT(world, 1, 3), MAT4_AT(world, 2, 3));
        /* Down -Z; scale doesn't change anything else about a light (glTF spec). */
        Vec3 dir = vec3(-MAT4_AT(world, 0, 2), -MAT4_AT(world, 1, 2), -MAT4_AT(world, 2, 2));
        light.direction = vec3_length(dir) > 0.0f ? vec3_normalize(dir) : vec3(0.0f, 0.0f, -1.0f);
        renderer_draw_light(r, &light);
    }
}

void renderer_create_particles(Renderer* r, const ParticleEmitter* emitter, ParticleSystem* out) {
    particle_system_create(&r->ctx, &r->particles, emitter, out);
}

void renderer_destroy_particles(Renderer* r, ParticleSystem* system) {
    vkDeviceWaitIdle(r->ctx.device); /* frames in flight may still use it */
    particle_system_destroy(&r->ctx, &r->particles, system);
}

void renderer_draw_particles(Renderer* r, ParticleSystem* system) {
    if (!r->frame_active || !system->buffer.handle) return;
    for (uint32_t i = 0; i < r->particle_queue_count; ++i) {
        if (r->particle_queue[i] == system) return; /* once a frame */
    }
    if (r->particle_queue_count < PARTICLE_SYSTEMS_MAX) r->particle_queue[r->particle_queue_count++] = system;
}

void renderer_draw_model_posed(Renderer* r, const Model* model, const ModelPose* pose, Mat4 transform) {
    if (!r->frame_active) return;
    draw_model_lights(r, model, pose, transform);
    if (model->draw_count == 0 || !model->vertex_buffer.handle) return;
    r->queue = reserve(r->queue, &r->queue_capacity, r->queue_count + 1, sizeof(QueuedDraw));
    r->queue[r->queue_count++] = (QueuedDraw){model, pose, transform};
}

void renderer_draw_model(Renderer* r, const Model* model, Mat4 transform) {
    renderer_draw_model_posed(r, model, NULL, transform);
}

static float mat4_determinant3(Mat4 m) {
    Vec3 r0 = {MAT4_AT(m, 0, 0), MAT4_AT(m, 0, 1), MAT4_AT(m, 0, 2)};
    Vec3 r1 = {MAT4_AT(m, 1, 0), MAT4_AT(m, 1, 1), MAT4_AT(m, 1, 2)};
    Vec3 r2 = {MAT4_AT(m, 2, 0), MAT4_AT(m, 2, 1), MAT4_AT(m, 2, 2)};
    return vec3_dot(r0, vec3_cross(r1, r2));
}

/* Whether a material is drawn in a pass. */
static bool draws_in(const Material* m, DrawPass pass) {
    switch (pass) {
        case DRAW_PREPASS:
        case DRAW_OPAQUE: return material_is_solid(m);
        case DRAW_BLENDED:
        case DRAW_OIT: return m->alpha_mode == ALPHA_MODE_BLEND && !m->transmissive;
        case DRAW_TRANSMISSION: return m->transmissive;
    }
    return false;
}

/* How a draw is deformed by the compute pass, if at all. */
typedef struct Deform {
    bool skinned;
    uint32_t weight_count; /* morph targets to apply */
    const float* weights;
} Deform;

static Deform draw_deform(const QueuedDraw* queued, const ModelDraw* draw) {
    Deform d = {0};
    const Model* model = queued->model;
    if (!queued->pose || !model->skin_set) return d;
    const Primitive* prim = &model->primitives[draw->primitive];
    d.skinned = draw->skin >= 0 && prim->first_skin_vertex >= 0;
    d.weight_count = model_draw_weights(model, queued->pose, draw, &d.weights);
    return d;
}

/* Finds last frame's version of queued draw q: the queued draw of the same
 * model that came as many times after the model's first one (the demo
 * draws its cube model many times, each one moving its own way). -1 if
 * there was none: the model is new, or there were fewer of it. */
static int32_t match_previous_queued(const Renderer* r, uint32_t q) {
    const Model* model = r->queue[q].model;
    uint32_t occurrence = 0;
    for (uint32_t i = 0; i < q; ++i) occurrence += r->queue[i].model == model;
    for (uint32_t i = 0; i < r->previous_queue_count; ++i) {
        if (r->previous_queue[i].model != model) continue;
        if (occurrence == 0) return (int32_t)i;
        --occurrence;
    }
    return -1;
}

/* With TAA, fills a draw's previous_* fields from last frame's draw `i` of
 * queued draw `previous` (-1: none, so it stood still). A model's draws come
 * in the same order every frame; checking the primitive guards against a
 * model that was replaced by another at the same address. Posed vertices
 * are only taken from last frame when both frames posed them: then last
 * frame's are still in the other frame in flight's buffer, untouched until
 * that frame's skinning runs again (after this frame's prepass, see
 * record_skinning). */
static void match_previous_draw(Renderer* r, FrameDraw* fd, const Model* model, int32_t previous, uint32_t i,
                                bool posed) {
    fd->previous_world = fd->world;
    fd->previous_vertex_buffer = fd->vertex_buffer;
    fd->previous_vertex_offset = fd->vertex_offset;
    if (previous < 0) return;
    uint32_t index = r->previous_first[previous] + i;
    if (index >= r->previous_draw_count) return;
    const FrameDraw* pd = &r->previous_draws[index];
    if (pd->primitive != fd->primitive) return;
    fd->previous_world = pd->world;
    bool previous_posed = pd->vertex_buffer != model->vertex_buffer.handle;
    if (posed && previous_posed) {
        fd->previous_vertex_buffer = pd->vertex_buffer;
        fd->previous_vertex_offset = pd->vertex_offset;
    }
}

/* Turns the queue into this frame's list of primitives: where each one is,
 * which vertices it uses (posed ones for skinned or morphed primitives),
 * and its bounds. Fills the frame's joint matrices and morph weights, and
 * lists the deformation jobs. */
static void resolve_draws(Renderer* r) {
    /* First count what deformation needs, so its buffers can grow before any is written. */
    uint32_t joint_total = 0, weight_total = 0, posed_total = 0, draw_total = 0;
    for (uint32_t q = 0; q < r->queue_count; ++q) {
        const QueuedDraw* queued = &r->queue[q];
        const Model* model = queued->model;
        draw_total += model->draw_count;
        if (!queued->pose || !model->skin_set) continue;
        joint_total += model->joint_count;
        weight_total += model->weight_count;
        for (uint32_t i = 0; i < model->draw_count; ++i) {
            Deform d = draw_deform(queued, &model->draws[i]);
            if (d.skinned || d.weight_count) posed_total += model->primitives[model->draws[i].primitive].vertex_count;
        }
    }
    r->draws = reserve(r->draws, &r->draw_capacity, draw_total, sizeof(FrameDraw));
    r->skin_jobs = reserve(r->skin_jobs, &r->skin_job_capacity, draw_total, sizeof(FrameSkinJob));
    r->draw_count = r->skin_job_count = 0;
    Mat4* joints = NULL;
    float* weights = NULL;
    VkBuffer posed_buffer = VK_NULL_HANDLE;
    if (posed_total > 0) {
        skinning_begin(&r->ctx, &r->skinning, r->frame_index, joint_total, weight_total, posed_total, &joints,
                       &weights);
        posed_buffer = r->skinning.frames[r->frame_index].vertices.handle;
    }

    uint32_t joint_cursor = 0, weight_cursor = 0, posed_cursor = 0;
    for (uint32_t q = 0; q < r->queue_count; ++q) {
        const QueuedDraw* queued = &r->queue[q];
        const Model* model = queued->model;
        const ModelPose* pose = queued->pose;
        bool deforming = pose && model->skin_set && posed_total > 0;
        uint32_t joint_base = joint_cursor, weight_base = weight_cursor;
        int32_t previous = prepass_extra(r) ? match_previous_queued(r, q) : -1;
        if (deforming) {
            memcpy(joints + joint_cursor, pose->joint_matrices, sizeof(Mat4) * model->joint_count);
            memcpy(weights + weight_cursor, pose->weights, sizeof(float) * model->weight_count);
            joint_cursor += model->joint_count;
            weight_cursor += model->weight_count;
        }

        for (uint32_t i = 0; i < model->draw_count; ++i) {
            const ModelDraw* draw = &model->draws[i];
            const Primitive* prim = &model->primitives[draw->primitive];
            FrameDraw* fd = &r->draws[r->draw_count++];
            fd->primitive = prim;
            fd->material = &model->materials[prim->material];
            fd->vertex_buffer = model->vertex_buffer.handle;
            fd->index_buffer = model->index_buffer.handle;
            fd->vertex_offset = prim->vertex_offset;
            fd->local_min = prim->bounds_min;
            fd->local_max = prim->bounds_max;

            Deform d = deforming ? draw_deform(queued, draw) : (Deform){0};
            if (d.skinned || d.weight_count) {
                r->skin_jobs[r->skin_job_count++] = (FrameSkinJob){
                    .job = {.first_source_vertex = (uint32_t)prim->vertex_offset,
                            .first_skin_vertex = d.skinned ? (uint32_t)prim->first_skin_vertex : 0,
                            .first_joint = d.skinned ? joint_base + model->skins[draw->skin].first_joint : 0,
                            .first_posed_vertex = posed_cursor,
                            .vertex_count = prim->vertex_count,
                            .first_morph_delta = prim->first_morph_delta,
                            .morph_target_count = d.weight_count,
                            .first_weight = d.weight_count ? weight_base + model->nodes[draw->node].first_weight : 0,
                            .skinned = d.skinned ? 1u : 0u},
                    .model_set = model->skin_set,
                };
                fd->vertex_buffer = posed_buffer;
                fd->vertex_offset = (int32_t)posed_cursor;
                posed_cursor += prim->vertex_count;
            }
            if (d.skinned) {
                /* Posed in model space by the joints: only the instance transform remains. */
                fd->world = queued->transform;
                fd->local_min = pose->skin_min[draw->skin];
                fd->local_max = pose->skin_max[draw->skin];
            } else if (pose && draw->node != MODEL_NO_NODE) {
                fd->world = mat4_mul(queued->transform, pose->node_world[draw->node]);
                if (d.weight_count) {
                    model_morphed_bounds(model, prim, d.weights, d.weight_count, &fd->local_min, &fd->local_max);
                }
            } else {
                fd->world = mat4_mul(queued->transform, draw->transform);
            }
            fd->mirrored = mat4_determinant3(fd->world) < 0.0f;
            fd->deformed = d.skinned || d.weight_count;
            aabb_transform(fd->world, fd->local_min, fd->local_max, &fd->world_min, &fd->world_max);
            if (prepass_extra(r)) match_previous_draw(r, fd, model, previous, i, d.skinned || d.weight_count);
        }
    }
}

/* With TAA, keeps this frame's queue and draws as last frame's for the
 * next one (by swapping the arrays: nothing is copied but the first draw
 * of each queued draw). Without, forgets them: turning TAA on starts from
 * no history. */
static void keep_previous_draws(Renderer* r) {
    if (!prepass_extra(r)) {
        r->previous_queue_count = r->previous_draw_count = 0;
        return;
    }
    QueuedDraw* queue = r->previous_queue;
    uint32_t queue_capacity = r->previous_queue_capacity;
    r->previous_queue = r->queue;
    r->previous_queue_capacity = r->queue_capacity;
    r->previous_queue_count = r->queue_count;
    r->queue = queue;
    r->queue_capacity = queue_capacity;
    r->queue_count = 0;

    FrameDraw* draws = r->previous_draws;
    uint32_t draw_capacity = r->previous_draw_capacity;
    r->previous_draws = r->draws;
    r->previous_draw_capacity = r->draw_capacity;
    r->previous_draw_count = r->draw_count;
    r->draws = draws;
    r->draw_capacity = draw_capacity;
    r->draw_count = 0;

    r->previous_first = reserve(r->previous_first, &r->previous_first_capacity, r->previous_queue_count,
                                sizeof(uint32_t));
    uint32_t first = 0;
    for (uint32_t q = 0; q < r->previous_queue_count; ++q) {
        r->previous_first[q] = first;
        first += r->previous_queue[q].model->draw_count;
    }
}

/* Below this illuminance a light is negligible: where a light without a
 * range of its own ends. (The sun is about 3.5, a lit room's walls ~0.1.) */
#define LIGHT_CUTOFF 0.01f

/* The brightest channel of a light's colour times its intensity. */
static float light_peak(const Light* l) {
    Vec3 color = vec3_scale(l->color, l->intensity);
    return fmaxf(color.x, fmaxf(color.y, color.z));
}

/* How far a point or spot light reaches. */
static float light_range(const Light* l) { return l->range > 0.0f ? l->range : sqrtf(light_peak(l) / LIGHT_CUTOFF); }

/* Whether a point or spot light can reach anything in view: its light stays
 * within `range` of it, so check that cube against the view. */
static bool light_in_view(const Renderer* r, const Light* l) {
    float range = light_range(l);
    Vec3 reach = vec3(range, range, range);
    return box_visible(r->frustum, vec3_sub(l->position, reach), vec3_add(l->position, reach));
}

/* A spot light wider than this is shadowed like a point light, in six
 * layers: one perspective view can't cover a cone that wide well. */
#define WIDE_SPOT_RADIANS 1.0f

/* Shares the local shadow layers out among this frame's lights: the most
 * important first (bright and near the camera, as seen from where the
 * camera is), while layers last. A light that doesn't fit is skipped, but a
 * spot after it may still fit. */
static void assign_local_shadows(Renderer* r, LocalShadows* out) {
    memset(out, 0, sizeof(*out));
    if (!r->shadows.local_size) return;
    Vec3 eye = r->frame_camera.position;
    uint32_t free_layers = LOCAL_SHADOW_LAYERS;
    /* At most one pick per layer, so this stays cheap however many lights there are. */
    bool taken_any = true;
    for (uint32_t pick = 0; pick < LOCAL_SHADOW_LAYERS && free_layers > 0 && taken_any; ++pick) {
        taken_any = false;
        float best_score = 0.0f;
        uint32_t best = 0;
        for (uint32_t i = 0; i < r->light_count; ++i) {
            const Light* l = &r->lights[i];
            if (l->type == LIGHT_DIRECTIONAL || l->no_shadow || light_peak(l) <= 0.0f) continue;
            bool point = l->type == LIGHT_POINT || l->outer_cone > WIDE_SPOT_RADIANS;
            uint32_t cost = point ? LOCAL_SHADOW_POINT_FACES : 1;
            if (cost > free_layers) continue;
            bool already = false;
            for (uint32_t k = 0; k < out->light_count && !already; ++k) already = out->light_index[k] == i;
            if (already || !light_in_view(r, l)) continue;
            /* How bright it is at the camera, roughly: what you notice. */
            Vec3 to_eye = vec3_sub(eye, l->position);
            float score = light_peak(l) / (1.0f + vec3_dot(to_eye, to_eye));
            if (score > best_score) {
                best_score = score;
                best = i;
                taken_any = true;
            }
        }
        if (!taken_any) break;
        const Light* l = &r->lights[best];
        bool point = l->type == LIGHT_POINT || l->outer_cone > WIDE_SPOT_RADIANS;
        uint32_t first = LOCAL_SHADOW_LAYERS - free_layers;
        shadow_local_layers(&r->shadows, out, best, first, point, l->position, l->direction, l->outer_cone,
                            light_range(l));
        free_layers -= point ? LOCAL_SHADOW_POINT_FACES : 1;
    }
}

/* Writes this frame's lights that can reach anything in view into the
 * frame's light buffer, in the form the shader wants, followed by the
 * clusters of the view `scene` describes (see light_clusters.h); returns
 * how many lights. */
static uint32_t upload_lights(Renderer* r, FrameData* f, const LocalShadows* local, SceneData* scene) {
    GpuLight* out = f->light_buffer.mapped;
    uint32_t count = 0;
    for (uint32_t i = 0; i < r->light_count; ++i) {
        const Light* l = &r->lights[i];
        Vec3 color = vec3_scale(l->color, l->intensity);
        float peak = light_peak(l);
        if (peak <= 0.0f) continue;
        float range = 0.0f;
        if (l->type != LIGHT_DIRECTIONAL) {
            if (!light_in_view(r, l)) continue;
            range = light_range(l);
        }
        Vec4 shadow = vec4(-1.0f, 0.0f, 0.0f, 0.0f);
        for (uint32_t k = 0; k < local->light_count; ++k) {
            if (local->light_index[k] != i) continue;
            shadow = vec4((float)local->first_layer[k], local->texel_scale[k], local->cube[k] ? 1.0f : 0.0f, 0.0f);
        }
        if (count == MAX_LIGHTS) {
            static bool warned;
            if (!warned) LOG_WARN("More than %d lights in view; ignoring the rest", MAX_LIGHTS);
            warned = true;
            break;
        }
        /* glTF's spot falloff: cos(angle to axis) * scale + offset, clamped, then squared. */
        float cos_outer = cosf(l->outer_cone), cos_inner = cosf(l->inner_cone);
        float scale = 1.0f / fmaxf(cos_inner - cos_outer, 1e-3f);
        out[count++] = (GpuLight){
            .position_range = vec4_from_vec3(l->position, range),
            .direction_type = vec4_from_vec3(vec3_length(l->direction) > 0.0f ? vec3_normalize(l->direction)
                                                                              : vec3(0.0f, -1.0f, 0.0f),
                                             (float)l->type),
            .color = vec4_from_vec3(color, 0.0f),
            .spot = l->type == LIGHT_SPOT ? vec4(scale, -cos_outer * scale, 0.0f, 0.0f) : vec4(0.0f, 1.0f, 0.0f, 0.0f),
            .shadow = shadow,
        };
        r->cluster_lights[count - 1] = (ClusterLight){
            .center = l->position,
            .radius = range,
            .everywhere = l->type == LIGHT_DIRECTIONAL,
        };
    }

    /* The clusters, for this frame's camera and the picture's size. */
    const Camera* camera = &r->frame_camera;
    ClusterView view = {.view = scene->view, .view_proj = scene->view_proj, .near_z = camera->near_z,
                        .far_z = camera->far_z};
    uint32_t* words = (uint32_t*)((char*)f->light_buffer.mapped + sizeof(GpuLight) * MAX_LIGHTS);
    light_clusters_build(&r->clusters, &view, r->cluster_lights, count, words);
    if (r->clusters.dropped > 0) {
        static bool warned;
        if (!warned) LOG_WARN("Light clusters full: %u entries dropped", r->clusters.dropped);
        warned = true;
    }
    float slices = (float)CLUSTER_Z / logf(camera->far_z / camera->near_z);
    scene->clusters = vec4(1.0f / (float)r->render_extent.width, 1.0f / (float)r->render_extent.height, slices,
                           -logf(camera->near_z) * slices);
    return count;
}

static void record_skinning(Renderer* r, VkCommandBuffer cmd) {
    if (r->skin_job_count == 0) return;
    /* With TAA, last frame's prepass read this frame's posed vertices buffer
     * (as its frame before: see match_previous_draw), and may still be
     * running: wait for it before overwriting them. */
    if (prepass_extra(r)) {
        gpu_memory_barrier(cmd, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0);
    }
    for (uint32_t i = 0; i < r->skin_job_count; ++i) {
        skinning_dispatch(&r->skinning, cmd, r->frame_index, r->skin_jobs[i].model_set, &r->skin_jobs[i].job);
    }
    skinning_end(cmd);
}

typedef struct SortedDraw {
    float key;
    uint32_t index;
} SortedDraw;

/* Farthest first; ties keep submission order so the result doesn't flicker. */
static int compare_back_to_front(const void* a, const void* b) {
    const SortedDraw* x = a;
    const SortedDraw* y = b;
    if (x->key != y->key) return x->key < y->key ? 1 : -1;
    return x->index < y->index ? -1 : (x->index > y->index);
}

/* Draws this frame's opaque (and alpha-masked) primitives, for the prepass
 * or the lighting pass, or its blended primitives, or its transmissive ones.
 * Blended primitives don't write depth, so each must be blended over
 * everything behind it: they are drawn farthest first, by the distance from
 * the camera to their bounds' centre. Sorting whole primitives can't untangle
 * ones that overlap each other in depth; that is what OIT is for (DRAW_OIT,
 * the same primitives into its targets, where order doesn't matter).
 * Transmissive primitives are sorted the same way. */
/* Records a pass's draws. While occlusion culling is on (frame_occlusion),
 * each is an indirect draw of its `command` (the prepass's phase A or B, or
 * FINAL), whose instance count the GPU has set to 0 if it's hidden. */
static void draw_queue_pass(Renderer* r, VkCommandBuffer cmd, DrawPass pass, OcclusionCommand command) {
    VkBuffer indirect = r->frame_occlusion ? r->occlusion.frames[r->frame_index].commands.handle : VK_NULL_HANDLE;
    /* The prepass and transmission have one pipeline; the others pick the
     * mesh shader variant per draw (below). */
    bool velocity = pass == DRAW_PREPASS && prepass_extra(r);
    const Pipeline* fixed = velocity                    ? prepass_extra_pipeline(r)
                            : pass == DRAW_PREPASS      ? &r->prepass_pipeline
                            : pass == DRAW_TRANSMISSION ? &r->transmission_pipeline
                                                        : NULL;
    VkPipeline bound_pipeline = VK_NULL_HANDLE;
    VkBuffer bound_vertices = VK_NULL_HANDLE, bound_indices = VK_NULL_HANDLE;
    const Material* bound_material = NULL;

    /* Gather the visible draws of this pass. */
    r->sorted = reserve(r->sorted, &r->sorted_capacity, r->draw_count, sizeof(SortedDraw));
    SortedDraw* sorted = r->sorted;
    uint32_t count = 0;
    Vec3 eye = r->frame_camera.position;
    for (uint32_t i = 0; i < r->draw_count; ++i) {
        const FrameDraw* fd = &r->draws[i];
        if (!draws_in(fd->material, pass)) continue;
        if (pass != DRAW_PREPASS) ++r->stats_total;
        if (!box_visible(r->frustum, fd->world_min, fd->world_max)) continue;
        if (pass != DRAW_PREPASS) ++r->stats_drawn;
        Vec3 to_center = vec3_sub(vec3_scale(vec3_add(fd->world_min, fd->world_max), 0.5f), eye);
        sorted[count++] = (SortedDraw){.key = vec3_dot(to_center, to_center), .index = i};
    }
    if (pass == DRAW_BLENDED || pass == DRAW_TRANSMISSION) {
        qsort(sorted, count, sizeof(SortedDraw), compare_back_to_front);
    }

    for (uint32_t n = 0; n < count; ++n) {
        const FrameDraw* fd = &r->draws[sorted[n].index];
        const Material* mat = fd->material;

        /* The variants' layouts are all alike (compatible, in Vulkan's
         * words), so bound descriptor sets survive a switch. */
        const Pipeline* pipeline =
            fixed ? fixed
                  : mesh_pipeline(r, pass, (mat->extensions ? MESH_VARIANT_EXTENSIONS : 0u) | r->frame_mesh_variant);
        VkPipeline variant = pipeline_face_variant(pipeline, mat->double_sided, fd->mirrored);
        if (variant != bound_pipeline) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, variant);
            bound_pipeline = variant;
        }
        if (velocity) {
            /* Two vertex buffers, each from its own first vertex: this
             * frame's and last frame's posed vertices of a skinned mesh are
             * at different places. A draw's vertex offset would move both,
             * so the binding offsets do it (and the draw's is 0, below). */
            VkBuffer buffers[2] = {fd->vertex_buffer, fd->previous_vertex_buffer};
            VkDeviceSize offsets[2] = {(VkDeviceSize)fd->vertex_offset * sizeof(Vertex),
                                       (VkDeviceSize)fd->previous_vertex_offset * sizeof(Vertex)};
            vkCmdBindVertexBuffers(cmd, 0, 2, buffers, offsets);
        } else if (fd->vertex_buffer != bound_vertices) {
            VkDeviceSize offset = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &fd->vertex_buffer, &offset);
            bound_vertices = fd->vertex_buffer;
        }
        if (fd->index_buffer != bound_indices) {
            vkCmdBindIndexBuffer(cmd, fd->index_buffer, 0, VK_INDEX_TYPE_UINT32);
            bound_indices = fd->index_buffer;
        }
        if (mat != bound_material) {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->layout, 1, 1, &mat->set, 0, NULL);
            bound_material = mat;
        }

        if (velocity) {
            MeshVelocityPushConstants pc = {
                .model = fd->world,
                .previous = mat4_mul(r->velocity_previous_view_proj, fd->previous_world),
            };
            vkCmdPushConstants(cmd, pipeline->layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), &pc);
            if (indirect) {
                /* The velocity variant of the phase's command: vertex offset 0. */
                vkCmdDrawIndexedIndirect(cmd, indirect, occlusion_command_offset(sorted[n].index, (OcclusionCommand)(command + 1)), 1,
                                         sizeof(VkDrawIndexedIndirectCommand));
            } else {
                vkCmdDrawIndexed(cmd, fd->primitive->index_count, 1, fd->primitive->first_index, 0, 0);
            }
            continue;
        }
        MeshPushConstants pc = {.model = fd->world, .normal_matrix = mat4_normal_matrix(fd->world)};
        MAT4_AT(pc.normal_matrix, 3, 3) = fd->mirrored ? -1.0f : 1.0f;
        vkCmdPushConstants(cmd, pipeline->layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), &pc);
        if (indirect) {
            vkCmdDrawIndexedIndirect(cmd, indirect, occlusion_command_offset(sorted[n].index, command), 1,
                                     sizeof(VkDrawIndexedIndirectCommand));
        } else {
            vkCmdDrawIndexed(cmd, fd->primitive->index_count, 1, fd->primitive->first_index, fd->vertex_offset, 0);
        }
    }
}

static void set_viewport(VkCommandBuffer cmd, VkExtent2D extent) {
    VkViewport viewport = {.width = (float)extent.width, .height = (float)extent.height, .maxDepth = 1.0f};
    VkRect2D scissor = {{0, 0}, extent};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
}

static const VkPipelineStageFlags k_depth_stages =
    VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;

/* Begins the prepass's render pass: clearing its targets, or with `load`,
 * keeping what's in them. */
static void begin_prepass(Renderer* r, VkCommandBuffer cmd, bool load) {
    FrameData* f = &r->frames[r->frame_index];
    VkClearValue normal_clear = {.color = {{0.5f, 0.5f, 1.0f, 1.0f}}}; /* a normal facing the camera */
    VkClearValue depth_clear = {.depthStencil = {1.0f, 0}};
    if (prepass_extra(r)) {
        /* No motion, no reflectance (the sky). */
        VkClearValue zero = {.color = {{0.0f, 0.0f, 0.0f, 0.0f}}};
        VkClearValue clears[5] = {normal_clear, zero, zero, zero, depth_clear};
        render_pass_begin(cmd, load ? r->prepass_extra_load_pass : r->prepass_extra_pass, r->prepass_extra_framebuffer,
                          r->render_extent, load ? NULL : clears, load ? 0 : (uint32_t)ARRAY_COUNT(clears));
    } else {
        VkClearValue clears[2] = {normal_clear, depth_clear};
        render_pass_begin(cmd, load ? r->prepass_load_pass : r->prepass_pass, r->prepass_framebuffer, r->render_extent,
                          load ? NULL : clears, load ? 0 : 2);
    }
    set_viewport(cmd, r->render_extent);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->prepass_pipeline.layout, 0, 1, &f->scene_set, 0,
                            NULL);
}

/* Occlusion culling's second phase (see occlusion.h), between the prepass's
 * two halves: the pyramid of the depth the first half drew, the second test,
 * and the targets back to being drawn into, keeping what they hold. */
static void record_occlusion_second_phase(Renderer* r, VkCommandBuffer cmd) {
    GpuImage* depth = &r->depth;
    image_barrier(cmd, depth->handle, depth_aspect(depth->format), k_depth_stages,
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                  VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    occlusion_record_pyramid(cmd, &r->occlusion);
    occlusion_record_cull(cmd, &r->occlusion, r->frame_index, r->occlusion_view_proj, 1);
    image_barrier(cmd, depth->handle, depth_aspect(depth->format), VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0,
                  k_depth_stages,
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                  VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    /* The colour targets stay attachments: the second half loads what the
     * first stored. */
    gpu_memory_barrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                       VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
}

/* Depth prepass: depth and view-space normals of every opaque surface. */
static void record_prepass(Renderer* r, VkCommandBuffer cmd) {
    GpuImage* depth = &r->depth;

    /* Occlusion culling's first phase reads last frame's depth, which the
     * barrier below throws away. */
    if (r->frame_occlusion) {
        occlusion_record_pyramid(cmd, &r->occlusion);
        occlusion_record_cull(cmd, &r->occlusion, r->frame_index, r->occlusion_previous_view_proj, 0);
    }

    /* Both targets are shared by the frames in flight: wait for the previous
     * frame to finish reading them, then discard their contents. */
    image_barrier(cmd, depth->handle, depth_aspect(depth->format),
                  k_depth_stages | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, k_depth_stages,
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                  VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    image_barrier(cmd, r->normal_target.handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                  0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

    /* With TAA or SSR, motion vectors and reflectance too (shared like the
     * others; TAA's resolve and SSR read them last frame). */
    bool extra = prepass_extra(r);
    GpuImage* extra_targets[3] = {&r->velocity_target, &r->surface_target, &r->environment_target};
    for (uint32_t i = 0; extra && i < ARRAY_COUNT(extra_targets); ++i) {
        image_barrier(cmd, extra_targets[i]->handle, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    }

    begin_prepass(r, cmd, false);
    draw_queue_pass(r, cmd, DRAW_PREPASS, OCCLUSION_COMMAND_A);
    vkCmdEndRenderPass(cmd);
    if (r->frame_occlusion) {
        record_occlusion_second_phase(r, cmd);
        begin_prepass(r, cmd, true);
        draw_queue_pass(r, cmd, DRAW_PREPASS, OCCLUSION_COMMAND_B);
        vkCmdEndRenderPass(cmd);
    }
    r->depth_history = true;

    /* From here on depth is only read: by SSAO, the fog and the particles'
     * simulation, by the depth tests, and by the particles' fragment shader
     * (soft particles), which can sample it while it is the depth attachment
     * because nothing writes it. */
    image_barrier(cmd, depth->handle, depth_aspect(depth->format), k_depth_stages,
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                  k_depth_stages | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT,
                  VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
    image_barrier(cmd, r->normal_target.handle, VK_IMAGE_ASPECT_COLOR_BIT,
                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    for (uint32_t i = 0; extra && i < ARRAY_COUNT(extra_targets); ++i) {
        image_barrier(cmd, extra_targets[i]->handle, VK_IMAGE_ASPECT_COLOR_BIT,
                      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
}

/* Whether any primitive of a pass is in view. */
static bool pass_in_view(const Renderer* r, DrawPass pass) {
    for (uint32_t i = 0; i < r->draw_count; ++i) {
        const FrameDraw* fd = &r->draws[i];
        if (draws_in(fd->material, pass) && box_visible(r->frustum, fd->world_min, fd->world_max)) return true;
    }
    return false;
}

/* OIT accumulation: every transparent primitive in view and the particles,
 * in any order, into the OIT targets, tested against the prepass's depth
 * (see oit.h). */
static void record_oit_pass(Renderer* r, VkCommandBuffer cmd) {
    FrameData* f = &r->frames[r->frame_index];
    GpuImage* depth = &r->depth;
    oit_begin(&r->oit, cmd, r->render_extent);
    set_viewport(cmd, r->render_extent);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->oit_pipeline[MESH_VARIANT_ALL].layout, 0, 1, &f->scene_set, 0,
                            NULL);
    draw_queue_pass(r, cmd, DRAW_OIT, OCCLUSION_COMMAND_FINAL);
    /* A time stamp inside the pass splits the surfaces' time from the
     * particles'. On a phone's tiled GPU it is only roughly right: the pass
     * runs a tile at a time, both parts in each, so the split is where the
     * GPU happened to be when it wrote the stamp. */
    write_timestamp(r, f, GPU_TIMER_OIT);
    particles_draw(&r->particles, cmd, f->scene_set, r->particle_queue, r->particle_queue_count, true,
                   r->particle_density);
    oit_end(&r->oit, cmd);
    /* The pass stores depth, which counts as a write: finish it before the
     * lighting pass tests against depth. */
    image_barrier(cmd, depth->handle, depth_aspect(depth->format), VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, k_depth_stages,
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                  VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
}

/* Lighting pass: sky, then the queued models, into the HDR target. With
 * `oit`, the transparent ones and the particles are already in the OIT
 * targets: composite them.
 * With `fog`, the fog goes over everything. */
static void record_lighting_pass(Renderer* r, VkCommandBuffer cmd, bool oit, bool fog) {
    FrameData* f = &r->frames[r->frame_index];

    /* The previous frame's bloom and tone mapping may still be reading it. */
    image_barrier(cmd, r->hdr_target.handle, VK_IMAGE_ASPECT_COLOR_BIT,
                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                  0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);

    render_pass_begin(cmd, r->lighting_pass, r->lighting_framebuffer, r->render_extent, NULL, 0);
    set_viewport(cmd, r->render_extent);

    /* All mesh and sky pipelines have compatible layouts, so set 0 stays
     * bound when switching between them. */
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->skybox_pipeline.handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->skybox_pipeline.layout, 0, 1, &f->scene_set, 0,
                            NULL);
    /* The sky goes first and fills the whole screen, so blended surfaces
     * drawn later have something to blend over. */
    vkCmdDraw(cmd, 3, 1, 0, 0);

    draw_queue_pass(r, cmd, DRAW_OPAQUE, OCCLUSION_COMMAND_FINAL);
    if (oit) {
        oit_composite(&r->oit, cmd);
    } else {
        draw_queue_pass(r, cmd, DRAW_BLENDED, OCCLUSION_COMMAND_FINAL);
        /* Unsorted: wrong where they overlap, but without OIT that's the
         * price of not sorting thousands of particles every frame. */
        particles_draw(&r->particles, cmd, f->scene_set, r->particle_queue, r->particle_queue_count, false,
                       r->particle_density);
    }
    /* Over transparent surfaces too, though the fog was measured to the
     * opaque surface behind them: close enough, as fog changes slowly. */
    if (fog) fog_composite(&r->fog, cmd);
    vkCmdEndRenderPass(cmd);
}

/* Transmission pass: the transmissive surfaces in view, over a copy of the
 * lighting pass's picture (see transmission.h). */
static void record_transmission_pass(Renderer* r, VkCommandBuffer cmd) {
    FrameData* f = &r->frames[r->frame_index];
    GpuImage* depth = &r->depth;
    /* This pass writes depth (see transmission.c), after the lighting pass's
     * store, which counts as a write too. */
    const VkAccessFlags depth_access =
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    image_barrier(cmd, depth->handle, depth_aspect(depth->format), VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, k_depth_stages, depth_access,
                  VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    transmission_begin(&r->transmission, cmd, r->hdr_target.handle, r->render_extent);
    set_viewport(cmd, r->render_extent);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->transmission_pipeline.layout, 0, 1,
                            &f->scene_set, 0, NULL);
    draw_queue_pass(r, cmd, DRAW_TRANSMISSION, OCCLUSION_COMMAND_FINAL);
    transmission_end(&r->transmission, cmd);
    /* Back to the layout everything after reads it in (finish_lighting
     * makes the writes visible). */
    image_barrier(cmd, depth->handle, depth_aspect(depth->format), k_depth_stages, depth_access,
                  VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, depth_access,
                  VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
}

/* After the lighting pass (and the transmission pass, if any): the picture
 * and depth go to the compute and fragment shaders that read them. */
static void finish_lighting(Renderer* r, VkCommandBuffer cmd) {
    GpuImage* depth = &r->depth;
    /* The passes store depth (see create_pipelines), which counts as a write:
     * finish it before auto exposure's compute shader reads depth. */
    image_barrier(cmd, depth->handle, depth_aspect(depth->format), VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                  VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                  VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                  VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);

    image_barrier(cmd, r->hdr_target.handle, VK_IMAGE_ASPECT_COLOR_BIT,
                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

/* World-space box around everything drawn this frame. */
static bool frame_bounds(const Renderer* r, Vec3* out_min, Vec3* out_max) {
    for (uint32_t i = 0; i < r->draw_count; ++i) {
        Vec3 lo = r->draws[i].world_min, hi = r->draws[i].world_max;
        if (i == 0) {
            *out_min = lo;
            *out_max = hi;
        } else {
            *out_min = vec3(fminf(out_min->x, lo.x), fminf(out_min->y, lo.y), fminf(out_min->z, lo.z));
            *out_max = vec3(fmaxf(out_max->x, hi.x), fmaxf(out_max->y, hi.y), fmaxf(out_max->z, hi.z));
        }
    }
    return r->draw_count > 0;
}

_Static_assert(OCCLUSION_FRAMES == FRAMES_IN_FLIGHT, "occlusion culling keeps buffers per frame in flight");

/* Hands this frame's draws to occlusion culling, and decides whether it
 * culls: it needs last frame's depth. */
static void prepare_occlusion(Renderer* r) {
    r->frame_occlusion = r->use_occlusion && r->depth_history && r->draw_count > 0;
    r->occlusion_draws = reserve(r->occlusion_draws, &r->occlusion_draw_capacity, r->draw_count, sizeof(OcclusionDraw));
    for (uint32_t i = 0; i < r->draw_count; ++i) {
        const FrameDraw* fd = &r->draws[i];
        r->occlusion_draws[i] = (OcclusionDraw){
            .world_min = fd->world_min,
            .world_max = fd->world_max,
            .index_count = fd->primitive->index_count,
            .first_index = fd->primitive->first_index,
            .vertex_offset = fd->vertex_offset,
            .in_view = box_visible(r->frustum, fd->world_min, fd->world_max),
        };
    }
    r->stats_occluded = occlusion_prepare(&r->ctx, &r->occlusion, r->frame_index, r->occlusion_draws, r->draw_count,
                                          r->frame_occlusion);
}

/* Moves on the background compression of the textures of the models drawn
 * this frame (texture_job_step), within one frame's budget, and points the
 * materials at the textures that are done. Returns whether any of them is
 * still RGBA8. */
static bool step_texture_jobs(Renderer* r, FrameData* f) {
    VkCommandBuffer cmd = f->cmd;
    uint64_t budget = r->texture_budget, finished = r->frame_serial - FRAMES_IN_FLIGHT;
    bool pending = false, swapped = false;
    for (uint32_t i = 0; i < r->queue_count; ++i) {
        const Model* model = r->queue[i].model;
        for (uint32_t t = 0; t < model->texture_count; ++t) {
            Texture* tex = &model->textures[t];
            if (!tex->job) continue;
            if (texture_job_step(&r->ctx, cmd, tex, r->frame_serial, finished, &budget)) {
                model_texture_replaced(r, model, t, r->frame_serial);
                swapped = true;
            }
            pending = pending || texture_job_pending(tex);
        }
    }
    /* Shadow layers kept from earlier frames drew alpha-tested casters with
     * the old textures. */
    if (swapped) renderer_forget_cached_shadows(r);
    f->texture_texels = r->texture_budget - budget;
    return pending;
}

void renderer_end_frame(Renderer* r) {
    if (!r->frame_active) return;
    r->frame_active = false;

    GpuContext* ctx = &r->ctx;
    FrameData* f = &r->frames[r->frame_index];
    VkSemaphore render_finished = r->swapchain.render_finished[r->image_index];
    const Lighting* lighting = &r->frame_lighting;

    /* Shader variants the worker thread finished since the last frame are
     * used from this one on. */
    if (pipeline_poll(ctx) > 0) {
        LOG_INFO("Pipelines: %u made in %.2f s (some in the background)", ctx->pipelines_built, ctx->pipeline_seconds);
    }
    resolve_draws(r);

    /* Fit the shadow cascades to this frame's view and everything drawn. */
    Vec3 scene_min = {0}, scene_max = {0};
    bool has_bounds = frame_bounds(r, &scene_min, &scene_max);
    bool shadows_on = lighting->shadow_distance > 0.0f && lighting->sun_intensity > 0.0f && has_bounds;
    ShadowCascades cascades;
    shadow_compute_cascades(&r->shadows, &r->frame_camera, renderer_aspect_ratio(r), lighting->sun_direction,
                            lighting->shadow_distance > 0.0f ? lighting->shadow_distance : r->frame_camera.far_z,
                            has_bounds, scene_min, scene_max, &cascades);

    SceneData scene = build_scene_data(r, &r->frame_camera, lighting, renderer_aspect_ratio(r), &cascades, shadows_on);
    frustum_planes(scene.view_proj, r->frustum);
    /* TAA: everything drawn this frame lands a fraction of a pixel off;
     * the resolve needs the matrix without that. */
    Mat4 unjittered_view_proj = scene.view_proj;
    r->occlusion_view_proj = unjittered_view_proj;
    /* Without TAA, the motion vectors (written with SSR) go unused: any
     * matrix will do. */
    r->velocity_previous_view_proj = scene.view_proj;
    if (r->use_taa) {
        scene.view_proj = taa_jitter(&r->taa, scene.view_proj, r->render_extent);
        r->velocity_previous_view_proj = taa_previous_view_proj(&r->taa, unjittered_view_proj);
    }
    LocalShadows local;
    assign_local_shadows(r, &local);
    for (uint32_t i = 0; i < local.layer_count; ++i) scene.local_shadow_view_proj[i] = local.view_proj[i];
    /* The mesh shader variant leaves out what this frame doesn't use. */
    r->frame_mesh_variant = (probes_in_use(&r->probes) ? MESH_VARIANT_PROBES : 0u) |
                            (local.layer_count > 0 ? MESH_VARIANT_LIGHT_SHADOWS : 0u);
    scene.local_shadow = vec4(1.0f / (float)(r->shadows.local_size ? r->shadows.local_size : 1), 0.0f, 0.0f, 0.0f);
    /* OIT weights measure depth in units of how far the scene reaches: from
     * the camera to the far side of everything drawn. */
    float reach = 100.0f;
    if (has_bounds) {
        Vec3 center = vec3_scale(vec3_add(scene_min, scene_max), 0.5f);
        reach = vec3_length(vec3_sub(center, r->frame_camera.position)) +
                0.5f * vec3_length(vec3_sub(scene_max, scene_min));
    }
    scene.oit = vec4(1.0f / fmaxf(reach, 1e-3f), 0.0f, 0.0f, 0.0f);
    r->stats_lights = upload_lights(r, f, &local, &scene);
    scene.light_info = vec4((float)r->stats_lights, 0.0f, 0.0f, 0.0f);
    memcpy(f->scene_buffer.mapped, &scene, sizeof(scene));
    prepare_occlusion(r);

    VK_CHECK(vkResetCommandPool(ctx->device, f->command_pool, 0));
    VkCommandBufferBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    VK_CHECK(vkBeginCommandBuffer(f->cmd, &begin));
    write_timestamp(r, f, -1);
    bool textures_pending = step_texture_jobs(r, f);
    write_timestamp(r, f, GPU_TIMER_TEXTURES);

    /* Light probes: this frame's share of a bake, if one is under way. They
     * wait for the textures to be final, or the bake would see some
     * textures RGBA8 and others compressed. */
    uint32_t probe_batch =
        probes_begin_frame(&r->probes, lighting->sun_direction, vec3(scene.sun_color.x, scene.sun_color.y,
                                                                     scene.sun_color.z),
                           lighting->environment_intensity, r->environment_version, has_bounds, scene_min, scene_max,
                           textures_pending);
    bind_probe_grids(r, f);
    if (probe_batch > 0) {
        SceneData bake = build_probe_scene_data(&scene, &r->probes);
        memcpy(f->probe_scene_buffer.mapped, &bake, sizeof(bake));
    }
    r->stats_drawn = r->stats_total = 0;

    probes_prepare(&r->probes, f->cmd);
    record_skinning(r, f->cmd);
    shadow_record(r, f->cmd, &cascades, shadows_on);
    shadow_record_local(r, f->cmd, &local);
    write_timestamp(r, f, GPU_TIMER_SHADOWS);
    if (probe_batch > 0) probes_record(r, &r->probes, f->cmd, r->frame_index, f->probe_set, probe_batch);
    write_timestamp(r, f, GPU_TIMER_PROBES);
    record_prepass(r, f->cmd);
    write_timestamp(r, f, GPU_TIMER_PREPASS);
    ssao_record(&r->ssao, f->cmd, f->scene_set, lighting->ao_radius > 0.0f || r->show_ao, r->ssao_lean);
    write_timestamp(r, f, GPU_TIMER_SSAO);
    /* Particles move by the time since the last frame, but no more than a
     * tenth of a second: after a hitch (or a frame not drawn) they carry on
     * rather than jump. */
    double now = window_time();
    float dt = r->last_frame_time > 0.0 ? (float)(now - r->last_frame_time) : 0.0f;
    r->last_frame_time = now;
    if (r->particle_queue_count > 0) {
        particles_simulate(&r->particles, f->cmd, f->scene_set, r->particle_queue, r->particle_queue_count,
                           fminf(dt, 0.1f), r->particle_density);
    }
    write_timestamp(r, f, GPU_TIMER_PARTICLES);
    bool fog = lighting->fog_density > 0.0f && r->fog_steps > 0;
    if (fog) fog_record(&r->fog, f->cmd, f->scene_set, r->fog_light_shadows);
    write_timestamp(r, f, GPU_TIMER_FOG);
    /* With nothing transparent in view, OIT would only cost a clear and a
     * full-screen pass: skip it. */
    bool oit = r->use_oit && (pass_in_view(r, DRAW_OIT) || r->particle_queue_count > 0);
    if (oit) {
        record_oit_pass(r, f->cmd);
    } else {
        write_timestamp(r, f, GPU_TIMER_OIT);
    }
    write_timestamp(r, f, GPU_TIMER_OIT_PARTICLES);
    record_lighting_pass(r, f->cmd, oit, fog);
    if (pass_in_view(r, DRAW_TRANSMISSION)) record_transmission_pass(r, f->cmd);
    finish_lighting(r, f->cmd);
    write_timestamp(r, f, GPU_TIMER_LIGHTING);
    if (r->use_ssr) ssr_record(&r->ssr, f->cmd, f->scene_set);
    write_timestamp(r, f, GPU_TIMER_SSR);
    if (r->use_taa) taa_record(&r->taa, f->cmd, unjittered_view_proj);
    write_timestamp(r, f, GPU_TIMER_TAA);
    PostFxSettings post = {
        .exposure = lighting->exposure,
        .auto_exposure = lighting->auto_exposure,
        .frame = r->frame_index,
        .dt = dt < 0.25f ? dt : 0.25f, /* after a hitch, adapt no faster than at 4 fps */
        .bloom_strength = lighting->bloom_strength,
        .fxaa = r->fxaa && !r->use_taa, /* TAA already smooths edges */
        .show_ao = r->show_ao,
        .step_done = postfx_step_done,
        .step_user = r,
    };
    f->measured_exposure = post.auto_exposure && !post.show_ao;
    postfx_record(&r->postfx, f->cmd, r->swapchain.images[r->image_index], r->image_index, r->post_extent,
                  r->swapchain.extent, &post);
    /* The final pass is still open: the overlay goes over the picture. */
    overlay_record(&r->overlay, f->cmd, r->frame_index, r->swapchain.extent, pre_rotation(r));
    vkCmdEndRenderPass(f->cmd);
    write_timestamp(r, f, GPU_TIMER_FINAL);

    image_barrier(f->cmd, r->swapchain.images[r->image_index], VK_IMAGE_ASPECT_COLOR_BIT,
                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, 0,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    VK_CHECK(vkEndCommandBuffer(f->cmd));

    /* Don't write to the swapchain image until it has actually been acquired. */
    /* The wait applies from colour attachment output on: earlier work (the
     * prepass, shadows, compute) can start before the image is acquired. The
     * signal happens once every command in the batch has finished. */
    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &f->image_available,
        .pWaitDstStageMask = &wait_stage,
        .commandBufferCount = 1,
        .pCommandBuffers = &f->cmd,
        .signalSemaphoreCount = 1,
        .pSignalSemaphores = &render_finished,
    };
    VK_CHECK(vkQueueSubmit(ctx->graphics_queue, 1, &submit, f->in_flight));
    probes_end_frame(&r->probes, probe_batch);
    keep_previous_draws(r);
    /* Pipelines are made at the start, and later too (shader variants on
     * their first use, a quality preset's): a little after some were made,
     * once things have settled, the cache is saved if it grew. (The program
     * isn't always shut down properly: Android may stop the app at any time
     * in the background.) */
    if (ctx->pipelines_built != r->cache_saved_built && ++r->frames_since_new_pipelines >= PIPELINE_CACHE_SAVE_FRAMES) {
        r->frames_since_new_pipelines = 0;
        r->cache_saved_built = ctx->pipelines_built;
        pipeline_cache_save(ctx, true);
    }

    VkPresentInfoKHR present = {
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &render_finished,
        .swapchainCount = 1,
        .pSwapchains = &r->swapchain.handle,
        .pImageIndices = &r->image_index,
    };
    VkResult result = vkQueuePresentKHR(ctx->present_queue, &present);
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) {
        r->window->resized = true; /* recreate at the start of the next frame */
    } else if (result != VK_SUCCESS) {
        FATAL("vkQueuePresentKHR failed: %s", vk_result_string(result));
    }

    r->frame_index = (r->frame_index + 1) % FRAMES_IN_FLIGHT;
    ++r->frame_serial;
    r->occlusion_previous_view_proj = r->occlusion_view_proj;
}
