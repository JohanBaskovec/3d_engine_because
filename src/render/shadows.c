#include "render/shadows.h"

#include <math.h>
#include <string.h>

#include "core/log.h"
#include "render/render_pass.h"
#include "render/renderer.h"

/* Mix of logarithmic and even split distances (1 = fully logarithmic).
 * Logarithmic matches how perspective shrinks things with distance, but on
 * its own gives the first cascade almost nothing. */
#define CASCADE_SPLIT_LAMBDA 0.5f
/* Slope-scaled depth bias for the shadow pass, against "shadow acne". The
 * shader also offsets its lookups along the normal. */
#define SHADOW_BIAS_CONSTANT 1.25f
#define SHADOW_BIAS_SLOPE 1.75f

/* ---------------------------------------------------------------------------
 * GPU resources
 * ------------------------------------------------------------------------- */

static bool format_supports(GpuContext* ctx, VkFormat format, VkFormatFeatureFlags features) {
    VkFormatProperties props;
    vkGetPhysicalDeviceFormatProperties(ctx->physical_device, format, &props);
    return (props.optimalTilingFeatures & features) == features;
}

/* The depth array image, a view per layer and a framebuffer per layer, all
 * at sm->size. */
static void create_layers(GpuContext* ctx, ShadowMap* out) {
    VkExtent2D extent = {out->size, out->size};
    gpu_image_create_array(ctx, extent, 1, SHADOW_CASCADE_COUNT, out->format,
                           VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                           VK_IMAGE_ASPECT_DEPTH_BIT, &out->image);
    for (uint32_t i = 0; i < SHADOW_CASCADE_COUNT; ++i) {
        VkImageViewCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = out->image.handle,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = out->format,
            .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                                 .levelCount = 1,
                                 .baseArrayLayer = i,
                                 .layerCount = 1},
        };
        VK_CHECK(vkCreateImageView(ctx->device, &info, NULL, &out->layer_views[i]));
    }
    /* Each cascade is its own pass into its own layer: a framebuffer holds
     * one view per attachment, so there is one framebuffer per layer. */
    for (uint32_t i = 0; i < SHADOW_CASCADE_COUNT; ++i) {
        out->framebuffers[i] = framebuffer_create(ctx, out->render_pass, VK_NULL_HANDLE, out->layer_views[i], extent);
    }
    out->cascade_ready = false; /* a new image: undefined, nothing kept */
    memset(out->cascade_kept, 0, sizeof(out->cascade_kept));
}

static void destroy_layers(GpuContext* ctx, ShadowMap* sm) {
    for (uint32_t i = 0; i < SHADOW_CASCADE_COUNT; ++i) {
        vkDestroyFramebuffer(ctx->device, sm->framebuffers[i], NULL);
        vkDestroyImageView(ctx->device, sm->layer_views[i], NULL);
    }
    gpu_image_destroy(ctx, &sm->image);
}

/* With local shadows off, the shaders never read the image, but the
 * descriptor must still point at one: keep a tiny one. */
#define LOCAL_SHADOW_OFF_SIZE 16

/* The same for the local lights' layers, at sm->local_size. */
static void create_local_layers(GpuContext* ctx, ShadowMap* out) {
    uint32_t size = out->local_size ? out->local_size : LOCAL_SHADOW_OFF_SIZE;
    VkExtent2D extent = {size, size};
    gpu_image_create_array(ctx, extent, 1, LOCAL_SHADOW_LAYERS, out->format,
                           VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                           VK_IMAGE_ASPECT_DEPTH_BIT, &out->local_image);
    for (uint32_t i = 0; i < LOCAL_SHADOW_LAYERS; ++i) {
        VkImageViewCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = out->local_image.handle,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = out->format,
            .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                                 .levelCount = 1,
                                 .baseArrayLayer = i,
                                 .layerCount = 1},
        };
        VK_CHECK(vkCreateImageView(ctx->device, &info, NULL, &out->local_layer_views[i]));
        out->local_framebuffers[i] =
            framebuffer_create(ctx, out->render_pass, VK_NULL_HANDLE, out->local_layer_views[i], extent);
    }
    out->local_ready = false; /* a new image: undefined, nothing kept */
    memset(out->local_kept, 0, sizeof(out->local_kept));
}

