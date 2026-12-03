#include "render/renderer.h"

#include <string.h>

#include "core/log.h"

typedef struct MeshPushConstants {
    Mat4 model;
    Mat4 normal_matrix;
} MeshPushConstants;

static const VkClearColorValue k_clear_color = {{0.02f, 0.02f, 0.03f, 1.0f}};

static VkImageAspectFlags depth_aspect(VkFormat format) {
    bool has_stencil = format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT;
    return VK_IMAGE_ASPECT_DEPTH_BIT | (has_stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
}

/* ---------------------------------------------------------------------------
 * Setup
 * ------------------------------------------------------------------------- */

static void create_frames(Renderer* r) {
    GpuContext* ctx = &r->ctx;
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
    }
}

static void create_descriptors(Renderer* r) {
    GpuContext* ctx = &r->ctx;

    VkDescriptorSetLayoutBinding binding = {
        .binding = 0,
        .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
        .descriptorCount = 1,
        .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
    };
    VkDescriptorSetLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding,
    };
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &layout_info, NULL, &r->scene_set_layout));

    VkDescriptorPoolSize pool_size = {
        .type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
        .descriptorCount = FRAMES_IN_FLIGHT,
    };
    VkDescriptorPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = FRAMES_IN_FLIGHT,
        .poolSizeCount = 1,
        .pPoolSizes = &pool_size,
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

        VkDescriptorBufferInfo buffer_info = {
            .buffer = f->scene_buffer.handle,
            .offset = 0,
            .range = sizeof(SceneData),
        };
        VkWriteDescriptorSet write = {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = f->scene_set,
            .dstBinding = 0,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
            .pBufferInfo = &buffer_info,
        };
        vkUpdateDescriptorSets(ctx->device, 1, &write, 0, NULL);
    }
}

static void create_pipelines(Renderer* r) {
    VkPushConstantRange push_range = {
        .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
        .offset = 0,
        .size = sizeof(MeshPushConstants),
    };
    PipelineDesc desc = {
        .vertex_shader_path = SHADER_DIR "/mesh.vert.spv",
        .fragment_shader_path = SHADER_DIR "/mesh.frag.spv",
        .vertex_bindings = &k_vertex_binding,
        .vertex_binding_count = 1,
        .vertex_attributes = k_vertex_attributes,
        .vertex_attribute_count = 3,
        .set_layouts = &r->scene_set_layout,
        .set_layout_count = 1,
        .push_constant_ranges = &push_range,
        .push_constant_range_count = 1,
        .color_format = r->swapchain.format,
        .depth_format = r->swapchain.depth.format,
        .cull_mode = VK_CULL_MODE_BACK_BIT,
    };
    pipeline_create(&r->ctx, &desc, &r->mesh_pipeline);
}

static void recreate_swapchain(Renderer* r) {
    uint32_t w, h;
    window_framebuffer_size(r->window, &w, &h);
    if (w == 0 || h == 0) return; /* minimised: try again later */

    vkDeviceWaitIdle(r->ctx.device);
    Swapchain old = r->swapchain;
    swapchain_create(&r->swapchain, &r->ctx, r->window, old.handle);
    swapchain_destroy(&old, &r->ctx);
    r->window->resized = false;

    if (r->swapchain.format != old.format) {
        pipeline_destroy(&r->ctx, &r->mesh_pipeline);
        create_pipelines(r);
    }
}

void renderer_init(Renderer* r, Window* window, bool enable_validation) {
    memset(r, 0, sizeof(*r));
    r->window = window;
    gpu_context_init(&r->ctx, window, enable_validation);
    swapchain_create(&r->swapchain, &r->ctx, window, VK_NULL_HANDLE);
    create_frames(r);
    create_descriptors(r);
    create_pipelines(r);
    LOG_INFO("Swapchain: %ux%u, %u images", r->swapchain.extent.width, r->swapchain.extent.height,
             r->swapchain.image_count);
}

void renderer_shutdown(Renderer* r) {
    GpuContext* ctx = &r->ctx;
    vkDeviceWaitIdle(ctx->device);

    pipeline_destroy(ctx, &r->mesh_pipeline);
    vkDestroyDescriptorPool(ctx->device, r->descriptor_pool, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, r->scene_set_layout, NULL);
    for (uint32_t i = 0; i < FRAMES_IN_FLIGHT; ++i) {
        FrameData* f = &r->frames[i];
        gpu_buffer_destroy(ctx, &f->scene_buffer);
        vkDestroyFence(ctx->device, f->in_flight, NULL);
        vkDestroySemaphore(ctx->device, f->image_available, NULL);
        vkDestroyCommandPool(ctx->device, f->command_pool, NULL);
    }
    swapchain_destroy(&r->swapchain, ctx);
    gpu_context_shutdown(ctx);
}

float renderer_aspect_ratio(const Renderer* r) {
    VkExtent2D e = r->swapchain.extent;
    return e.height ? (float)e.width / (float)e.height : 1.0f;
}

/* ---------------------------------------------------------------------------
 * Per frame
 * ------------------------------------------------------------------------- */

static void image_barrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect,
                          VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                          VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access,
                          VkImageLayout old_layout, VkImageLayout new_layout) {
    VkImageMemoryBarrier2 barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = src_stage,
        .srcAccessMask = src_access,
        .dstStageMask = dst_stage,
        .dstAccessMask = dst_access,
        .oldLayout = old_layout,
        .newLayout = new_layout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = {.aspectMask = aspect, .levelCount = 1, .layerCount = 1},
    };
    VkDependencyInfo dep = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &barrier,
    };
    vkCmdPipelineBarrier2(cmd, &dep);
}

