#include "render/probes.h"

#include <math.h>
#include <string.h>

#include "core/array.h"
#include "core/log.h"
#include "render/render_pass.h"
#include "render/renderer.h"

/* The compute shader's set 1. */
enum { PROBE_BINDING_ATLAS, PROBE_BINDING_GRID, PROBE_BINDING_COUNT };

static VkImageAspectFlags depth_aspect(VkFormat format) {
    bool stencil = format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT ||
                   format == VK_FORMAT_D16_UNORM_S8_UINT;
    return VK_IMAGE_ASPECT_DEPTH_BIT | (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
}

static void create_descriptors(GpuContext* ctx, LightProbes* p) {
    VkDescriptorSetLayoutBinding faces_binding = {
        .binding = 0,
        .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
        .descriptorCount = 1,
        .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT,
    };
    VkDescriptorSetLayoutCreateInfo faces_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &faces_binding,
    };
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &faces_info, NULL, &p->faces_layout));

    VkDescriptorSetLayoutBinding compute_bindings[PROBE_BINDING_COUNT] = {
        {.binding = PROBE_BINDING_ATLAS, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
         .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
        {.binding = PROBE_BINDING_GRID, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1,
         .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
    };
    VkDescriptorSetLayoutCreateInfo compute_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = (uint32_t)ARRAY_COUNT(compute_bindings),
        .pBindings = compute_bindings,
    };
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &compute_info, NULL, &p->compute_layout));

    /* Per frame in flight: a faces set (one uniform buffer) and a compute
     * set (one sampler, one storage image). */
    uint32_t frames = (uint32_t)ARRAY_COUNT(p->faces_sets);
    VkDescriptorPoolSize sizes[3] = {
        {.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = frames},
        {.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = frames},
        {.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = frames},
    };
    VkDescriptorPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 2 * frames,
        .poolSizeCount = (uint32_t)ARRAY_COUNT(sizes),
        .pPoolSizes = sizes,
    };
    VK_CHECK(vkCreateDescriptorPool(ctx->device, &pool_info, NULL, &p->pool));

    for (uint32_t f = 0; f < frames; ++f) {
        gpu_buffer_create(ctx, sizeof(ProbeFacesData), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          &p->faces_buffers[f]);
        VkDescriptorSetLayout layouts[2] = {p->faces_layout, p->compute_layout};
        VkDescriptorSet sets[2];
        VkDescriptorSetAllocateInfo alloc = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            .descriptorPool = p->pool,
            .descriptorSetCount = 2,
            .pSetLayouts = layouts,
        };
        VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, sets));
        p->faces_sets[f] = sets[0];
        p->compute_sets[f] = sets[1];

        VkDescriptorBufferInfo buffer = {.buffer = p->faces_buffers[f].handle, .range = sizeof(ProbeFacesData)};
        VkDescriptorImageInfo atlas = {.sampler = p->nearest_sampler, .imageView = p->atlas.view,
                                       .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet writes[2] = {
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = p->faces_sets[f], .dstBinding = 0,
             .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &buffer},
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = p->compute_sets[f],
             .dstBinding = PROBE_BINDING_ATLAS, .descriptorCount = 1,
             .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &atlas},
        };
        vkUpdateDescriptorSets(ctx->device, (uint32_t)ARRAY_COUNT(writes), writes, 0, NULL);
    }
}

