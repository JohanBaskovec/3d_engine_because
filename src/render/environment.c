#include "render/environment.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/array.h"
#include "core/file.h"
#include "core/log.h"
#include "render/pipeline.h"
#include "render/renderer.h"
#include "render/texture.h"
#include "stb/stb_image.h"

#define CUBE_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT
#define IRRADIANCE_SAMPLES 512
#define PREFILTER_SAMPLES 512
#define BRDF_LUT_SAMPLES 512

/* ---------------------------------------------------------------------------
 * Baker: runs a series of compute dispatches in one command buffer and
 * cleans up the temporary objects once the GPU is done.
 * ------------------------------------------------------------------------- */

#define BAKER_MAX_VIEWS 32
#define BAKER_MAX_PIPELINES 8

typedef struct Baker {
    Renderer* r;
    GpuContext* ctx;
    VkCommandBuffer cmd;
    /* Every bake shader uses the same layout: binding 0 = input texture,
     * binding 1 = output storage image. */
    VkDescriptorSetLayout set_layout;
    VkDescriptorPool pool;
    VkImageView views[BAKER_MAX_VIEWS];
    uint32_t view_count;
    Pipeline pipelines[BAKER_MAX_PIPELINES];
    uint32_t pipeline_count;
} Baker;

static void baker_begin(Baker* b, Renderer* r) {
    memset(b, 0, sizeof(*b));
    b->r = r;
    b->ctx = &r->ctx;

    VkDescriptorSetLayoutBinding bindings[2] = {
        {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
        {.binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
    };
    VkDescriptorSetLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2,
        .pBindings = bindings,
    };
    VK_CHECK(vkCreateDescriptorSetLayout(b->ctx->device, &layout_info, NULL, &b->set_layout));

    VkDescriptorPoolSize sizes[2] = {
        {.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = BAKER_MAX_VIEWS},
        {.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = BAKER_MAX_VIEWS},
    };
    VkDescriptorPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = BAKER_MAX_VIEWS,
        .poolSizeCount = (uint32_t)ARRAY_COUNT(sizes),
        .pPoolSizes = sizes,
    };
    VK_CHECK(vkCreateDescriptorPool(b->ctx->device, &pool_info, NULL, &b->pool));
    b->cmd = gpu_immediate_begin(b->ctx);
}

static void baker_end(Baker* b) {
    gpu_immediate_submit(b->ctx, b->cmd); /* waits for the GPU */
    for (uint32_t i = 0; i < b->view_count; ++i) vkDestroyImageView(b->ctx->device, b->views[i], NULL);
    for (uint32_t i = 0; i < b->pipeline_count; ++i) pipeline_destroy(b->ctx, &b->pipelines[i]);
    vkDestroyDescriptorPool(b->ctx->device, b->pool, NULL);
    vkDestroyDescriptorSetLayout(b->ctx->device, b->set_layout, NULL);
}

static const Pipeline* baker_pipeline(Baker* b, const char* shader_name, uint32_t push_size) {
    if (b->pipeline_count == BAKER_MAX_PIPELINES) FATAL("Too many bake pipelines");
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.comp.spv", SHADER_DIR, shader_name);
    Pipeline* p = &b->pipelines[b->pipeline_count++];
    pipeline_create_compute(b->ctx, path, &b->set_layout, 1, push_size, p);
    return p;
}

/* A view of one mip level for writing from a shader: all six faces of a
 * cube as a 2D array, or a plain 2D image. */
static VkImageView baker_storage_view(Baker* b, const GpuImage* image, uint32_t mip) {
    if (b->view_count == BAKER_MAX_VIEWS) FATAL("Too many bake views");
    VkImageViewCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image->handle,
        .viewType = image->layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D,
        .format = image->format,
        .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                             .baseMipLevel = mip,
                             .levelCount = 1,
                             .layerCount = image->layers},
    };
    VkImageView view;
    VK_CHECK(vkCreateImageView(b->ctx->device, &info, NULL, &view));
    b->views[b->view_count++] = view;
    return view;
}

/* Runs `pipeline` over every texel of `output` (all layers): 8x8 groups.
 * `input_layout` is the layout `input` is in: GENERAL for our own maps (see
 * barrier_for_storage), SHADER_READ_ONLY_OPTIMAL for ordinary textures. */
