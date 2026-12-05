#include "render/transmission.h"

#include <string.h>

#include "render/render_pass.h"
#include "render/texture.h"

void transmission_create(GpuContext* ctx, VkFormat color_format, VkFormat depth_format, Transmission* out) {
    memset(out, 0, sizeof(*out));
    out->color_format = color_format;
    /* Drawn over the lighting pass's picture, so it's loaded and kept. Depth
     * is the prepass's, and written: the nearest transmissive surface must
     * win, and the back of a double-sided sphere can come after its front in
     * the same draw. (What lies behind it is in the copy already.) */
    AttachmentDesc color = {color_format, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE,
                            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    AttachmentDesc depth = {depth_format, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE,
                            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    out->pass = render_pass_create(ctx, &color, &depth);
}

void transmission_destroy(GpuContext* ctx, Transmission* t) {
    transmission_destroy_targets(ctx, t);
    vkDestroyRenderPass(ctx->device, t->pass, NULL);
    t->pass = VK_NULL_HANDLE;
}

void transmission_resize(GpuContext* ctx, Transmission* t, VkExtent2D extent, VkImageView hdr_view,
                         VkImageView depth_view) {
    transmission_destroy_targets(ctx, t);
    /* Mips down to 1x1, if the format can be scaled with linear filtering
     * (blits); without, rough glass just isn't blurred. */
    uint32_t mips = 1;
    if (texture_format_can_mipmap(ctx, t->color_format)) {
        uint32_t size = extent.width > extent.height ? extent.width : extent.height;
        while (size > 1) {
            size >>= 1;
            ++mips;
        }
    }
    gpu_image_create(ctx, extent, mips, t->color_format,
                     VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &t->background);
    /* It stays in GENERAL, where copies, blits and shaders can all use it. */
    VkCommandBuffer cmd = gpu_immediate_begin(ctx);
    gpu_image_barrier(cmd, &t->background, 0, mips, 0, 0, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                      VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    gpu_immediate_submit(ctx, cmd);
    t->framebuffer = framebuffer_create(ctx, t->pass, hdr_view, depth_view, extent);
}

void transmission_destroy_targets(GpuContext* ctx, Transmission* t) {
    if (t->framebuffer) vkDestroyFramebuffer(ctx->device, t->framebuffer, NULL);
    t->framebuffer = VK_NULL_HANDLE;
    if (t->background.handle) gpu_image_destroy(ctx, &t->background);
}

void transmission_begin(Transmission* t, VkCommandBuffer cmd, VkImage hdr, VkExtent2D extent) {
    GpuImage* bg = &t->background;
    /* The lighting pass's picture, ready to be copied. */
    gpu_image_barrier_raw(cmd, hdr, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    /* The copy is shared by the frames in flight: the previous frame's
     * transmission pass may still be reading it. */
    gpu_image_barrier(cmd, bg, 0, bg->mip_levels, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
                      VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL,
                      VK_IMAGE_LAYOUT_GENERAL);
    VkImageCopy copy = {
        .srcSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
        .dstSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .layerCount = 1},
        .extent = {extent.width, extent.height, 1},
    };
    vkCmdCopyImage(cmd, hdr, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, bg->handle, VK_IMAGE_LAYOUT_GENERAL, 1, &copy);
    /* Each mip halves the one before (with linear filtering): the blur rough
     * glass reads. Leaves every mip readable by shaders. */
    texture_record_mip_chain_general(cmd, bg);
    /* Back to drawing into the picture; blending reads it too. */
    gpu_image_barrier_raw(cmd, hdr, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                          VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    render_pass_begin(cmd, t->pass, t->framebuffer, extent, NULL, 0);
}

void transmission_end(Transmission* t, VkCommandBuffer cmd) {
    (void)t;
    vkCmdEndRenderPass(cmd);
}