void probes_create(GpuContext* ctx, VkFormat depth_format, VkFormat shadow_format, VkRenderPass shadow_pass,
                   VkSampler nearest_sampler, const VkDescriptorSetLayout set_layouts[2], LightProbes* out) {
    memset(out, 0, sizeof(*out));
    out->shown = out->writing = out->reading = -1;
    out->nearest_sampler = nearest_sampler;

    /* The grid images are allocated once, at the largest grid: four texels
     * per probe in a row, rows for y, and z stacked below (see
     * probe_irradiance in probe_grid.glsl). Under those, from row
     * PROBE_VIS_TOP, each probe's visibility block, PROBE_VIS_PER_ROW to a
     * row. 288 x 832 texels, 1.8 MiB each. */
    _Static_assert(PROBE_COUNT_MAX % PROBE_VIS_PER_ROW == 0, "whole rows of visibility blocks");
    uint32_t grid_width = PROBE_TEXELS * PROBE_GRID_MAX;
    if (grid_width < PROBE_VIS_BLOCK * PROBE_VIS_PER_ROW) grid_width = PROBE_VIS_BLOCK * PROBE_VIS_PER_ROW;
    VkExtent2D grid_extent = {grid_width,
                              PROBE_VIS_TOP + PROBE_VIS_BLOCK * (PROBE_COUNT_MAX / PROBE_VIS_PER_ROW)};
    for (uint32_t i = 0; i < PROBE_GRID_IMAGES; ++i) {
        gpu_image_create(ctx, grid_extent, 1, PROBE_GRID_FORMAT, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT, &out->grids[i]);
    }

    /* The atlas: a row of six faces per probe in the batch. */
    VkExtent2D atlas_extent = {6 * PROBE_FACE_SIZE, PROBE_BATCH_MAX * PROBE_FACE_SIZE};
    gpu_image_create(ctx, atlas_extent, 1, PROBE_ATLAS_FORMAT,
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                     &out->atlas);
    gpu_image_create(ctx, atlas_extent, 1, depth_format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                     VK_IMAGE_ASPECT_DEPTH_BIT, &out->atlas_depth);
    AttachmentDesc color = {PROBE_ATLAS_FORMAT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
                            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    AttachmentDesc depth = {depth_format, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE,
                            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    out->pass = render_pass_create(ctx, &color, &depth);
    out->framebuffer = framebuffer_create(ctx, out->pass, out->atlas.view, out->atlas_depth.view, atlas_extent);

    /* The bake's sun shadow map covers the whole box at once, unlike the
     * cascades, which follow the camera. Same format as the cascades, so it
     * is drawn with their render pass and pipelines. */
    VkExtent2D shadow_extent = {PROBE_SHADOW_SIZE, PROBE_SHADOW_SIZE};
    gpu_image_create_array(ctx, shadow_extent, 1, 1, shadow_format,
                           VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                           VK_IMAGE_ASPECT_DEPTH_BIT, &out->shadow);
    VkImageViewCreateInfo view_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = out->shadow.handle,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = shadow_format,
        .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT, .levelCount = 1, .layerCount = 1},
    };
    VK_CHECK(vkCreateImageView(ctx->device, &view_info, NULL, &out->shadow_layer_view));
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    VK_CHECK(vkCreateImageView(ctx->device, &view_info, NULL, &out->shadow_array_view));
    out->shadow_framebuffer = framebuffer_create(ctx, shadow_pass, VK_NULL_HANDLE, out->shadow_layer_view, shadow_extent);

    create_descriptors(ctx, out);

    /* Drawing the faces: the mesh shaders' inputs and layout, plus set 2. */
    VkPushConstantRange push_range = {.stageFlags = VK_SHADER_STAGE_VERTEX_BIT, .size = sizeof(MeshPushConstants)};
    VkDescriptorSetLayout bake_layouts[3] = {set_layouts[0], set_layouts[1], out->faces_layout};
    PipelineDesc desc = {
        .vertex_shader_path = SHADER_DIR "/probe.vert.spv",
        .fragment_shader_path = SHADER_DIR "/probe.frag.spv",
        .vertex_bindings = &k_vertex_binding,
        .vertex_binding_count = 1,
        .vertex_attributes = k_vertex_attributes,
        .vertex_attribute_count = VERTEX_ATTRIBUTE_COUNT,
        .set_layouts = bake_layouts,
        .set_layout_count = 3,
        .push_constant_ranges = &push_range,
        .push_constant_range_count = 1,
        .render_pass = out->pass,
        .has_color = true,
        .face_variants = true,
        .depth_test = true,
        .depth_write = true,
    };
    pipeline_create(ctx, &desc, &out->bake_pipeline);
    VkDescriptorSetLayout sh_layouts[3] = {set_layouts[0], out->compute_layout, out->faces_layout};
    pipeline_create_compute(ctx, SHADER_DIR "/probe_sh.comp.spv", sh_layouts, 3, 0, &out->sh_pipeline);
}

