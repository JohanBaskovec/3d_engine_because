#include "render/oit.h"

#include <string.h>

#include "core/array.h"
#include "core/log.h"
#include "render/render_pass.h"

#define OIT_BINDING_COUNT 2 /* accum, weight */

void oit_create(GpuContext* ctx, VkFormat depth_format, Oit* out) {
    memset(out, 0, sizeof(*out));

    /* Both targets start cleared and are kept for the composite. Depth is the prepass's: tested, never
     * written, and stored only because Vulkan 1.1 has no store op that leaves
     * an attachment alone (see the lighting pass in renderer.c). */
    AttachmentDesc colors[2] = {
        {OIT_ACCUM_FORMAT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
        {OIT_WEIGHT_FORMAT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
    };
    AttachmentDesc depth = {depth_format, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE,
                            VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
    out->pass = render_pass_create_multi(ctx, colors, (uint32_t)ARRAY_COUNT(colors), &depth);

    VkDescriptorSetLayoutBinding bindings[OIT_BINDING_COUNT];
    for (uint32_t i = 0; i < OIT_BINDING_COUNT; ++i) {
        bindings[i] = (VkDescriptorSetLayoutBinding){
            .binding = i,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
        };
    }
    VkDescriptorSetLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = (uint32_t)ARRAY_COUNT(bindings),
        .pBindings = bindings,
    };
    VK_CHECK(vkCreateDescriptorSetLayout(ctx->device, &layout_info, NULL, &out->set_layout));

    /* One set, shared by the frames in flight like the targets it points at. */
    VkDescriptorPoolSize pool_size = {.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                      .descriptorCount = OIT_BINDING_COUNT};
    VkDescriptorPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1,
        .poolSizeCount = 1,
        .pPoolSizes = &pool_size,
    };
    VK_CHECK(vkCreateDescriptorPool(ctx->device, &pool_info, NULL, &out->pool));
    VkDescriptorSetAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = out->pool,
        .descriptorSetCount = 1,
        .pSetLayouts = &out->set_layout,
    };
    VK_CHECK(vkAllocateDescriptorSets(ctx->device, &alloc, &out->set));
}

void oit_destroy(GpuContext* ctx, Oit* oit) {
    oit_destroy_targets(ctx, oit);
    vkDestroyDescriptorPool(ctx->device, oit->pool, NULL);
    vkDestroyDescriptorSetLayout(ctx->device, oit->set_layout, NULL);
    vkDestroyRenderPass(ctx->device, oit->pass, NULL);
    memset(oit, 0, sizeof(*oit));
}

void oit_create_pipelines(GpuContext* ctx, Oit* oit, VkRenderPass lighting_pass) {
    /* A full-screen triangle, "over" blending: the layers' average colour
     * times their coverage (1 - revealage), plus what's behind times the
     * revealage. */
    PipelineDesc desc = {
        .vertex_shader_path = SHADER_DIR "/fullscreen.vert.spv",
        .fragment_shader_path = SHADER_DIR "/oit_composite.frag.spv",
        .set_layouts = &oit->set_layout,
        .set_layout_count = 1,
        .render_pass = lighting_pass,
        .has_color = true,
        .alpha_blend = true,
    };
    pipeline_create(ctx, &desc, &oit->composite_pipeline);
}

void oit_destroy_pipelines(GpuContext* ctx, Oit* oit) { pipeline_destroy(ctx, &oit->composite_pipeline); }

void oit_resize(GpuContext* ctx, Oit* oit, VkExtent2D extent, VkImageView depth_view, VkSampler sampler) {
    oit_destroy_targets(ctx, oit);
    VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    gpu_image_create(ctx, extent, 1, OIT_ACCUM_FORMAT, usage, VK_IMAGE_ASPECT_COLOR_BIT, &oit->accum);
    gpu_image_create(ctx, extent, 1, OIT_WEIGHT_FORMAT, usage, VK_IMAGE_ASPECT_COLOR_BIT, &oit->weight);
    VkImageView views[3] = {oit->accum.view, oit->weight.view, depth_view};
    oit->framebuffer = framebuffer_create_multi(ctx, oit->pass, views, (uint32_t)ARRAY_COUNT(views), extent);

    VkDescriptorImageInfo infos[OIT_BINDING_COUNT] = {
        {.sampler = sampler, .imageView = oit->accum.view, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {.sampler = sampler, .imageView = oit->weight.view, .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
    };
    VkWriteDescriptorSet writes[OIT_BINDING_COUNT];
    for (uint32_t i = 0; i < OIT_BINDING_COUNT; ++i) {
        writes[i] = (VkWriteDescriptorSet){
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = oit->set,
            .dstBinding = i,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &infos[i],
        };
    }
    vkUpdateDescriptorSets(ctx->device, (uint32_t)ARRAY_COUNT(writes), writes, 0, NULL);
}

void oit_destroy_targets(GpuContext* ctx, Oit* oit) {
    if (oit->framebuffer) vkDestroyFramebuffer(ctx->device, oit->framebuffer, NULL);
    oit->framebuffer = VK_NULL_HANDLE;
    if (oit->accum.handle) gpu_image_destroy(ctx, &oit->accum);
    if (oit->weight.handle) gpu_image_destroy(ctx, &oit->weight);
}

void oit_begin(Oit* oit, VkCommandBuffer cmd, VkExtent2D extent) {
    /* The previous frame's composite may still be reading the targets: wait
     * for it, then discard their contents (they're cleared). Blending reads
     * the attachments as well as writing them. */
    const GpuImage* targets[2] = {&oit->accum, &oit->weight};
    for (uint32_t i = 0; i < 2; ++i) {
        gpu_image_barrier(cmd, targets[i], 0, 1, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                          VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    }
    VkClearValue clears[2] = {
        {.color = {{0.0f, 0.0f, 0.0f, 1.0f}}}, /* no colour yet; the background fully revealed */
        {.color = {{0.0f, 0.0f, 0.0f, 0.0f}}}, /* no weight */
    };
    render_pass_begin(cmd, oit->pass, oit->framebuffer, extent, clears, (uint32_t)ARRAY_COUNT(clears));
}

void oit_end(Oit* oit, VkCommandBuffer cmd) {
    vkCmdEndRenderPass(cmd);
    const GpuImage* targets[2] = {&oit->accum, &oit->weight};
    for (uint32_t i = 0; i < 2; ++i) {
        gpu_image_barrier(cmd, targets[i], 0, 1, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                          VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
}

void oit_composite(Oit* oit, VkCommandBuffer cmd) {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, oit->composite_pipeline.handle);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, oit->composite_pipeline.layout, 0, 1, &oit->set, 0,
                            NULL);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}
