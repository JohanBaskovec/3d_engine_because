#ifndef ENGINE_SWAPCHAIN_H
#define ENGINE_SWAPCHAIN_H

#include "render/gpu_context.h"
#include "render/gpu_resources.h"

typedef struct Swapchain {
    VkSwapchainKHR handle;
    VkFormat format;
    /* The images' size. With a rotated display (see transform) this is the
     * display's natural orientation, not what the user sees. */
    VkExtent2D extent;
    /* How the presentation engine would have to rotate our images to show
     * them upright: anything but IDENTITY means we draw them pre-rotated. */
    VkSurfaceTransformFlagBitsKHR transform;

    uint32_t image_count;
    VkImage* images;
    VkImageView* views;
    /* Signalled when rendering to image i is done; presentation waits on it.
     * One per swapchain image (not per frame in flight), because we cannot
     * know when the presentation engine is finished with a semaphore. */
    VkSemaphore* render_finished;

    GpuImage depth;
} Swapchain;

/* Pass the previous swapchain's handle (or VK_NULL_HANDLE) as `old_handle`. */
void swapchain_create(Swapchain* sc, GpuContext* ctx, const Window* window, VkSwapchainKHR old_handle);
void swapchain_destroy(Swapchain* sc, GpuContext* ctx);

#endif