void probes_destroy(GpuContext* ctx, LightProbes* p) {
    pipeline_destroy(ctx, &p->bake_pipeline);
    pipeline_destroy(ctx, &p->sh_pipeline);
    for (uint32_t f = 0; f < ARRAY_COUNT(p->faces_buffers); ++f) gpu_buffer_destroy(ctx, &p->faces_buffers[f]);
    vkDestroyDescriptorPool(ctx->device, p->pool, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, p->faces_layout, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, p->compute_layout, NULL);
    vkDestroyFramebuffer(ctx->device, p->shadow_framebuffer, NULL);
    vkDestroyImageView(ctx->device, p->shadow_layer_view, NULL);
    vkDestroyImageView(ctx->device, p->shadow_array_view, NULL);
    gpu_image_destroy(ctx, &p->shadow);
    vkDestroyFramebuffer(ctx->device, p->framebuffer, NULL);
    vkDestroyRenderPass(ctx->device, p->pass, NULL);
    gpu_image_destroy(ctx, &p->atlas);
    gpu_image_destroy(ctx, &p->atlas_depth);
    for (uint32_t i = 0; i < PROBE_GRID_IMAGES; ++i) gpu_image_destroy(ctx, &p->grids[i]);
    memset(p, 0, sizeof(*p));
}

