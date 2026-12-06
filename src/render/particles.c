#include "render/particles.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/array.h"
#include "core/log.h"

/* The emitter, as particles.comp's push constants: eight vec4s, the 128
 * bytes every Vulkan device accepts. */
typedef struct SimulatePush {
    Vec4 position_radius;
    Vec4 velocity_spread;
    Vec4 acceleration_drag;
    Vec4 life;      /* x, y: shortest and longest lifetime; z: time step; w: particles simulated */
    Vec4 size;      /* x, y: diameter at birth and death; z: bounce (< 0 = no collisions); w: anisotropy */
    Vec4 color_start;
    Vec4 color_end;
    Vec4 misc;      /* x: glow (0 = lit); y: spin; z: steps so far (seeds the random numbers) */
} SimulatePush;
_Static_assert(sizeof(SimulatePush) == 128, "push constants beyond 128 bytes aren't guaranteed");

/* particle.vert's push constants. */
typedef struct DrawPush {
    Vec4 draw;     /* x: stretch (seconds); y: the shape: 0 a glowing disc, 1 smoke (with noise), 2 a flipbook */
    Vec4 flipbook; /* x, y: columns and rows; z: frames a second (0: over its life) */
} DrawPush;

/* Uploads pixels into a new sampled image, ready for fragment shaders. */
static void upload_image(GpuContext* ctx, const uint8_t* rgba, uint32_t width, uint32_t height, GpuImage* out) {
    VkDeviceSize size = (VkDeviceSize)width * height * 4;
    GpuBuffer staging;
    gpu_buffer_create(ctx, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &staging);
    memcpy(staging.mapped, rgba, (size_t)size);
    gpu_image_create(ctx, (VkExtent2D){width, height}, 1, VK_FORMAT_R8G8B8A8_SRGB,
                     VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, out);
    VkCommandBuffer cmd = gpu_immediate_begin(ctx);
    gpu_image_barrier(cmd, out, 0, 1, 0, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy copy = {
        .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
        .imageExtent = {width, height, 1},
    };
    vkCmdCopyBufferToImage(cmd, staging.handle, out->handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    gpu_image_barrier(cmd, out, 0, 1, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    gpu_immediate_submit(ctx, cmd);
    gpu_buffer_destroy(ctx, &staging);
}

void particle_flipbook_create(GpuContext* ctx, const uint8_t* rgba, uint32_t width, uint32_t height, uint32_t columns,
                              uint32_t rows, ParticleFlipbook* out) {
    memset(out, 0, sizeof(*out));
    upload_image(ctx, rgba, width, height, &out->image);
    out->columns = columns < 1 ? 1 : columns;
    out->rows = rows < 1 ? 1 : rows;
}

void particle_flipbook_destroy(GpuContext* ctx, ParticleFlipbook* flipbook) {
    if (flipbook->image.handle) gpu_image_destroy(ctx, &flipbook->image);
    memset(flipbook, 0, sizeof(*flipbook));
}

void particles_create(GpuContext* ctx, VkDescriptorSetLayout scene_set_layout, Particles* out) {
    memset(out, 0, sizeof(*out));
    /* Set 1: the depth buffer (collisions, and the fade near surfaces) and
     * the prepass normals (which way to bounce). */
    VkDescriptorSetLayoutBinding screen_bindings[2] = {
        {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT},
        {.binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
    };
    VkDescriptorSetLayoutCreateInfo screen_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = (uint32_t)ARRAY_COUNT(screen_bindings),
        .pBindings = screen_bindings,
    };
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &screen_info, NULL, &out->screen_layout));
    /* Set 2: the particles, written by the simulation and read to draw
     * them, and the system's flipbook (the fragment shader then sees set 0's
     * nine samplers, the depth buffer and this: 11 of the 16 allowed). */
    VkDescriptorSetLayoutBinding system_bindings[2] = {
        {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_VERTEX_BIT},
        {.binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT},
    };
    VkDescriptorSetLayoutCreateInfo system_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = (uint32_t)ARRAY_COUNT(system_bindings),
        .pBindings = system_bindings,
    };
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &system_info, NULL, &out->system_layout));

    /* One screen set (two samplers), shared by the frames in flight like
     * the images it points at, and a set per system (one storage buffer and
     * one sampler), freed with it. */
    VkDescriptorPoolSize sizes[2] = {
        {.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         .descriptorCount = (uint32_t)ARRAY_COUNT(screen_bindings) + PARTICLE_SYSTEMS_MAX},
        {.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = PARTICLE_SYSTEMS_MAX},
    };
    VkDescriptorPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT,
        .maxSets = 1 + PARTICLE_SYSTEMS_MAX,
        .poolSizeCount = (uint32_t)ARRAY_COUNT(sizes),
        .pPoolSizes = sizes,
    };
    VK_CHECK(vkCreateDescriptorPool(ctx->device, &pool_info, NULL, &out->pool));
    VkDescriptorSetAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = out->pool,
        .descriptorSetCount = 1,
        .pSetLayouts = &out->screen_layout,
    };
    VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, &out->screen_set));

    /* Flipbooks: filtered between texels, not wrapped (a frame's edge
     * would bleed into the frame on the far side). One mip: smaller
     * sprites alias a little, but a mip chain would blur frames into their
     * neighbours. */
    VkSamplerCreateInfo sampler = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    };
    VK_CHECK(vkCreateSampler(ctx->device, &sampler, NULL, &out->flipbook_sampler));
    const uint8_t white[4] = {255, 255, 255, 255};
    particle_flipbook_create(ctx, white, 1, 1, 1, 1, &out->blank);

    /* Set 0 is the per-frame scene data: camera, sun, shadow maps, lights, probes. */
    VkDescriptorSetLayout layouts[3] = {scene_set_layout, out->screen_layout, out->system_layout};
    pipeline_create_compute(ctx, SHADER_DIR "/particles.comp.spv", layouts, 3, sizeof(SimulatePush),
                            &out->simulate_pipeline);
}

