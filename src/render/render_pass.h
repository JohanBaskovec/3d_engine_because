#ifndef ENGINE_RENDER_PASS_H
#define ENGINE_RENDER_PASS_H

#include "render/gpu_context.h"

/*
 * Render passes and framebuffers, the Vulkan 1.0 way of saying "draw into
 * these images".
 *
 * A VkRenderPass describes the attachments (format, what happens to their
 * contents at the start and end of the pass) without naming any image. A
 * VkFramebuffer binds actual image views to a render pass's attachments, at
 * one size. Pipelines are built against a render pass and work with any pass
 * whose attachment formats match, so one pass object per kind of target is
 * enough: the lighting pass, the prepass, a shadow cascade, and so on.
 *
 * Render passes can also change image layouts and synchronise with work
 * before and after them. We don't use that: every attachment stays in one
 * layout for the whole pass (initialLayout = finalLayout = its layout), and
 * the explicit barriers recorded around each pass do the transitions. That
 * keeps all the synchronisation in one visible place.
 */

typedef struct AttachmentDesc {
    VkFormat format;
    VkAttachmentLoadOp load_op;   /* CLEAR, LOAD, or DONT_CARE (every pixel gets overwritten) */
    VkAttachmentStoreOp store_op; /* STORE to keep the result, DONT_CARE to throw it away */
    VkImageLayout layout;         /* the layout the image is in before, during and after the pass */
} AttachmentDesc;

/* One subpass with an optional colour attachment (attachment 0) and an
 * optional depth attachment (attachment 1, or 0 without colour). */
VkRenderPass render_pass_create(GpuContext* ctx, const AttachmentDesc* color, const AttachmentDesc* depth);
/* The same with several colour attachments (0 .. color_count-1), which a
 * fragment shader writes at the matching output locations; depth comes after
 * them. */
#define RENDER_PASS_MAX_COLORS 4 /* what every Vulkan device must support */
VkRenderPass render_pass_create_multi(GpuContext* ctx, const AttachmentDesc* colors, uint32_t color_count,
                                      const AttachmentDesc* depth);

/* `color` and `depth` must match the render pass's attachments: pass
 * VK_NULL_HANDLE for the ones it doesn't have. */
VkFramebuffer framebuffer_create(GpuContext* ctx, VkRenderPass pass, VkImageView color, VkImageView depth,
                                 VkExtent2D extent);
/* `views` in attachment order: the colours, then depth if the pass has it. */
VkFramebuffer framebuffer_create_multi(GpuContext* ctx, VkRenderPass pass, const VkImageView* views, uint32_t count,
                                       VkExtent2D extent);

/* Starts the pass over the whole framebuffer. `clears` holds one value per
 * attachment, in attachment order (NULL if no attachment is cleared). */
void render_pass_begin(VkCommandBuffer cmd, VkRenderPass pass, VkFramebuffer framebuffer, VkExtent2D extent,
                       const VkClearValue* clears, uint32_t clear_count);

#endif
