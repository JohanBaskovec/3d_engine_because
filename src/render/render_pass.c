#include "render/render_pass.h"

#include "core/log.h"

static VkAttachmentDescription attachment_description(const AttachmentDesc* desc) {
    return (VkAttachmentDescription){
        .format = desc->format,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = desc->load_op,
        .storeOp = desc->store_op,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        /* Same layout in and out: the pass transitions nothing (see the header). */
        .initialLayout = desc->layout,
        .finalLayout = desc->layout,
    };
}

VkRenderPass render_pass_create_multi(GpuContext* ctx, const AttachmentDesc* colors, uint32_t color_count,
                                      const AttachmentDesc* depth) {
    if (color_count > RENDER_PASS_MAX_COLORS) FATAL("Too many colour attachments: %u", color_count);
    VkAttachmentDescription attachments[RENDER_PASS_MAX_COLORS + 1];
    VkAttachmentReference color_refs[RENDER_PASS_MAX_COLORS];
    VkAttachmentReference depth_ref = {0};
    uint32_t count = 0;
    for (uint32_t i = 0; i < color_count; ++i) {
        color_refs[i] = (VkAttachmentReference){count, colors[i].layout};
        attachments[count++] = attachment_description(&colors[i]);
    }
    if (depth) {
        depth_ref = (VkAttachmentReference){count, depth->layout};
        attachments[count++] = attachment_description(depth);
    }

    VkSubpassDescription subpass = {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = color_count,
        .pColorAttachments = color_count ? color_refs : NULL,
        .pDepthStencilAttachment = depth ? &depth_ref : NULL,
    };
    VkRenderPassCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = count,
        .pAttachments = attachments,
        .subpassCount = 1,
        .pSubpasses = &subpass,
    };
    VkRenderPass pass;
    VK_CHECK(vkCreateRenderPass(ctx->device, &info, NULL, &pass));
    return pass;
}

VkRenderPass render_pass_create(GpuContext* ctx, const AttachmentDesc* color, const AttachmentDesc* depth) {
    return render_pass_create_multi(ctx, color, color ? 1u : 0u, depth);
}

VkFramebuffer framebuffer_create_multi(GpuContext* ctx, VkRenderPass pass, const VkImageView* views, uint32_t count,
                                       VkExtent2D extent) {
    VkFramebufferCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = pass,
        .attachmentCount = count,
        .pAttachments = views,
        .width = extent.width,
        .height = extent.height,
        .layers = 1,
    };
    VkFramebuffer framebuffer;
    VK_CHECK(vkCreateFramebuffer(ctx->device, &info, NULL, &framebuffer));
    return framebuffer;
}

VkFramebuffer framebuffer_create(GpuContext* ctx, VkRenderPass pass, VkImageView color, VkImageView depth,
                                 VkExtent2D extent) {
    VkImageView views[2];
    uint32_t count = 0;
    if (color) views[count++] = color;
    if (depth) views[count++] = depth;
    return framebuffer_create_multi(ctx, pass, views, count, extent);
}

void render_pass_begin(VkCommandBuffer cmd, VkRenderPass pass, VkFramebuffer framebuffer, VkExtent2D extent,
                       const VkClearValue* clears, uint32_t clear_count) {
    VkRenderPassBeginInfo info = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = pass,
        .framebuffer = framebuffer,
        .renderArea = {{0, 0}, extent},
        .clearValueCount = clear_count,
        .pClearValues = clears,
    };
    /* INLINE: the draws are recorded straight into this command buffer
     * (rather than into secondary command buffers). */
    vkCmdBeginRenderPass(cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
}