static void baker_dispatch(Baker* b, const Pipeline* pipeline, VkImageView input, VkImageLayout input_layout,
                           VkSampler sampler, const GpuImage* output, uint32_t output_mip, const void* push,
                           uint32_t push_size) {
    VkDescriptorSetAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = b->pool,
        .descriptorSetCount = 1,
        .pSetLayouts = &b->set_layout,
    };
    VkDescriptorSet set;
    VK_CHECK(vkAllocateDescriptorSets(b->ctx->device, &alloc, &set));

    VkDescriptorImageInfo in_info = {
        .sampler = sampler,
        .imageView = input,
        .imageLayout = input_layout,
    };
    VkDescriptorImageInfo out_info = {
        .imageView = baker_storage_view(b, output, output_mip),
        .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
    };
    VkWriteDescriptorSet writes[2] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &in_info},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &out_info},
    };
    vkUpdateDescriptorSets(b->ctx->device, 2, writes, 0, NULL);

    vkCmdBindPipeline(b->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->handle);
    vkCmdBindDescriptorSets(b->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->layout, 0, 1, &set, 0, NULL);
    if (push_size) vkCmdPushConstants(b->cmd, pipeline->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, push_size, push);
    uint32_t w = output->extent.width >> output_mip, h = output->extent.height >> output_mip;
    w = w ? w : 1;
    h = h ? h : 1;
    vkCmdDispatch(b->cmd, (w + 7) / 8, (h + 7) / 8, output->layers);
}

/* Image about to be written by compute shaders (whole mip range). */
/*
 * Every map baked here stays in VK_IMAGE_LAYOUT_GENERAL for its whole life:
 * written by compute shaders, blitted into its mips, then sampled. Vulkan
 * would allow switching to SHADER_READ_ONLY_OPTIMAL for sampling, which can
 * let a GPU read the image faster, but at least one phone driver (Adreno
 * 618, driver 512.502) then reads black from the large levels: the sky
 * vanished and mirror-like reflections went black. GENERAL works everywhere,
 * and these maps are small and read little, so it costs next to nothing.
 * (Bloom and SSAO, which never leave GENERAL, were fine on that phone.)
 */