void particles_destroy(GpuContext* ctx, Particles* p) {
    if (p->system_count > 0) LOG_WARN("%u particle systems still alive", p->system_count);
    pipeline_destroy(ctx, &p->simulate_pipeline);
    particle_flipbook_destroy(ctx, &p->blank);
    vkDestroySampler(ctx->device, p->flipbook_sampler, NULL);
    vkDestroyDescriptorPool(ctx->device, p->pool, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, p->system_layout, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, p->screen_layout, NULL);
    memset(p, 0, sizeof(*p));
}

void particles_create_pipelines(GpuContext* ctx, Particles* p, VkDescriptorSetLayout scene_set_layout,
                                VkRenderPass oit_pass, VkRenderPass lighting_pass) {
    VkDescriptorSetLayout layouts[3] = {scene_set_layout, p->screen_layout, p->system_layout};
    VkPushConstantRange push_range = {.stageFlags = VK_SHADER_STAGE_VERTEX_BIT, .size = sizeof(DrawPush)};
    /* No vertex buffers, no culling (billboards face the camera anyway).
     * Tested against the prepass's depth, never written: particles don't
     * hide each other, they add up. */
    PipelineDesc desc = {
        .vertex_shader_path = SHADER_DIR "/particle.vert.spv",
        .fragment_shader_path = SHADER_DIR "/particle_oit.frag.spv",
        .set_layouts = layouts,
        .set_layout_count = (uint32_t)ARRAY_COUNT(layouts),
        .push_constant_ranges = &push_range,
        .push_constant_range_count = 1,
        .render_pass = oit_pass,
        .has_color = true,
        .depth_test = true,
        .oit_accumulate = true,
    };
    pipeline_create(ctx, &desc, &p->oit_pipeline);
    desc.fragment_shader_path = SHADER_DIR "/particle.frag.spv";
    desc.render_pass = lighting_pass;
    desc.oit_accumulate = false;
    desc.alpha_blend = true;
    pipeline_create(ctx, &desc, &p->blend_pipeline);
}

void particles_destroy_pipelines(GpuContext* ctx, Particles* p) {
    pipeline_destroy(ctx, &p->oit_pipeline);
    pipeline_destroy(ctx, &p->blend_pipeline);
}

void particles_resize(GpuContext* ctx, Particles* p, VkImageView depth_view, VkImageView normal_view,
                      VkSampler sampler) {
    VkDescriptorImageInfo infos[2] = {
        {.sampler = sampler, .imageView = depth_view, .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
        {.sampler = sampler, .imageView = normal_view, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
    };
    VkWriteDescriptorSet writes[2];
    for (uint32_t i = 0; i < 2; ++i) {
        writes[i] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = p->screen_set,
            .dstBinding = i,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &infos[i],
        };
    }
    vkUpdateDescriptorSets(ctx->device, (uint32_t)ARRAY_COUNT(writes), writes, 0, NULL);
}

void particle_system_create(GpuContext* ctx, Particles* p, const ParticleEmitter* emitter, ParticleSystem* out) {
    memset(out, 0, sizeof(*out));
    if (p->system_count >= PARTICLE_SYSTEMS_MAX) FATAL("More than %d particle systems", PARTICLE_SYSTEMS_MAX);
    out->emitter = *emitter;
    out->count = emitter->count < 1 ? 1 : emitter->count > PARTICLE_COUNT_MAX ? PARTICLE_COUNT_MAX : emitter->count;

    /* Nobody is born yet. Each particle waits a different fraction of the
     * longest lifetime: i times the golden ratio, wrapped, spreads any
     * number of them evenly, so the first n of them (what a lower quality
     * preset simulates) are spread just as well as all of them. */
    GpuParticle* initial = calloc(out->count, sizeof(GpuParticle));
    if (!initial) FATAL("Out of memory");
    for (uint32_t i = 0; i < out->count; ++i) {
        double wait = fmod((double)i * 0.6180339887498949, 1.0);
        initial[i].velocity_age.w = -(float)wait * emitter->life_max;
    }
    gpu_buffer_create_device_local(ctx, initial, out->count * sizeof(GpuParticle), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                   &out->buffer);
    free(initial);

    VkDescriptorSetAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = p->pool,
        .descriptorSetCount = 1,
        .pSetLayouts = &p->system_layout,
    };
    VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, &out->set));
    VkDescriptorBufferInfo buffer_info = {.buffer = out->buffer.handle, .range = VK_WHOLE_SIZE};
    const ParticleFlipbook* flipbook = emitter->flipbook ? emitter->flipbook : &p->blank;
    VkDescriptorImageInfo image_info = {.sampler = p->flipbook_sampler,
                                        .imageView = flipbook->image.view,
                                        .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    /* One write per binding (see "Descriptor writes" in CLAUDE.md). */
    VkWriteDescriptorSet writes[2] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = out->set, .dstBinding = 0, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &buffer_info},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = out->set, .dstBinding = 1, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &image_info},
    };
    vkUpdateDescriptorSets(ctx->device, (uint32_t)ARRAY_COUNT(writes), writes, 0, NULL);
    ++p->system_count;
}

