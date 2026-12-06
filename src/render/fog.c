#include "render/fog.h"

#include <stdlib.h>
#include <string.h>

#include "core/array.h"
#include "core/log.h"

#define RAW_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT /* guaranteed storage-image formats */
#define DISTANCE_FORMAT VK_FORMAT_R32_SFLOAT
#define RESULT_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT

/* Set 1 of the compute shaders. */
enum {
    FOG_BINDING_DEPTH,           /* sampled */
    FOG_BINDING_RAW_OUT,         /* storage: written by the march */
    FOG_BINDING_DISTANCE_OUT,    /* storage: written by the march */
    FOG_BINDING_RAW_IN,          /* sampled by the upsample */
    FOG_BINDING_DISTANCE_IN,     /* sampled by the upsample */
    FOG_BINDING_RESULT_OUT,      /* storage: written by the upsample */
    FOG_BINDING_NOISE,           /* sampled by the march: the 3D noise that makes the fog patchy */
    FOG_BINDING_COUNT
};

static bool is_storage(uint32_t binding) {
    return binding == FOG_BINDING_RAW_OUT || binding == FOG_BINDING_DISTANCE_OUT || binding == FOG_BINDING_RESULT_OUT;
}

/* The fog's patches: a NOISE_SIZE^3 volume that repeats seamlessly, so the
 * march can read it anywhere in the world (with a repeating sampler) and
 * slide it along with the wind. It is value noise: a random value at each
 * point of a lattice, blended smoothly in between; three octaves (lattices
 * 4, 8 and 16 cells across the volume, each half as strong as the one
 * before) give big soft billows with smaller wisps on them. Made once on the
 * CPU (32 KiB): one trilinear read per step costs less than working noise
 * out in the shader, which a phone feels at every step of every ray. */
#define NOISE_SIZE 32

static float lattice_value(uint32_t x, uint32_t y, uint32_t z, uint32_t period) {
    uint32_t h = (x % period) * 73856093u ^ (y % period) * 19349663u ^ (z % period) * 83492791u ^ period * 2654435761u;
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;
    return (float)(h & 0xffffu) / 65535.0f;
}

static float smooth(float t) { return t * t * (3.0f - 2.0f * t); }

/* Value noise at (x, y, z), in lattice cells, repeating every `period`. */
static float value_noise(float x, float y, float z, uint32_t period) {
    uint32_t x0 = (uint32_t)x, y0 = (uint32_t)y, z0 = (uint32_t)z;
    float fx = smooth(x - (float)x0), fy = smooth(y - (float)y0), fz = smooth(z - (float)z0);
    float c[2][2];
    for (uint32_t j = 0; j < 2; ++j) {
        for (uint32_t k = 0; k < 2; ++k) {
            float a = lattice_value(x0, y0 + j, z0 + k, period), b = lattice_value(x0 + 1, y0 + j, z0 + k, period);
            c[j][k] = a + (b - a) * fx;
        }
    }
    float near = c[0][0] + (c[1][0] - c[0][0]) * fy, far = c[0][1] + (c[1][1] - c[0][1]) * fy;
    return near + (far - near) * fz;
}