static void barrier_for_storage(VkCommandBuffer cmd, const GpuImage* image, uint32_t base_mip, uint32_t mip_count) {
    gpu_image_barrier(cmd, image, base_mip, mip_count, 0, 0,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                      VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
}

/* Compute writes done; image will be sampled by compute and fragment shaders
 * (still in GENERAL, see above). */
static void barrier_storage_to_sampled(VkCommandBuffer cmd, const GpuImage* image) {
    gpu_image_barrier(cmd, image, 0, image->mip_levels, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_SHADER_WRITE_BIT,
                      VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
}

/* ---------------------------------------------------------------------------
 * Environment baking
 * ------------------------------------------------------------------------- */

typedef struct IrradiancePush {
    uint32_t sample_count;
    float source_size;
    float source_max_lod;
} IrradiancePush;

typedef struct PrefilterPush {
    float roughness;
    uint32_t sample_count;
    float source_size;
    float source_max_lod;
} PrefilterPush;

static uint32_t mip_count_for(uint32_t size) {
    uint32_t levels = 1;
    while (size > 1) {
        size >>= 1;
        ++levels;
    }
    return levels;
}

/* Fills env->skybox's mip 0 with `pipeline` (reading `input`), then builds
 * its mip chain and the two lighting maps from it. */
static void bake_environment(Baker* b, const Pipeline* source_pipeline, VkImageView input, VkSampler input_sampler,
                             const void* push, uint32_t push_size, Environment* env) {
    GpuContext* ctx = b->ctx;
    VkCommandBuffer cmd = b->cmd;
    VkSampler cube_sampler = renderer_get_sampler(b->r, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                                  VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);

    /* 1. The environment cube map, with mips so the bakes below can read
     *    pre-blurred versions of it. */
    uint32_t sky_mips = texture_format_can_mipmap(ctx, CUBE_FORMAT) ? mip_count_for(ENVIRONMENT_CUBE_SIZE) : 1;
    gpu_image_create_cube(ctx, ENVIRONMENT_CUBE_SIZE, sky_mips, CUBE_FORMAT,
                          VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                              VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                          &env->skybox);
    barrier_for_storage(cmd, &env->skybox, 0, 1);
    baker_dispatch(b, source_pipeline, input, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, input_sampler, &env->skybox, 0,
                   push, push_size);
    gpu_image_barrier(cmd, &env->skybox, 0, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                      VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                      VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL,
                      VK_IMAGE_LAYOUT_GENERAL);
    if (sky_mips > 1) {
        gpu_image_barrier(cmd, &env->skybox, 1, sky_mips - 1, 0, 0,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    }
    texture_record_mip_chain_general(cmd, &env->skybox);

    float source_size = (float)ENVIRONMENT_CUBE_SIZE;
    float source_max_lod = (float)(sky_mips - 1);

    /* 2. Diffuse irradiance. */
    gpu_image_create_cube(ctx, IRRADIANCE_CUBE_SIZE, 1, CUBE_FORMAT,
                          VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &env->irradiance);
    barrier_for_storage(cmd, &env->irradiance, 0, 1);
    IrradiancePush ip = {IRRADIANCE_SAMPLES, source_size, source_max_lod};
    baker_dispatch(b, baker_pipeline(b, "irradiance", sizeof(ip)), env->skybox.view, VK_IMAGE_LAYOUT_GENERAL,
                   cube_sampler, &env->irradiance,
                   0, &ip, sizeof(ip));
    barrier_storage_to_sampled(cmd, &env->irradiance);

    /* 3. Prefiltered reflections: mip m holds roughness m / (count - 1). */
    gpu_image_create_cube(ctx, PREFILTERED_CUBE_SIZE, PREFILTERED_MIP_COUNT, CUBE_FORMAT,
                          VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &env->prefiltered);
    barrier_for_storage(cmd, &env->prefiltered, 0, PREFILTERED_MIP_COUNT);
    const Pipeline* prefilter = baker_pipeline(b, "prefilter", sizeof(PrefilterPush));
    for (uint32_t mip = 0; mip < PREFILTERED_MIP_COUNT; ++mip) {
        PrefilterPush pp = {(float)mip / (float)(PREFILTERED_MIP_COUNT - 1), PREFILTER_SAMPLES, source_size,
                            source_max_lod};
        baker_dispatch(b, prefilter, env->skybox.view, VK_IMAGE_LAYOUT_GENERAL, cube_sampler, &env->prefiltered, mip,
                       &pp, sizeof(pp));
    }
    barrier_storage_to_sampled(cmd, &env->prefiltered);
}

void environment_create_sky(Renderer* r, Vec3 sun_direction, Environment* out) {
    memset(out, 0, sizeof(*out));
    double start = window_time();
    Baker b;
    baker_begin(&b, r);
    Vec4 push = vec4_from_vec3(vec3_normalize(sun_direction), 0.0f);
    VkSampler sampler = renderer_get_sampler(r, VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT);
    bake_environment(&b, baker_pipeline(&b, "sky_cube", sizeof(push)), r->white_texture.image.view, sampler, &push,
                     sizeof(push), out);
    baker_end(&b);
    LOG_INFO("Baked procedural sky environment (%.2f s)", window_time() - start);
}

/* IEEE half-precision float, round to nearest. Inputs are clamped to the
 * finite half range; negative and NaN values (invalid in a panorama) become 0. */
static uint16_t float_to_half(float f) {
    if (!(f > 0.0f)) return 0;
    if (f > 65504.0f) f = 65504.0f;
    uint32_t x;
    memcpy(&x, &f, sizeof(x));
    int32_t exponent = (int32_t)((x >> 23) & 0xFF) - 127 + 15;
    uint32_t mantissa = x & 0x7FFFFF;
    if (exponent <= 0) { /* subnormal half */
        if (exponent < -10) return 0;
        mantissa |= 0x800000;
        uint32_t shift = (uint32_t)(14 - exponent);
        uint32_t h = mantissa >> shift;
        if ((mantissa >> (shift - 1)) & 1u) ++h;
        return (uint16_t)h;
    }
    uint32_t h = ((uint32_t)exponent << 10) | (mantissa >> 13);
    if (mantissa & 0x1000u) ++h; /* a carry into the exponent is still correct */
    if (h >= 0x7C00u) h = 0x7BFFu;
    return (uint16_t)h;
}

/* Direction of panorama texel (u, v); must match equirect_to_cube.comp. */
static Vec3 equirect_direction(float u, float v) {
    float phi = (u - 0.5f) * 2.0f * VM_PI;
    float theta = v * VM_PI;
    return vec3(sinf(theta) * sinf(phi), cosf(theta), -sinf(theta) * cosf(phi));
}

bool environment_load_hdr(Renderer* r, const char* path, Environment* out) {
    memset(out, 0, sizeof(*out));
    double start = window_time();
    GpuContext* ctx = &r->ctx;

    size_t file_size = 0;
    void* file = file_read_all(path, &file_size);
    if (!file) {
        LOG_ERROR("Could not read environment '%s'", path);
        return false;
    }
    int w = 0, h = 0, channels = 0;
    float* pixels = stbi_loadf_from_memory(file, (int)file_size, &w, &h, &channels, 4);
    free(file);
    if (!pixels) {
        LOG_ERROR("Could not decode '%s': %s", path, stbi_failure_reason());
        return false;
    }
    if ((uint32_t)w > ctx->properties.limits.maxImageDimension2D) {
        LOG_ERROR("'%s' is %dx%d, wider than this GPU supports", path, w, h);
        stbi_image_free(pixels);
        return false;
    }

    /* Convert to half floats (filterable on every GPU, unlike 32-bit floats)
     * and find the brightest pixel, which is usually the sun. */
    size_t texel_count = (size_t)w * (size_t)h;
    uint16_t* half_pixels = malloc(texel_count * 4 * sizeof(uint16_t));
    if (!half_pixels) FATAL("Out of memory");
    float brightest = -1.0f;
    size_t brightest_index = 0;
    for (size_t i = 0; i < texel_count; ++i) {
        const float* p = &pixels[i * 4];
        float luminance = 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
        if (luminance > brightest) {
            brightest = luminance;
            brightest_index = i;
        }
        half_pixels[i * 4 + 0] = float_to_half(p[0]);
        half_pixels[i * 4 + 1] = float_to_half(p[1]);
        half_pixels[i * 4 + 2] = float_to_half(p[2]);
        half_pixels[i * 4 + 3] = float_to_half(1.0f);
    }
    stbi_image_free(pixels);
    out->has_brightest_direction = true;
    out->brightest_direction = equirect_direction(((float)(brightest_index % (size_t)w) + 0.5f) / (float)w,
                                                  ((float)(brightest_index / (size_t)w) + 0.5f) / (float)h);

    Texture panorama;
    texture_create(ctx, half_pixels, (uint32_t)w, (uint32_t)h, VK_FORMAT_R16G16B16A16_SFLOAT, 8, false, &panorama);
    free(half_pixels);

    Baker b;
    baker_begin(&b, r);
    /* Longitude wraps around; latitude stops at the poles. */
    VkSampler sampler = renderer_get_sampler(r, VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
    bake_environment(&b, baker_pipeline(&b, "equirect_to_cube", 0), panorama.image.view, sampler, NULL, 0, out);
    baker_end(&b);
    texture_destroy(ctx, &panorama);

    LOG_INFO("Loaded environment '%s' (%dx%d, %.2f s)", path, w, h, window_time() - start);
    return true;
}

void environment_destroy(GpuContext* ctx, Environment* env) {
    if (env->skybox.handle) gpu_image_destroy(ctx, &env->skybox);
    if (env->irradiance.handle) gpu_image_destroy(ctx, &env->irradiance);
    if (env->prefiltered.handle) gpu_image_destroy(ctx, &env->prefiltered);
    memset(env, 0, sizeof(*env));
}

void environment_create_brdf_lut(Renderer* r, GpuImage* out) {
    Baker b;
    baker_begin(&b, r);
    /* RGBA16F rather than RG16F: it is a guaranteed storage-image format. */
    gpu_image_create(&r->ctx, (VkExtent2D){BRDF_LUT_SIZE, BRDF_LUT_SIZE}, 1, VK_FORMAT_R16G16B16A16_SFLOAT,
                     VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT, out);
    barrier_for_storage(b.cmd, out, 0, 1);
    uint32_t samples = BRDF_LUT_SAMPLES;
    VkSampler sampler = renderer_get_sampler(r, VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT);
    baker_dispatch(&b, baker_pipeline(&b, "brdf_lut", sizeof(samples)), r->white_texture.image.view,
                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, sampler, out, 0,
                   &samples, sizeof(samples));
    barrier_storage_to_sampled(b.cmd, out);
    baker_end(&b);
}