void particle_system_destroy(GpuContext* ctx, Particles* p, ParticleSystem* system) {
    if (!system->buffer.handle) return;
    VK_CHECK(vkFreeDescriptorSets(ctx->device, p->pool, 1, &system->set));
    gpu_buffer_destroy(ctx, &system->buffer);
    --p->system_count;
    memset(system, 0, sizeof(*system));
}

static uint32_t simulated(const ParticleSystem* s, float density) {
    uint32_t n = (uint32_t)((float)s->count * density + 0.5f);
    return n < 1 ? 1 : n > s->count ? s->count : n;
}

static Vec4 v4(Vec3 v, float w) { return vec4(v.x, v.y, v.z, w); }

void particles_simulate(Particles* p, VkCommandBuffer cmd, VkDescriptorSet scene_set, ParticleSystem* const* systems,
                        uint32_t count, float dt, float density) {
    /* The buffers are shared by the frames in flight: the previous frame's
     * draws may still be reading them, and its simulation wrote them. */
    gpu_memory_barrier(cmd, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    const Pipeline* pipeline = &p->simulate_pipeline;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->handle);
    VkDescriptorSet sets[2] = {scene_set, p->screen_set};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->layout, 0, 2, sets, 0, NULL);
    for (uint32_t i = 0; i < count; ++i) {
        ParticleSystem* s = systems[i];
        const ParticleEmitter* e = &s->emitter;
        uint32_t n = simulated(s, density);
        SimulatePush push = {
            .position_radius = v4(e->position, e->radius),
            .velocity_spread = v4(e->velocity, e->spread),
            .acceleration_drag = v4(e->acceleration, e->drag),
            .life = vec4(fmaxf(e->life_min, 1e-3f), fmaxf(e->life_max, e->life_min), dt, (float)n),
            .size = vec4(e->size_start, e->size_end, e->bounce, e->anisotropy),
            .color_start = e->color_start,
            .color_end = e->color_end,
            /* The step count only seeds the random numbers: wrapping keeps it exact as a float. */
            .misc = vec4(e->emissive, e->spin, (float)(s->steps % (1u << 20)), 0.0f),
        };
        ++s->steps;
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->layout, 2, 1, &s->set, 0, NULL);
        vkCmdPushConstants(cmd, pipeline->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, (n + 63) / 64, 1, 1);
    }
    gpu_memory_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                       VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
}

void particles_draw(Particles* p, VkCommandBuffer cmd, VkDescriptorSet scene_set, ParticleSystem* const* systems,
                    uint32_t count, bool oit, float density) {
    const Pipeline* pipeline = oit ? &p->oit_pipeline : &p->blend_pipeline;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->handle);
    /* The mesh pipelines' layouts differ from this one (push constants, set
     * 1), so set 0 must be bound again. */
    VkDescriptorSet sets[2] = {scene_set, p->screen_set};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->layout, 0, 2, sets, 0, NULL);
    for (uint32_t i = 0; i < count; ++i) {
        const ParticleSystem* s = systems[i];
        const ParticleEmitter* e = &s->emitter;
        float shape = e->flipbook ? 2.0f : e->emissive > 0.0f ? 0.0f : 1.0f;
        DrawPush push = {.draw = vec4(e->stretch, shape, 0.0f, 0.0f)};
        if (e->flipbook) {
            push.flipbook = vec4((float)e->flipbook->columns, (float)e->flipbook->rows, e->flipbook_fps, 0.0f);
        }
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->layout, 2, 1, &s->set, 0, NULL);
        vkCmdPushConstants(cmd, pipeline->layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), &push);
        vkCmdDraw(cmd, simulated(s, density) * 6, 1, 0, 0);
    }
}