void shadow_map_forget(ShadowMap* sm) {
    memset(sm->local_kept, 0, sizeof(sm->local_kept));
    memset(sm->cascade_kept, 0, sizeof(sm->cascade_kept));
}

static void destroy_local_layers(GpuContext* ctx, ShadowMap* sm) {
    for (uint32_t i = 0; i < LOCAL_SHADOW_LAYERS; ++i) {
        vkDestroyFramebuffer(ctx->device, sm->local_framebuffers[i], NULL);
        vkDestroyImageView(ctx->device, sm->local_layer_views[i], NULL);
    }
    gpu_image_destroy(ctx, &sm->local_image);
}

void shadow_map_create(GpuContext* ctx, ShadowMap* out) {
    memset(out, 0, sizeof(*out));
    out->cascades = SHADOW_CASCADE_COUNT;
    out->size = SHADOW_MAP_SIZE;
    /* D16 is guaranteed to work as a sampled depth attachment; D32 is more
     * precise and nearly universal. */
    VkFormatFeatureFlags needed =
        VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    out->format = format_supports(ctx, VK_FORMAT_D32_SFLOAT, needed) ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_D16_UNORM;
    /* Linear filtering of a comparison sampler blends four depth tests:
     * free 2x2 percentage-closer filtering, where the format allows it. */
    bool linear = format_supports(ctx, out->format, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);

    AttachmentDesc depth = {out->format, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
                            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    out->render_pass = render_pass_create(ctx, NULL, &depth);
    create_layers(ctx, out);
    out->local_size = LOCAL_SHADOW_SIZE;
    out->cache = true;
    create_local_layers(ctx, out);

    VkSamplerCreateInfo sampler = {
        .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
        /* Outside the map counts as lit (depth 1 = nothing in the way). */
        .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
        .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
        .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        .borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE,
        /* Lit when the surface is no farther from the sun than the nearest caster. */
        .compareEnable = VK_TRUE,
        .compareOp = VK_COMPARE_OP_LESS_OR_EQUAL,
        .maxLod = 0.0f,
    };
    VK_CHECK(vkCreateSampler(ctx->device, &sampler, NULL, &out->sampler));
    LOG_INFO("Shadow maps: %u cascades of %ux%u, %s%s", out->cascades, out->size, out->size,
             out->format == VK_FORMAT_D32_SFLOAT ? "D32" : "D16", linear ? "" : " (no linear filtering)");
}

bool shadow_map_set_quality(GpuContext* ctx, ShadowMap* sm, uint32_t cascades, uint32_t size) {
    if (cascades < 1) cascades = 1;
    if (cascades > SHADOW_CASCADE_COUNT) cascades = SHADOW_CASCADE_COUNT;
    if (size < 256) size = 256;
    if (size > ctx->properties.limits.maxImageDimension2D) size = ctx->properties.limits.maxImageDimension2D;
    bool resized = size != sm->size;
    if (cascades != sm->cascades || resized) LOG_INFO("Shadow maps: %u cascades of %ux%u", cascades, size, size);
    sm->cascades = cascades;
    if (resized) {
        destroy_layers(ctx, sm);
        sm->size = size;
        create_layers(ctx, sm);
    }
    return resized;
}

bool shadow_map_set_local_size(GpuContext* ctx, ShadowMap* sm, uint32_t size) {
    if (size > 0 && size < 128) size = 128;
    if (size > ctx->properties.limits.maxImageDimension2D) size = ctx->properties.limits.maxImageDimension2D;
    if (size == sm->local_size) return false;
    if (size) LOG_INFO("Light shadows: %u layers of %ux%u", LOCAL_SHADOW_LAYERS, size, size);
    else LOG_INFO("Light shadows: off");
    destroy_local_layers(ctx, sm);
    sm->local_size = size;
    create_local_layers(ctx, sm);
    return true;
}

void shadow_map_destroy(GpuContext* ctx, ShadowMap* sm) {
    vkDestroySampler(ctx->device, sm->sampler, NULL);
    destroy_local_layers(ctx, sm);
    destroy_layers(ctx, sm);
    vkDestroyRenderPass(ctx->device, sm->render_pass, NULL);
}

void shadow_map_create_pipelines(GpuContext* ctx, ShadowMap* sm, const VkDescriptorSetLayout set_layouts[2]) {
    /* Only position and UV are read. */
    VkVertexInputAttributeDescription attributes[2] = {k_vertex_attributes[0], k_vertex_attributes[2]};
    VkPushConstantRange push = {.stageFlags = VK_SHADER_STAGE_VERTEX_BIT, .size = sizeof(Mat4)};
    PipelineDesc desc = {
        .vertex_shader_path = SHADER_DIR "/shadow.vert.spv",
        .vertex_bindings = &k_vertex_binding,
        .vertex_binding_count = 1,
        .vertex_attributes = attributes,
        .vertex_attribute_count = 2,
        .set_layouts = set_layouts,
        .set_layout_count = 2,
        .push_constant_ranges = &push,
        .push_constant_range_count = 1,
        .render_pass = sm->render_pass,
        .depth_test = true,
        .depth_write = true,
        .depth_bias_constant = SHADOW_BIAS_CONSTANT,
        .depth_bias_slope = SHADOW_BIAS_SLOPE,
    };
    pipeline_create(ctx, &desc, &sm->opaque_pipeline);
    desc.fragment_shader_path = SHADER_DIR "/shadow_mask.frag.spv";
    pipeline_create(ctx, &desc, &sm->masked_pipeline);
}

void shadow_map_destroy_pipelines(GpuContext* ctx, ShadowMap* sm) {
    pipeline_destroy(ctx, &sm->opaque_pipeline);
    pipeline_destroy(ctx, &sm->masked_pipeline);
}

/* ---------------------------------------------------------------------------
 * Cascade fitting
 * ------------------------------------------------------------------------- */

static Vec3 transform_point(Mat4 m, Vec3 p) {
    Vec4 r = mat4_mul_vec4(m, vec4_from_vec3(p, 1.0f));
    return vec3(r.x, r.y, r.z);
}

void shadow_compute_cascades(const ShadowMap* sm, const Camera* camera, float aspect, Vec3 sun_direction,
                             float distance, bool has_scene_bounds, Vec3 scene_min, Vec3 scene_max,
                             ShadowCascades* out) {
    const int count = (int)sm->cascades;
    memset(out, 0, sizeof(*out));
    float near_z = camera->near_z;
    float far_z = distance < camera->far_z ? distance : camera->far_z;
    if (far_z <= near_z) far_z = near_z * 2.0f;

    /* Light space only rotates, so a cascade's texel grid stays fixed in
     * the world as the camera moves (see the snapping below). */
    Vec3 to_sun = vec3_normalize(sun_direction);
    Vec3 up = fabsf(to_sun.y) > 0.99f ? vec3(0.0f, 0.0f, 1.0f) : vec3(0.0f, 1.0f, 0.0f);
    out->light_view = mat4_look_at(vec3(0.0f, 0.0f, 0.0f), vec3_scale(to_sun, -1.0f), up);

    /* Range of the scene along the light direction: everything in it may
     * cast a shadow into any cascade. */
    float scene_near_z = -INFINITY;
    if (has_scene_bounds) {
        Vec3 ls_min, ls_max;
        aabb_transform(out->light_view, scene_min, scene_max, &ls_min, &ls_max);
        scene_near_z = ls_max.z; /* light space looks down -z: larger z = closer to the sun */
    }

    Vec3 forward = vec3_normalize(vec3_sub(camera->target, camera->position));
    Vec3 right = vec3_normalize(vec3_cross(forward, camera->up));
    Vec3 cam_up = vec3_cross(right, forward);
    float tan_y = tanf(camera->fov_y_radians * 0.5f);
    float tan_x = tan_y * aspect;

    float slice_near = near_z;
    for (int i = 0; i < count; ++i) {
        float f = (float)(i + 1) / (float)count;
        float log_split = near_z * powf(far_z / near_z, f);
        float even_split = near_z + (far_z - near_z) * f;
        float slice_far = CASCADE_SPLIT_LAMBDA * log_split + (1.0f - CASCADE_SPLIT_LAMBDA) * even_split;
        if (i == count - 1) slice_far = far_z;

        /* Bounding sphere of the frustum slice. Its size depends only on the
         * slice's shape, not on where the camera looks, so the cascade
         * doesn't change size (and its shadows don't shimmer) as it turns. */
        Vec3 corners[8];
        Vec3 center = vec3(0.0f, 0.0f, 0.0f);
        for (int k = 0; k < 8; ++k) {
            float d = (k & 4) ? slice_far : slice_near;
            float sx = (k & 1) ? 1.0f : -1.0f, sy = (k & 2) ? 1.0f : -1.0f;
            corners[k] = vec3_add(vec3_add(camera->position, vec3_scale(forward, d)),
                                  vec3_add(vec3_scale(right, sx * tan_x * d), vec3_scale(cam_up, sy * tan_y * d)));
            center = vec3_add(center, corners[k]);
        }
        center = vec3_scale(center, 1.0f / 8.0f);
        float radius = 0.0f;
        for (int k = 0; k < 8; ++k) {
            float len = vec3_length(vec3_sub(corners[k], center));
            if (len > radius) radius = len;
        }
        radius = ceilf(radius * 16.0f) / 16.0f; /* hide float noise */

        /* Snap the centre to whole texels: moving the camera then slides the
         * cascade by whole texels, so shadow edges don't crawl. Its depth
         * too, so that a camera moving less than a texel leaves the cascade
         * exactly as it was, and its kept depths can be used again (see
         * shadow_record). Rounding down moves the box away from the sun:
         * the far side still reaches every receiver, and the near side
         * moves by less than its margin below. */
        float texel = 2.0f * radius / (float)sm->size;
        Vec3 c = transform_point(out->light_view, center);
        c.x = floorf(c.x / texel) * texel;
        c.y = floorf(c.y / texel) * texel;
        c.z = floorf(c.z / texel) * texel;

        float near_plane_z = c.z + radius; /* closest to the sun */
        float far_plane_z = c.z - radius;
        if (scene_near_z > near_plane_z) near_plane_z = scene_near_z;
        /* A little margin so casters touching the near plane aren't clipped. */
        near_plane_z += radius * 0.01f;

        Mat4 proj = mat4_ortho(c.x - radius, c.x + radius, c.y - radius, c.y + radius, -near_plane_z, -far_plane_z);
        out->view_proj[i] = mat4_mul(proj, out->light_view);
        out->split_far[i] = slice_far;
        out->texel_size[i] = texel;
        out->box_min[i] = (Vec2){c.x - radius, c.y - radius};
        out->box_max[i] = (Vec2){c.x + radius, c.y + radius};
        out->far_z[i] = far_plane_z;
        slice_near = slice_far;
    }
    for (int i = count; i < SHADOW_CASCADE_COUNT; ++i) {
        out->view_proj[i] = out->view_proj[count - 1];
        out->split_far[i] = out->split_far[count - 1];
        out->texel_size[i] = out->texel_size[count - 1];
        out->box_min[i] = out->box_min[count - 1];
        out->box_max[i] = out->box_max[count - 1];
        out->far_z[i] = out->far_z[count - 1];
    }
}

/* ---------------------------------------------------------------------------
 * Local light layers
 * ------------------------------------------------------------------------- */

/* The shader softens shadow edges with taps up to 1.5 texels from the point
 * it looks up, and the lookup itself moves along the normal by about a texel
 * (see mesh.frag). Near the edge of a layer those reads would fall off it,
 * so each view is widened by this many texels on every side. For a point
 * light, that means the six faces overlap a little: the shader picks the
 * face from the direction alone, and its taps stay on that face. */
#define LOCAL_SHADOW_MARGIN_TEXELS 3.0f
/* The near plane, as a fraction of the light's range. Closer is less precise
 * in depth everywhere; casters nearer than this to the light are clipped. */
#define LOCAL_SHADOW_NEAR 0.01f

void shadow_local_layers(const ShadowMap* sm, LocalShadows* out, uint32_t light_index, uint32_t first_layer,
                         bool point, Vec3 position, Vec3 direction, float outer_cone, float range) {
    float size = (float)sm->local_size;
    /* How much wider than the area it must cover the view is: the covered
     * part spans size - 2 * margin texels of the size. */
    float widen = size / (size - 2.0f * LOCAL_SHADOW_MARGIN_TEXELS);
    float near_z = range * LOCAL_SHADOW_NEAR;
    /* A cube face covers 45 degrees each side of its axis (tan = 1). */
    float tan_half = point ? widen : tanf(outer_cone) * widen;
    Mat4 proj = mat4_perspective(2.0f * atanf(tan_half), 1.0f, near_z, range);
    float texel_scale = 2.0f * tan_half / size; /* a texel's size at distance 1 */

    /* Point lights: +X, -X, +Y, -Y, +Z, -Z, the order mesh.frag picks faces in.
     * The "up" of each face only has to differ from its direction. */
    static const Vec3 face_dirs[LOCAL_SHADOW_POINT_FACES] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0},
                                                              {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    uint32_t count = point ? LOCAL_SHADOW_POINT_FACES : 1;
    for (uint32_t i = 0; i < count; ++i) {
        Vec3 dir = point ? face_dirs[i] : vec3_normalize(direction);
        Vec3 up = fabsf(dir.y) > 0.99f ? vec3(0.0f, 0.0f, 1.0f) : vec3(0.0f, 1.0f, 0.0f);
        Mat4 view = mat4_look_at(position, vec3_add(position, dir), up);
        uint32_t layer = first_layer + i;
        out->view_proj[layer] = mat4_mul(proj, view);
        out->light_position[layer] = position;
        out->range[layer] = range;
    }
    if (first_layer + count > out->layer_count) out->layer_count = first_layer + count;
    uint32_t n = out->light_count++;
    out->light_index[n] = light_index;
    out->first_layer[n] = first_layer;
    out->texel_scale[n] = texel_scale;
    out->cube[n] = point;
}

/* ---------------------------------------------------------------------------
 * Recording
 * ------------------------------------------------------------------------- */

/* Whether a caster is drawn into a layer; `user` is the test's own data. */
typedef bool (*CasterTest)(const FrameDraw* fd, const void* user, uint32_t layer);

/* Draws every opaque and alpha-masked primitive queued this frame that
 * `test` accepts, with `view_proj`, into the render pass that's begun. */
static void record_casters(Renderer* r, VkCommandBuffer cmd, Mat4 view_proj, CasterTest test, const void* user,
                           uint32_t layer) {
    ShadowMap* sm = &r->shadows;
    /* Both faces cast (the pipelines cull nothing): single-sided geometry
     * (leaves, planes) needs it, and the bias handles the acne. */
    const Pipeline* bound_pipeline = NULL;
    const Material* bound_material = NULL;
    VkBuffer bound_vertices = VK_NULL_HANDLE, bound_indices = VK_NULL_HANDLE;
    for (uint32_t i = 0; i < r->draw_count; ++i) {
        const FrameDraw* fd = &r->draws[i];
        const Material* mat = fd->material;
        /* Transparent and transmissive surfaces don't cast shadows (yet). */
        if (!material_is_solid(mat)) continue;
        if (!test(fd, user, layer)) continue;

        if (fd->vertex_buffer != bound_vertices) {
            VkDeviceSize offset = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &fd->vertex_buffer, &offset);
            bound_vertices = fd->vertex_buffer;
        }
        if (fd->index_buffer != bound_indices) {
            vkCmdBindIndexBuffer(cmd, fd->index_buffer, 0, VK_INDEX_TYPE_UINT32);
            bound_indices = fd->index_buffer;
        }
        bool masked = mat->alpha_mode == ALPHA_MODE_MASK;
        const Pipeline* pipeline = masked ? &sm->masked_pipeline : &sm->opaque_pipeline;
        if (pipeline != bound_pipeline) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->handle);
            bound_pipeline = pipeline;
        }
        /* Both pipelines share a layout, so set 1 survives switching. */
        if (masked && mat != bound_material) {
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->layout, 1, 1, &mat->set, 0,
                                    NULL);
            bound_material = mat;
        }
        Mat4 mvp = mat4_mul(view_proj, fd->world);
        vkCmdPushConstants(cmd, pipeline->layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(mvp), &mvp);
        vkCmdDrawIndexed(cmd, fd->primitive->index_count, 1, fd->primitive->first_index, fd->vertex_offset, 0);
    }
}