static SceneData build_scene_data(const Camera* camera, const DirectionalLight* light, float aspect) {
    SceneData s;
    s.view = mat4_look_at(camera->position, camera->target, camera->up);
    s.proj = mat4_perspective(camera->fov_y_radians, aspect, camera->near_z, camera->far_z);
    s.view_proj = mat4_mul(s.proj, s.view);
    s.camera_position = vec4_from_vec3(camera->position, 1.0f);
    s.light_direction = vec4_from_vec3(vec3_normalize(light->direction), 0.0f);
    s.light_color = vec4_from_vec3(light->color, light->intensity);
    s.ambient_color = vec4_from_vec3(light->ambient, 1.0f);
    return s;
}

bool renderer_begin_frame(Renderer* r, const Camera* camera, const DirectionalLight* light) {
    GpuContext* ctx = &r->ctx;

    if (r->window->resized) recreate_swapchain(r);
    uint32_t w, h;
    window_framebuffer_size(r->window, &w, &h);
    if (w == 0 || h == 0) return false;

    FrameData* f = &r->frames[r->frame_index];

    /* Wait until the GPU has finished with this frame's command buffer and uniforms. */
    VK_CHECK(vkWaitForFences(ctx->device, 1, &f->in_flight, VK_TRUE, UINT64_MAX));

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

    SceneData scene = build_scene_data(camera, light, renderer_aspect_ratio(r));
    memcpy(f->scene_buffer.mapped, &scene, sizeof(scene));

    VK_CHECK(vkResetCommandPool(ctx->device, f->command_pool, 0));
    VkCommandBufferBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    VK_CHECK(vkBeginCommandBuffer(f->cmd, &begin));

    VkImage color_image = r->swapchain.images[r->image_index];
    GpuImage* depth = &r->swapchain.depth;

    /* Contents from the previous frame are discarded (UNDEFINED -> attachment). */
    image_barrier(f->cmd, color_image, VK_IMAGE_ASPECT_COLOR_BIT,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_NONE,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    /* The depth image is shared between frames in flight, so also wait for the
     * previous frame's depth writes to finish before clearing it. */
    image_barrier(f->cmd, depth->handle, depth_aspect(depth->format),
                  VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                  VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                  VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                  VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);

    VkRenderingAttachmentInfo color_attachment = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = r->swapchain.views[r->image_index],
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue = {.color = k_clear_color},
    };
    VkRenderingAttachmentInfo depth_attachment = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = depth->view,
        .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .clearValue = {.depthStencil = {1.0f, 0}},
    };
    VkRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = {{0, 0}, r->swapchain.extent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &color_attachment,
        .pDepthAttachment = &depth_attachment,
    };
    vkCmdBeginRendering(f->cmd, &rendering);

    VkViewport viewport = {
        .width = (float)r->swapchain.extent.width,
        .height = (float)r->swapchain.extent.height,
        .maxDepth = 1.0f,
    };
    VkRect2D scissor = {{0, 0}, r->swapchain.extent};
    vkCmdSetViewport(f->cmd, 0, 1, &viewport);
    vkCmdSetScissor(f->cmd, 0, 1, &scissor);

    vkCmdBindPipeline(f->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->mesh_pipeline.handle);
    vkCmdBindDescriptorSets(f->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->mesh_pipeline.layout, 0, 1,
                            &f->scene_set, 0, NULL);

    r->frame_active = true;
    return true;
}

void renderer_draw_mesh(Renderer* r, const Mesh* mesh, Mat4 model) {
    if (!r->frame_active) return;
    FrameData* f = &r->frames[r->frame_index];

    MeshPushConstants pc = {.model = model, .normal_matrix = mat4_normal_matrix(model)};
    vkCmdPushConstants(f->cmd, r->mesh_pipeline.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), &pc);

    VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(f->cmd, 0, 1, &mesh->vertex_buffer.handle, &offset);
    vkCmdBindIndexBuffer(f->cmd, mesh->index_buffer.handle, 0, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(f->cmd, mesh->index_count, 1, 0, 0, 0);
}

void renderer_end_frame(Renderer* r) {
    if (!r->frame_active) return;
    r->frame_active = false;

    GpuContext* ctx = &r->ctx;
    FrameData* f = &r->frames[r->frame_index];
    VkSemaphore render_finished = r->swapchain.render_finished[r->image_index];

    vkCmdEndRendering(f->cmd);
    image_barrier(f->cmd, r->swapchain.images[r->image_index], VK_IMAGE_ASPECT_COLOR_BIT,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    VK_CHECK(vkEndCommandBuffer(f->cmd));

    /* Don't write to the swapchain image until it has actually been acquired. */
    VkSemaphoreSubmitInfo wait = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = f->image_available,
        .stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
    };
    VkSemaphoreSubmitInfo signal = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = render_finished,
        .stageMask = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT,
    };
    VkCommandBufferSubmitInfo cmd_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
        .commandBuffer = f->cmd,
    };
    VkSubmitInfo2 submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .waitSemaphoreInfoCount = 1,
        .pWaitSemaphoreInfos = &wait,
        .commandBufferInfoCount = 1,
        .pCommandBufferInfos = &cmd_info,
        .signalSemaphoreInfoCount = 1,
        .pSignalSemaphoreInfos = &signal,
    };
    VK_CHECK(vkQueueSubmit2(ctx->graphics_queue, 1, &submit, f->in_flight));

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
}