static void create_noise(GpuContext* ctx, Fog* fog) {
    enum { COUNT = NOISE_SIZE * NOISE_SIZE * NOISE_SIZE };
    float* values = malloc(COUNT * sizeof(float));
    if (!values) FATAL("Out of memory");
    float lo = 1.0f, hi = 0.0f;
    for (uint32_t i = 0; i < COUNT; ++i) {
        float x = ((float)(i % NOISE_SIZE) + 0.5f) / NOISE_SIZE;
        float y = ((float)(i / NOISE_SIZE % NOISE_SIZE) + 0.5f) / NOISE_SIZE;
        float z = ((float)(i / (NOISE_SIZE * NOISE_SIZE)) + 0.5f) / NOISE_SIZE;
        float v = 0.0f, weight = 0.5f, total = 0.0f;
        for (uint32_t period = 4; period <= 16; period *= 2, weight *= 0.5f) {
            v += weight * value_noise(x * (float)period, y * (float)period, z * (float)period, period);
            total += weight;
        }
        values[i] = v / total;
        lo = values[i] < lo ? values[i] : lo;
        hi = values[i] > hi ? values[i] : hi;
    }
    /* Averaging octaves bunches values around the middle: stretch them back
     * over 0..1, so the amount means the same whatever the octaves. */
    GpuBuffer staging;
    gpu_buffer_create(ctx, COUNT, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &staging);
    uint8_t* bytes = staging.mapped;
    for (uint32_t i = 0; i < COUNT; ++i) bytes[i] = (uint8_t)(255.0f * (values[i] - lo) / (hi - lo) + 0.5f);
    free(values);

    gpu_image_create_3d(ctx, NOISE_SIZE, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                        &fog->noise);
    VkCommandBuffer cmd = gpu_immediate_begin(ctx);
    gpu_image_barrier(cmd, &fog->noise, 0, 1, 0, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy copy = {
        .imageSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
        .imageExtent = {NOISE_SIZE, NOISE_SIZE, NOISE_SIZE},
    };
    vkCmdCopyBufferToImage(cmd, staging.handle, fog->noise.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    gpu_image_barrier(cmd, &fog->noise, 0, 1, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    gpu_immediate_submit(ctx, cmd);
    gpu_buffer_destroy(ctx, &staging);

    VkSamplerCreateInfo sampler = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_LINEAR,
        .minFilter = VK_FILTER_LINEAR,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT,
    };
    VK_CHECK(vkCreateSampler(ctx->device, &sampler, NULL, &fog->noise_sampler));
}

void fog_create(GpuContext* ctx, VkDescriptorSetLayout scene_set_layout, Fog* out) {
    memset(out, 0, sizeof(*out));
    create_noise(ctx, out);
    VkDescriptorSetLayoutBinding bindings[FOG_BINDING_COUNT];
    for (uint32_t i = 0; i < FOG_BINDING_COUNT; ++i) {
        bindings[i] = (VkDescriptorSetLayoutBinding){
            .binding = i,
            .descriptorType = is_storage(i) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
        };
    }
    VkDescriptorSetLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = (uint32_t)ARRAY_COUNT(bindings),
        .pBindings = bindings,
    };
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &layout_info, NULL, &out->set_layout));

    VkDescriptorSetLayoutBinding composite_binding = {
        .binding = 0,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .descriptorCount = 1,
        .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
    };
    VkDescriptorSetLayoutCreateInfo composite_layout_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &composite_binding,
    };
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &composite_layout_info, NULL, &out->composite_set_layout));

    /* Two sets, shared by the frames in flight like the images they point
     * at: the compute set's four samplers and three storage images, and the
     * composite's one sampler. */
    VkDescriptorPoolSize sizes[2] = {
        {.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 4 + 1},
        {.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 3},
    };
    VkDescriptorPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 2,
        .poolSizeCount = (uint32_t)ARRAY_COUNT(sizes),
        .pPoolSizes = sizes,
    };
    VK_CHECK(vkCreateDescriptorPool(ctx->device, &pool_info, NULL, &out->pool));
    VkDescriptorSetLayout set_layouts[2] = {out->set_layout, out->composite_set_layout};
    VkDescriptorSet sets[2];
    VkDescriptorSetAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = out->pool,
        .descriptorSetCount = (uint32_t)ARRAY_COUNT(set_layouts),
        .pSetLayouts = set_layouts,
    };
    VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, sets));
    out->set = sets[0];
    out->composite_set = sets[1];

    /* Set 0 is the per-frame scene data: camera, sun, shadow maps, lights.
     * Both shaders get the march's scale as a push constant. */
    VkDescriptorSetLayout layouts[2] = {scene_set_layout, out->set_layout};
    for (uint32_t shadows = 0; shadows < 2; ++shadows) {
        /* Specialization constant 0 of volume_light.glsl: whether to look up
         * the lights' shadow maps. Off, their code is compiled out. */
        VkBool32 value = shadows ? VK_TRUE : VK_FALSE;
        VkSpecializationMapEntry entry = {.constantID = 0, .offset = 0, .size = sizeof(VkBool32)};
        VkSpecializationInfo specialization = {
            .mapEntryCount = 1, .pMapEntries = &entry, .dataSize = sizeof(value), .pData = &value};
        pipeline_create_compute_specialized(ctx, SHADER_DIR "/fog.comp.spv", layouts, 2, sizeof(int32_t),
                                            &specialization, &out->march_pipeline[shadows]);
    }
    pipeline_create_compute(ctx, SHADER_DIR "/fog_upsample.comp.spv", layouts, 2, sizeof(int32_t),
                            &out->upsample_pipeline);
}

static void destroy_images(GpuContext* ctx, Fog* fog) {
    if (fog->raw.handle) gpu_image_destroy(ctx, &fog->raw);
    if (fog->distance.handle) gpu_image_destroy(ctx, &fog->distance);
    if (fog->result.handle) gpu_image_destroy(ctx, &fog->result);
}

void fog_destroy(GpuContext* ctx, Fog* fog) {
    destroy_images(ctx, fog);
    gpu_image_destroy(ctx, &fog->noise);
    vkDestroySampler(ctx->device, fog->noise_sampler, NULL);
    pipeline_destroy(ctx, &fog->march_pipeline[0]);
    pipeline_destroy(ctx, &fog->march_pipeline[1]);
    pipeline_destroy(ctx, &fog->upsample_pipeline);
    vkDestroyDescriptorPool(ctx->device, fog->pool, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, fog->composite_set_layout, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, fog->set_layout, NULL);
    memset(fog, 0, sizeof(*fog));
}

