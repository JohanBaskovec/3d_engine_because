#include "render/shadows.h"

#include <math.h>
#include <string.h>

#include "core/log.h"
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

void shadow_map_create(GpuContext* ctx, ShadowMap* out) {
    memset(out, 0, sizeof(*out));
    /* D16 is guaranteed to work as a sampled depth attachment; D32 is more
     * precise and nearly universal. */
    VkFormatFeatureFlags needed =
        VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    out->format = format_supports(ctx, VK_FORMAT_D32_SFLOAT, needed) ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_D16_UNORM;
    /* Linear filtering of a comparison sampler blends four depth tests:
     * free 2x2 percentage-closer filtering, where the format allows it. */
    bool linear = format_supports(ctx, out->format, VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);

    gpu_image_create_array(ctx, (VkExtent2D){SHADOW_MAP_SIZE, SHADOW_MAP_SIZE}, SHADOW_CASCADE_COUNT, out->format,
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
    LOG_INFO("Shadow maps: %u cascades of %ux%u, %s%s", SHADOW_CASCADE_COUNT, SHADOW_MAP_SIZE, SHADOW_MAP_SIZE,
             out->format == VK_FORMAT_D32_SFLOAT ? "D32" : "D16", linear ? "" : " (no linear filtering)");
}

void shadow_map_destroy(GpuContext* ctx, ShadowMap* sm) {
    vkDestroySampler(ctx->device, sm->sampler, NULL);
    for (uint32_t i = 0; i < SHADOW_CASCADE_COUNT; ++i) vkDestroyImageView(ctx->device, sm->layer_views[i], NULL);
    gpu_image_destroy(ctx, &sm->image);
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
        .color_format = VK_FORMAT_UNDEFINED,
        .depth_format = sm->format,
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

void aabb_transform(Mat4 m, Vec3 local_min, Vec3 local_max, Vec3* out_min, Vec3* out_max) {
    /* Transform the centre, and grow the half-extents by the absolute
     * values of the matrix (Arvo's method): exact for the box's corners. */
    Vec3 c = vec3_scale(vec3_add(local_min, local_max), 0.5f);
    Vec3 e = vec3_scale(vec3_sub(local_max, local_min), 0.5f);
    float in_c[3] = {c.x, c.y, c.z}, in_e[3] = {e.x, e.y, e.z};
    float out_c[3], out_e[3];
    for (int row = 0; row < 3; ++row) {
        out_c[row] = MAT4_AT(m, row, 3);
        out_e[row] = 0.0f;
        for (int col = 0; col < 3; ++col) {
            out_c[row] += MAT4_AT(m, row, col) * in_c[col];
            out_e[row] += fabsf(MAT4_AT(m, row, col)) * in_e[col];
        }
    }
    *out_min = vec3(out_c[0] - out_e[0], out_c[1] - out_e[1], out_c[2] - out_e[2]);
    *out_max = vec3(out_c[0] + out_e[0], out_c[1] + out_e[1], out_c[2] + out_e[2]);
}

static Vec3 transform_point(Mat4 m, Vec3 p) {
    Vec4 r = mat4_mul_vec4(m, vec4_from_vec3(p, 1.0f));
    return vec3(r.x, r.y, r.z);
}

void shadow_compute_cascades(const Camera* camera, float aspect, Vec3 sun_direction, float distance,
                             bool has_scene_bounds, Vec3 scene_min, Vec3 scene_max, ShadowCascades* out) {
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
    for (int i = 0; i < SHADOW_CASCADE_COUNT; ++i) {
        float f = (float)(i + 1) / SHADOW_CASCADE_COUNT;
        float log_split = near_z * powf(far_z / near_z, f);
        float even_split = near_z + (far_z - near_z) * f;
        float slice_far = CASCADE_SPLIT_LAMBDA * log_split + (1.0f - CASCADE_SPLIT_LAMBDA) * even_split;
        if (i == SHADOW_CASCADE_COUNT - 1) slice_far = far_z;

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
         * cascade by whole texels, so shadow edges don't crawl. */
        float texel = 2.0f * radius / SHADOW_MAP_SIZE;
        Vec3 c = transform_point(out->light_view, center);
        c.x = floorf(c.x / texel) * texel;
        c.y = floorf(c.y / texel) * texel;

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
}

/* ---------------------------------------------------------------------------
 * Recording
 * ------------------------------------------------------------------------- */

static bool cascade_sees(const ShadowCascades* cascades, int c, Vec3 ls_min, Vec3 ls_max) {
    return ls_max.x >= cascades->box_min[c].x && ls_min.x <= cascades->box_max[c].x &&
           ls_max.y >= cascades->box_min[c].y && ls_min.y <= cascades->box_max[c].y &&
           ls_max.z >= cascades->far_z[c]; /* not entirely beyond the farthest receiver */
}

void shadow_record(Renderer* r, VkCommandBuffer cmd, const ShadowCascades* cascades, bool draw_casters) {
    ShadowMap* sm = &r->shadows;
    VkPipelineStageFlags2 depth_stages =
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;

    if (!draw_casters) {
        /* The shader won't look at the map, but it must still be in the
         * layout the descriptor promises. No need to clear it. */
        gpu_image_barrier_raw(cmd, sm->image.handle, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, SHADOW_CASCADE_COUNT,
                              VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                              VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
                              VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        return;
    }

    /* The previous frame may still be reading the map: wait for that, then
     * discard the old contents. */
    gpu_image_barrier_raw(cmd, sm->image.handle, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, SHADOW_CASCADE_COUNT,
                          VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, depth_stages,
                          VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                              VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);

    VkViewport viewport = {.width = (float)SHADOW_MAP_SIZE, .height = (float)SHADOW_MAP_SIZE, .maxDepth = 1.0f};
    VkRect2D scissor = {{0, 0}, {SHADOW_MAP_SIZE, SHADOW_MAP_SIZE}};

    for (int c = 0; c < SHADOW_CASCADE_COUNT; ++c) {
        VkRenderingAttachmentInfo depth = {
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = sm->layer_views[c],
            .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
            .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
            .clearValue = {.depthStencil = {1.0f, 0}},
        };
        VkRenderingInfo rendering = {
            .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
            .renderArea = scissor,
            .layerCount = 1,
            .pDepthAttachment = &depth,
        };
        vkCmdBeginRendering(cmd, &rendering);
        {
            vkCmdSetViewport(cmd, 0, 1, &viewport);
            vkCmdSetScissor(cmd, 0, 1, &scissor);
            /* Both faces cast: single-sided geometry (leaves, planes) needs it,
             * and the bias handles the acne. */
            vkCmdSetCullMode(cmd, VK_CULL_MODE_NONE);
            vkCmdSetFrontFace(cmd, VK_FRONT_FACE_COUNTER_CLOCKWISE);

            const Pipeline* bound_pipeline = NULL;
            const Material* bound_material = NULL;
            for (uint32_t q = 0; q < r->queue_count; ++q) {
                const Model* model = r->queue[q].model;
                bool buffers_bound = false;
                for (uint32_t i = 0; i < model->draw_count; ++i) {
                    const ModelDraw* draw = &model->draws[i];
                    const Primitive* prim = &model->primitives[draw->primitive];
                    const Material* mat = &model->materials[prim->material];
                    /* Transparent surfaces don't cast shadows (yet). */
                    if (mat->alpha_mode == ALPHA_MODE_BLEND) continue;

                    Mat4 world = mat4_mul(r->queue[q].transform, draw->transform);
                    Vec3 ls_min, ls_max;
                    aabb_transform(mat4_mul(cascades->light_view, world), prim->bounds_min, prim->bounds_max,
                                   &ls_min, &ls_max);
                    if (!cascade_sees(cascades, c, ls_min, ls_max)) continue;

                    if (!buffers_bound) {
                        VkDeviceSize offset = 0;
                        vkCmdBindVertexBuffers(cmd, 0, 1, &model->vertex_buffer.handle, &offset);
                        vkCmdBindIndexBuffer(cmd, model->index_buffer.handle, 0, VK_INDEX_TYPE_UINT32);
                        buffers_bound = true;
                    }
                    bool masked = mat->alpha_mode == ALPHA_MODE_MASK;
                    const Pipeline* pipeline = masked ? &sm->masked_pipeline : &sm->opaque_pipeline;
                    if (pipeline != bound_pipeline) {
                        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->handle);
                        bound_pipeline = pipeline;
                    }
                    /* Both pipelines share a layout, so set 1 survives switching. */
                    if (masked && mat != bound_material) {
                        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->layout, 1, 1,
                                                &mat->set, 0, NULL);
                        bound_material = mat;
                    }
                    Mat4 mvp = mat4_mul(cascades->view_proj[c], world);
                    vkCmdPushConstants(cmd, pipeline->layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(mvp), &mvp);
                    vkCmdDrawIndexed(cmd, prim->index_count, 1, prim->first_index, prim->vertex_offset, 0);
                }
            }
        }
        vkCmdEndRendering(cmd);
    }

    gpu_image_barrier_raw(cmd, sm->image.handle, VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, SHADOW_CASCADE_COUNT, depth_stages,
                          VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                          VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}