void probes_prepare(LightProbes* p, VkCommandBuffer cmd) {
    if (p->grids_ready) return;
    /* GENERAL is the one layout both storage writes and sampling allow, so
     * the grids never change layout again; barriers only order the work. */
    for (uint32_t i = 0; i < PROBE_GRID_IMAGES; ++i) {
        gpu_image_barrier_raw(cmd, p->grids[i].handle, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1,
                              VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                              VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    }
    p->grids_ready = true;
}

void probes_set_volume(LightProbes* p, Vec3 min, Vec3 max) {
    if (p->has_volume && memcmp(&min, &p->volume_min, sizeof(min)) == 0 &&
        memcmp(&max, &p->volume_max, sizeof(max)) == 0) {
        return;
    }
    p->has_volume = true;
    p->volume_min = min;
    p->volume_max = max;

    /* Cells as close to cubes as the probe budget allows: start a little
     * below the size that would fit PROBE_COUNT_MAX probes in the volume, and
     * grow until the grid fits. Every axis gets at least two probes, so
     * there are always two to blend between. */
    float e[3] = {fmaxf(max.x - min.x, 1e-3f), fmaxf(max.y - min.y, 1e-3f), fmaxf(max.z - min.z, 1e-3f)};
    float size = 0.8f * cbrtf(e[0] * e[1] * e[2] / (float)PROBE_COUNT_MAX);
    for (;;) {
        uint32_t count = 1;
        for (int a = 0; a < 3; ++a) {
            float n = ceilf(e[a] / size);
            p->dims[a] = n < 2.0f ? 2u : n > (float)PROBE_GRID_MAX ? PROBE_GRID_MAX : (uint32_t)n;
            count *= p->dims[a];
        }
        if (count <= PROBE_COUNT_MAX) {
            p->count = count;
            break;
        }
        size *= 1.05f;
    }
    /* Probes at the centres of the cells, not on the box's faces, where
     * they'd often be inside a wall or the floor. */
    p->cell = vec3(e[0] / (float)p->dims[0], e[1] / (float)p->dims[1], e[2] / (float)p->dims[2]);
    p->origin = vec3_add(min, vec3_scale(p->cell, 0.5f));
    p->shown = -1;
    p->restart = true;
    LOG_INFO("Light probes: %ux%ux%u, %.2f x %.2f x %.2f apart", p->dims[0], p->dims[1], p->dims[2], p->cell.x,
             p->cell.y, p->cell.z);
}

void probes_clear_volume(LightProbes* p) {
    p->has_volume = false;
    p->baking = false;
    p->shown = -1;
}

bool probes_in_use(const LightProbes* p) { return p->has_volume && p->batch > 0 && p->shown >= 0; }

/* A grid image that is neither shown nor being read by this round. */
static int32_t free_grid(const LightProbes* p) {
    for (int32_t i = 0; i < PROBE_GRID_IMAGES; ++i) {
        if (i != p->shown && i != p->reading) return i;
    }
    return 0; /* unreachable with three images */
}

static Vec3 probe_position(const LightProbes* p, uint32_t index) {
    uint32_t x = index % p->dims[0];
    uint32_t y = (index / p->dims[0]) % p->dims[1];
    uint32_t z = index / (p->dims[0] * p->dims[1]);
    return vec3_add(p->origin, vec3(p->cell.x * (float)x, p->cell.y * (float)y, p->cell.z * (float)z));
}

/* An orthographic view along the sun's direction, over the box (with a
 * margin: the faces see past it), and deep enough to hold every caster
 * between the sun and the box. */
static void fit_shadow(LightProbes* p, Vec3 sun_direction, Vec3 scene_min, Vec3 scene_max) {
    Vec3 to_sun = vec3_normalize(sun_direction);
    Vec3 up = fabsf(to_sun.y) > 0.99f ? vec3(0.0f, 0.0f, 1.0f) : vec3(0.0f, 1.0f, 0.0f);
    Mat4 light_view = mat4_look_at(vec3(0.0f, 0.0f, 0.0f), vec3_neg(to_sun), up);
    Vec3 margin = vec3_scale(vec3_sub(p->volume_max, p->volume_min), 0.1f);
    Vec3 lo, hi, scene_lo, scene_hi;
    aabb_transform(light_view, vec3_sub(p->volume_min, margin), vec3_add(p->volume_max, margin), &lo, &hi);
    aabb_transform(light_view, scene_min, scene_max, &scene_lo, &scene_hi);
    /* Light space looks down -z: larger z is closer to the sun. */
    float depth = hi.z - lo.z;
    float near_z = fmaxf(hi.z, scene_hi.z) + 0.01f * depth;
    float far_z = lo.z - 0.01f * depth;
    Mat4 proj = mat4_ortho(lo.x, hi.x, lo.y, hi.y, -near_z, -far_z);
    p->shadow_view_proj = mat4_mul(proj, light_view);
    p->shadow_texel = fmaxf(hi.x - lo.x, hi.y - lo.y) / (float)PROBE_SHADOW_SIZE;
}

uint32_t probes_begin_frame(LightProbes* p, Vec3 sun_direction, Vec3 sun_color, float environment_intensity,
                            uint32_t environment_version, bool has_bounds, Vec3 scene_min, Vec3 scene_max,
                            bool hold) {
    if (!p->has_volume || p->batch == 0 || !has_bounds) return 0;
    if (hold) {
        /* Not now: the bake starts over once let go. */
        p->restart = true;
        return 0;
    }
    Vec4 key[3] = {
        vec4_from_vec3(vec3_normalize(sun_direction), 0.0f),
        vec4_from_vec3(sun_color, 0.0f),
        vec4(environment_intensity, 0.0f, 0.0f, 0.0f),
    };
    bool changed = memcmp(key, p->lighting_key, sizeof(key)) != 0 || environment_version != p->environment_version;
    if (changed || p->restart) {
        /* Start over. The last finished grid (if the box is the same) stays
         * in use until the new one is done. */
        memcpy(p->lighting_key, key, sizeof(key));
        p->environment_version = environment_version;
        p->restart = false;
        p->baking = true;
        p->bounce = 0;
        p->next_probe = 0;
        p->reading = -1;
        p->writing = free_grid(p);
        p->shadow_drawn = false;
        p->bake_frames = 0;
        fit_shadow(p, sun_direction, scene_min, scene_max);
    }
    if (!p->baking) return 0;
    uint32_t left = p->count - p->next_probe;
    return left < p->batch ? left : p->batch;
}

/* The six faces of a cube, as cameras: where each looks and which way is up
 * (any up not along the view will do). */
static void face_axes(uint32_t face, Vec3* forward, Vec3* up) {
    Vec3 axes[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    *forward = axes[face];
    *up = face == 2 ? vec3(0.0f, 0.0f, -1.0f) : face == 3 ? vec3(0.0f, 0.0f, 1.0f) : vec3(0.0f, 1.0f, 0.0f);
}

static void fill_faces(LightProbes* p, ProbeFacesData* data, uint32_t batch) {
    /* 90 degrees, square: the six views tile the sphere. The near plane is
     * close, or a probe near a wall would see through it. */
    float cell = fminf(p->cell.x, fminf(p->cell.y, p->cell.z));
    float far_z = 2.0f * vec3_length(vec3_sub(p->volume_max, p->volume_min)) + 10.0f * cell;
    Mat4 proj = mat4_perspective(0.5f * VM_PI, 1.0f, 0.005f * cell, far_z);
    for (uint32_t face = 0; face < 6; ++face) {
        Vec3 forward, up;
        face_axes(face, &forward, &up);
        Vec3 right = vec3_normalize(vec3_cross(forward, up));
        data->face_right[face] = vec4_from_vec3(right, 0.0f);
        data->face_up[face] = vec4_from_vec3(vec3_cross(right, forward), 0.0f);
        data->face_forward[face] = vec4_from_vec3(forward, 0.0f);
    }
    for (uint32_t i = 0; i < batch; ++i) {
        uint32_t index = p->next_probe + i;
        Vec3 eye = probe_position(p, index);
        data->eye[i] = vec4_from_vec3(eye, (float)index);
        for (uint32_t face = 0; face < 6; ++face) {
            Vec3 forward, up;
            face_axes(face, &forward, &up);
            data->view_proj[i * 6 + face] = mat4_mul(proj, mat4_look_at(eye, vec3_add(eye, forward), up));
        }
    }
    data->batch = vec4((float)batch, 0.0f, 0.0f, 0.0f);
}

/* Draws every opaque primitive in view of each face into its tile. */
static void draw_faces(Renderer* r, LightProbes* p, VkCommandBuffer cmd, const ProbeFacesData* data,
                       uint32_t batch) {
    const Pipeline* pipeline = &p->bake_pipeline;
    VkPipeline bound_pipeline = VK_NULL_HANDLE;
    VkBuffer bound_vertices = VK_NULL_HANDLE, bound_indices = VK_NULL_HANDLE;
    const Material* bound_material = NULL;
    for (uint32_t slot = 0; slot < batch * 6; ++slot) {
        uint32_t face = slot % 6, probe = slot / 6;
        VkViewport viewport = {.x = (float)(face * PROBE_FACE_SIZE), .y = (float)(probe * PROBE_FACE_SIZE),
                               .width = PROBE_FACE_SIZE, .height = PROBE_FACE_SIZE, .maxDepth = 1.0f};
        VkRect2D scissor = {{(int32_t)(face * PROBE_FACE_SIZE), (int32_t)(probe * PROBE_FACE_SIZE)},
                            {PROBE_FACE_SIZE, PROBE_FACE_SIZE}};
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        Vec4 planes[6];
        frustum_planes(data->view_proj[slot], planes);
        for (uint32_t i = 0; i < r->draw_count; ++i) {
            const FrameDraw* fd = &r->draws[i];
            const Material* mat = fd->material;
            /* Transparent and transmissive surfaces would need sorting, and
             * mostly let light through: they're left out. */
            if (!material_is_solid(mat)) continue;
            if (!box_visible(planes, fd->world_min, fd->world_max)) continue;
            /* Nothing is culled: the back of a one-sided surface means the
             * probe is inside something (see probe_sh.comp), and the shader
             * needs to see it to say so. */
            VkPipeline variant = pipeline_face_variant(pipeline, true, fd->mirrored);
            if (variant != bound_pipeline) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, variant);
                bound_pipeline = variant;
            }
            if (fd->vertex_buffer != bound_vertices) {
                VkDeviceSize offset = 0;
                vkCmdBindVertexBuffers(cmd, 0, 1, &fd->vertex_buffer, &offset);
                bound_vertices = fd->vertex_buffer;
            }
            if (fd->index_buffer != bound_indices) {
                vkCmdBindIndexBuffer(cmd, fd->index_buffer, 0, VK_INDEX_TYPE_UINT32);
                bound_indices = fd->index_buffer;
            }
            if (mat != bound_material) {
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->layout, 1, 1, &mat->set, 0,
                                        NULL);
                bound_material = mat;
            }
            MeshPushConstants pc = {.model = fd->world, .normal_matrix = mat4_normal_matrix(fd->world)};
            MAT4_AT(pc.normal_matrix, 3, 3) = fd->mirrored ? -1.0f : 1.0f;
            vkCmdPushConstants(cmd, pipeline->layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), &pc);
            /* The instance number tells the shaders which face this is, and
             * whether the surface is one-sided (see probe.vert). */
            uint32_t instance = slot * 2 + (mat->double_sided ? 0u : 1u);
            vkCmdDrawIndexed(cmd, fd->primitive->index_count, 1, fd->primitive->first_index, fd->vertex_offset,
                             instance);
        }
    }
}