void fog_create_pipelines(GpuContext* ctx, Fog* fog, VkRenderPass lighting_pass) {
    /* A full-screen triangle whose output is already multiplied out:
     * scattered light + what's behind * transmittance. */
    PipelineDesc desc = {
        .vertex_shader_path = SHADER_DIR "/fullscreen.vert.spv",
        .fragment_shader_path = SHADER_DIR "/fog_composite.frag.spv",
        .set_layouts = &fog->composite_set_layout,
        .set_layout_count = 1,
        .render_pass = lighting_pass,
        .has_color = true,
        .premultiplied_blend = true,
    };
    pipeline_create(ctx, &desc, &fog->composite_pipeline);
}

void fog_destroy_pipelines(GpuContext* ctx, Fog* fog) { pipeline_destroy(ctx, &fog->composite_pipeline); }

void fog_resize(GpuContext* ctx, Fog* fog, VkExtent2D extent, uint32_t scale, VkImageView depth_view,
                VkSampler sampler) {
    destroy_images(ctx, fog);
    fog->scale = scale;
    VkExtent2D small = {(extent.width + scale - 1) / scale, (extent.height + scale - 1) / scale};
    VkImageUsageFlags usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    gpu_image_create(ctx, small, 1, RAW_FORMAT, usage, VK_IMAGE_ASPECT_COLOR_BIT, &fog->raw);
    gpu_image_create(ctx, small, 1, DISTANCE_FORMAT, usage, VK_IMAGE_ASPECT_COLOR_BIT, &fog->distance);
    gpu_image_create(ctx, extent, 1, RESULT_FORMAT, usage, VK_IMAGE_ASPECT_COLOR_BIT, &fog->result);

    VkDescriptorImageInfo infos[FOG_BINDING_COUNT] = {
        [FOG_BINDING_DEPTH] = {.sampler = sampler, .imageView = depth_view,
                               .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL},
        [FOG_BINDING_RAW_OUT] = {.imageView = fog->raw.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
        [FOG_BINDING_DISTANCE_OUT] = {.imageView = fog->distance.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
        [FOG_BINDING_RAW_IN] = {.sampler = sampler, .imageView = fog->raw.view,
                                .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
        [FOG_BINDING_DISTANCE_IN] = {.sampler = sampler, .imageView = fog->distance.view,
                                     .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
        [FOG_BINDING_RESULT_OUT] = {.imageView = fog->result.view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL},
        [FOG_BINDING_NOISE] = {.sampler = fog->noise_sampler, .imageView = fog->noise.view,
                               .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
    };
    VkDescriptorImageInfo composite_info = {.sampler = sampler, .imageView = fog->result.view,
                                            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet writes[FOG_BINDING_COUNT + 1];
    for (uint32_t i = 0; i < FOG_BINDING_COUNT; ++i) {
        writes[i] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = fog->set,
            .dstBinding = i,
            .descriptorCount = 1,
            .descriptorType = is_storage(i) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &infos[i],
        };
    }
    writes[FOG_BINDING_COUNT] = (VkWriteDescriptorSet){
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = fog->composite_set,
        .dstBinding = 0,
        .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .pImageInfo = &composite_info,
    };
    vkUpdateDescriptorSets(ctx->device, (uint32_t)ARRAY_COUNT(writes), writes, 0, NULL);
}

static void dispatch(VkCommandBuffer cmd, const Pipeline* pipeline, VkDescriptorSet scene_set, VkDescriptorSet set,
                     VkExtent2D extent, int32_t scale) {
    VkDescriptorSet sets[2] = {scene_set, set};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->layout, 0, 2, sets, 0, NULL);
    vkCmdPushConstants(cmd, pipeline->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(scale), &scale);
    vkCmdDispatch(cmd, (extent.width + 7) / 8, (extent.height + 7) / 8, 1);
}

void fog_record(Fog* fog, VkCommandBuffer cmd, VkDescriptorSet scene_set, bool light_shadows) {
    /* The images are shared by the frames in flight: wait for the previous
     * frame's reads (the upsample's, the composite's) before overwriting. */
    const GpuImage* small[2] = {&fog->raw, &fog->distance};
    for (uint32_t i = 0; i < 2; ++i) {
        gpu_image_barrier(cmd, small[i], 0, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                          VK_IMAGE_LAYOUT_GENERAL);
    }
    dispatch(cmd, &fog->march_pipeline[light_shadows ? 1 : 0], scene_set, fog->set, fog->raw.extent,
             (int32_t)fog->scale);

    for (uint32_t i = 0; i < 2; ++i) {
        gpu_image_barrier(cmd, small[i], 0, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                          VK_IMAGE_LAYOUT_GENERAL);
    }
    gpu_image_barrier(cmd, &fog->result, 0, 1, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                      VK_IMAGE_LAYOUT_GENERAL);
    dispatch(cmd, &fog->upsample_pipeline, scene_set, fog->set, fog->result.extent, (int32_t)fog->scale);

    gpu_image_barrier(cmd, &fog->result, 0, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void fog_composite(Fog* fog, VkCommandBuffer cmd) {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fog->composite_pipeline.handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fog->composite_pipeline.layout, 0, 1,
                            &fog->composite_set, 0, NULL);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}