static bool cascade_sees(const ShadowCascades* cascades, int c, Vec3 ls_min, Vec3 ls_max) {
    return ls_max.x >= cascades->box_min[c].x && ls_min.x <= cascades->box_max[c].x &&
           ls_max.y >= cascades->box_min[c].y && ls_min.y <= cascades->box_max[c].y &&
           ls_max.z >= cascades->far_z[c]; /* not entirely beyond the farthest receiver */
}

static bool cascade_caster(const FrameDraw* fd, const void* user, uint32_t cascade) {
    const ShadowCascades* cascades = user;
    Vec3 ls_min, ls_max;
    aabb_transform(mat4_mul(cascades->light_view, fd->world), fd->local_min, fd->local_max, &ls_min, &ls_max);
    return cascade_sees(cascades, (int)cascade, ls_min, ls_max);
}

/* Moves all `layers` of a shadow image between being drawn and being
 * sampled. The previous frame may still be reading it before a pass: wait
 * for that, then discard the old contents. */
/* The maps are read by fragment shaders and, for the fog and the particles,
 * by compute shaders. */
static const VkPipelineStageFlags k_readers = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;

static void barrier_to_draw(VkCommandBuffer cmd, VkImage image, uint32_t layers) {
    gpu_image_barrier_raw(cmd, image, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, layers, k_readers,
                          VK_ACCESS_SHADER_READ_BIT,
                          VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
}

static void barrier_to_sample(VkCommandBuffer cmd, VkImage image, uint32_t layers) {
    gpu_image_barrier_raw(cmd, image, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, layers,
                          VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, k_readers,
                          VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

/* With nothing to draw, the shader won't look at the image, but it must
 * still be in the layout the descriptor promises. No need to clear it. */
static void barrier_unused(VkCommandBuffer cmd, VkImage image, uint32_t layers) {
    gpu_image_barrier_raw(cmd, image, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, layers, k_readers, VK_ACCESS_SHADER_READ_BIT,
                          k_readers, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

/* One depth-only pass into `framebuffer` (a layer) of `size` texels. */
static void begin_layer(VkCommandBuffer cmd, const ShadowMap* sm, VkFramebuffer framebuffer, uint32_t size) {
    VkClearValue clear = {.depthStencil = {1.0f, 0}};
    VkRect2D scissor = {{0, 0}, {size, size}};
    render_pass_begin(cmd, sm->render_pass, framebuffer, scissor.extent, &clear, 1);
    VkViewport viewport = {.width = (float)size, .height = (float)size, .maxDepth = 1.0f};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
}

/* FNV-1a, 64 bits: a cheap fingerprint of some bytes, continuing `h`. */
static uint64_t hash_bytes(uint64_t h, const void* data, size_t size) {
    const uint8_t* p = data;
    for (size_t i = 0; i < size; ++i) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

/* A fingerprint of everything that decides what a layer holds: the view
 * from the light (and `extra`, what else the caster test reads), then each
 * caster drawn into it (which primitive, with which material, from which
 * buffers, where). If two frames give the same one, they'd draw the same
 * depths, so the layer can be kept. False if a caster is skinned or
 * morphed: its vertices change in place every frame, where no fingerprint
 * of the draw would see it. */
static bool layer_signature(const Renderer* r, Mat4 view_proj, const void* extra, size_t extra_size, CasterTest test,
                            const void* user, uint32_t layer, uint64_t* out) {
    uint64_t h = 14695981039346656037ull;
    h = hash_bytes(h, &view_proj, sizeof(Mat4));
    h = hash_bytes(h, extra, extra_size);
    for (uint32_t i = 0; i < r->draw_count; ++i) {
        const FrameDraw* fd = &r->draws[i];
        if (!material_is_solid(fd->material) || !test(fd, user, layer)) continue;
        if (fd->deformed) return false;
        h = hash_bytes(h, &fd->primitive, sizeof(fd->primitive));
        h = hash_bytes(h, &fd->material, sizeof(fd->material));
        h = hash_bytes(h, &fd->world, sizeof(Mat4));
        h = hash_bytes(h, &fd->vertex_buffer, sizeof(fd->vertex_buffer));
        h = hash_bytes(h, &fd->index_buffer, sizeof(fd->index_buffer));
        h = hash_bytes(h, &fd->vertex_offset, sizeof(fd->vertex_offset));
    }
    *out = h;
    return true;
}

/* One layer between being sampled and being drawn. Its old contents are
 * dropped (UNDEFINED): it's about to be cleared. The other layers keep
 * theirs, which is the point. */
static void layer_to_draw(VkCommandBuffer cmd, VkImage image, uint32_t layer) {
    gpu_image_barrier_layers(cmd, image, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, layer, 1, k_readers,
                             VK_ACCESS_SHADER_READ_BIT,
                             VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                             VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                             VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
}

static void layer_to_sample(VkCommandBuffer cmd, VkImage image, uint32_t layer) {
    gpu_image_barrier_layers(cmd, image, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, layer, 1,
                             VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                             VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, k_readers, VK_ACCESS_SHADER_READ_BIT,
                             VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

void shadow_record(Renderer* r, VkCommandBuffer cmd, const ShadowCascades* cascades, bool draw_casters) {
    ShadowMap* sm = &r->shadows;
    sm->cascades_drawn = 0;
    if (!draw_casters) {
        /* Every layer to the layout the descriptor promises, contents
         * dropped. */
        barrier_unused(cmd, sm->image.handle, SHADOW_CASCADE_COUNT);
        sm->cascade_ready = true;
        memset(sm->cascade_kept, 0, sizeof(sm->cascade_kept));
        return;
    }
    if (!sm->cascade_ready) {
        barrier_unused(cmd, sm->image.handle, SHADOW_CASCADE_COUNT);
        sm->cascade_ready = true;
    }
    /* As for the local lights' layers (see shadow_record_local): a cascade
     * is drawn again only if its fingerprint changed. The cascades follow
     * the camera, so that is every frame it moves; a still camera over a
     * still scene draws none. Besides the view, the caster test reads the
     * cascade's box, which goes in the fingerprint too. */
    for (uint32_t c = 0; c < sm->cascades; ++c) {
        struct {
            Vec2 box_min, box_max;
            float far_z;
        } extra = {cascades->box_min[c], cascades->box_max[c], cascades->far_z[c]};
        uint64_t signature = 0;
        bool stable = layer_signature(r, cascades->view_proj[c], &extra, sizeof(extra), cascade_caster, cascades, c,
                                      &signature);
        if (sm->cache && stable && sm->cascade_kept[c] && sm->cascade_signature[c] == signature) continue;
        layer_to_draw(cmd, sm->image.handle, c);
        begin_layer(cmd, sm, sm->framebuffers[c], sm->size);
        record_casters(r, cmd, cascades->view_proj[c], cascade_caster, cascades, c);
        vkCmdEndRenderPass(cmd);
        layer_to_sample(cmd, sm->image.handle, c);
        sm->cascade_kept[c] = stable;
        sm->cascade_signature[c] = signature;
        ++sm->cascades_drawn;
    }
}

/* A caster in a local light's layer: inside the layer's view, and not
 * around the light itself. Lamps put a bulb (or the demo a glowing marker)
 * where the light is; it would hide everything around it. */
static bool any_caster(const FrameDraw* fd, const void* user, uint32_t layer) {
    (void)fd;
    (void)user;
    (void)layer;
    return true;
}

void shadow_record_view(Renderer* r, VkCommandBuffer cmd, VkImage image, VkFramebuffer framebuffer, uint32_t size,
                        Mat4 view_proj) {
    barrier_to_draw(cmd, image, 1);
    begin_layer(cmd, &r->shadows, framebuffer, size);
    record_casters(r, cmd, view_proj, any_caster, NULL, 0);
    vkCmdEndRenderPass(cmd);
    barrier_to_sample(cmd, image, 1);
}

static bool local_caster(const FrameDraw* fd, const void* user, uint32_t layer) {
    const LocalShadows* local = user;
    Vec3 p = local->light_position[layer];
    if (p.x >= fd->world_min.x && p.x <= fd->world_max.x && p.y >= fd->world_min.y && p.y <= fd->world_max.y &&
        p.z >= fd->world_min.z && p.z <= fd->world_max.z) {
        return false;
    }
    Vec4 planes[6];
    frustum_planes(local->view_proj[layer], planes);
    return box_visible(planes, fd->world_min, fd->world_max);
}

void shadow_record_local(Renderer* r, VkCommandBuffer cmd, const LocalShadows* local) {
    ShadowMap* sm = &r->shadows;
    sm->local_drawn = 0;
    /* The image stays in the layout the shaders read it in between frames,
     * every layer of it; it only has to get there once. */
    if (!sm->local_ready) {
        barrier_unused(cmd, sm->local_image.handle, LOCAL_SHADOW_LAYERS);
        sm->local_ready = true;
    }
    if (!sm->local_size) return;
    /* A layer is drawn only if what it would draw changed since it was last
     * drawn; layers no light uses this frame aren't drawn and keep what they
     * had, for a light that comes back. The barriers are per layer, so the
     * kept ones are never touched (and a frame where nothing changed
     * records nothing at all). The previous frame may still be reading a
     * layer about to be drawn: layer_to_draw waits for that. */
    for (uint32_t layer = 0; layer < local->layer_count; ++layer) {
        uint64_t signature = 0;
        bool stable = layer_signature(r, local->view_proj[layer], NULL, 0, local_caster, local, layer, &signature);
        if (sm->cache && stable && sm->local_kept[layer] && sm->local_signature[layer] == signature) continue;
        layer_to_draw(cmd, sm->local_image.handle, layer);
        begin_layer(cmd, sm, sm->local_framebuffers[layer], sm->local_size);
        record_casters(r, cmd, local->view_proj[layer], local_caster, local, layer);
        vkCmdEndRenderPass(cmd);
        layer_to_sample(cmd, sm->local_image.handle, layer);
        sm->local_kept[layer] = stable;
        sm->local_signature[layer] = signature;
        ++sm->local_drawn;
    }
}