void probes_record(Renderer* r, LightProbes* p, VkCommandBuffer cmd, uint32_t frame, VkDescriptorSet bake_set,
                   uint32_t batch) {
    GpuContext* ctx = &r->ctx;
    if (!p->shadow_drawn) {
        shadow_record_view(r, cmd, p->shadow.handle, p->shadow_framebuffer, PROBE_SHADOW_SIZE, p->shadow_view_proj);
        p->shadow_drawn = true;
    }

    ProbeFacesData* data = p->faces_buffers[frame].mapped;
    fill_faces(p, data, batch);
    VkImageView target = p->grids[p->writing].view;
    if (p->compute_target[frame] != target) {
        /* This frame's set isn't in use: its last submission has finished. */
        VkDescriptorImageInfo info = {.imageView = target, .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet write = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                      .dstSet = p->compute_sets[frame],
                                      .dstBinding = PROBE_BINDING_GRID,
                                      .descriptorCount = 1,
                                      .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                      .pImageInfo = &info};
        vkUpdateDescriptorSets(ctx->device, 1, &write, 0, NULL);
        p->compute_target[frame] = target;
    }

    /* The atlas is shared by the frames in flight: wait for the previous
     * batch's sums to finish reading it. */
    gpu_image_barrier_raw(cmd, p->atlas.handle, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkPipelineStageFlags depth_stages =
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    gpu_image_barrier_raw(cmd, p->atlas_depth.handle, depth_aspect(p->atlas_depth.format), 0, 1, 1, depth_stages, 0,
                          depth_stages,
                          VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);

    /* Alpha 1e4 marks texels nothing was drawn on: the sky, far away
     * (probe_sh.comp). Drawn texels hold their distance there. */
    VkClearValue clears[2] = {{.color = {{0.0f, 0.0f, 0.0f, 1e4f}}}, {.depthStencil = {1.0f, 0}}};
    render_pass_begin(cmd, p->pass, p->framebuffer, p->atlas.extent, clears, 2);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p->bake_pipeline.layout, 0, 1, &bake_set, 0, NULL);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p->bake_pipeline.layout, 2, 1, &p->faces_sets[frame],
                            0, NULL);
    draw_faces(r, p, cmd, data, batch);
    vkCmdEndRenderPass(cmd);

    gpu_image_barrier_raw(cmd, p->atlas.handle, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1,
                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT,
                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    /* The grid image being written may have been shown by frames still in
     * flight (an earlier bake): let them finish reading it. */
    VkPipelineStageFlags readers = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    gpu_image_barrier_raw(cmd, p->grids[p->writing].handle, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1, readers, 0,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL,
                          VK_IMAGE_LAYOUT_GENERAL);

    /* One workgroup per probe sums its six faces into the grid. */
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p->sh_pipeline.handle);
    VkDescriptorSet sets[3] = {bake_set, p->compute_sets[frame], p->faces_sets[frame]};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p->sh_pipeline.layout, 0, 3, sets, 0, NULL);
    vkCmdDispatch(cmd, batch, 1, 1);

    /* Read by the next round's faces, and once finished by the shading. */
    gpu_image_barrier_raw(cmd, p->grids[p->writing].handle, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT, readers,
                          VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
}

void probes_end_frame(LightProbes* p, uint32_t batch) {
    if (batch == 0) return;
    p->next_probe += batch;
    ++p->bake_frames;
    if (p->next_probe < p->count) return;
    /* A round is done: the next one reads it. */
    p->reading = p->writing;
    p->next_probe = 0;
    if (++p->bounce < PROBE_BOUNCES) {
        p->writing = free_grid(p);
        return;
    }
    p->shown = p->writing;
    p->reading = p->writing = -1;
    p->baking = false;
    LOG_INFO("Light probes: %u baked in %u frames (%u bounces)", p->count, p->bake_frames, PROBE_BOUNCES);
}
