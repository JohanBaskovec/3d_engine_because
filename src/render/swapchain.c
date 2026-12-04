#include "render/swapchain.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"

static VkSurfaceFormatKHR choose_surface_format(GpuContext* ctx) {
    uint32_t count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(ctx->physical_device, ctx->surface, &count, NULL);
    VkSurfaceFormatKHR* formats = malloc(sizeof(*formats) * count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(ctx->physical_device, ctx->surface, &count, formats);

    /* An sRGB format lets shaders work in linear space; the hardware encodes on write. */
    VkSurfaceFormatKHR chosen = formats[0];
    for (uint32_t i = 0; i < count; ++i) {
        if ((formats[i].format == VK_FORMAT_B8G8R8A8_SRGB || formats[i].format == VK_FORMAT_R8G8B8A8_SRGB) &&
            formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = formats[i];
            break;
        }
    }
    free(formats);
    return chosen;
}

static VkPresentModeKHR choose_present_mode(GpuContext* ctx) {
    /* FIFO (vsync) is always supported and doesn't burn power rendering
     * frames nobody sees. Swap in MAILBOX here for lower latency. */
    return VK_PRESENT_MODE_FIFO_KHR;
}

static VkFormat choose_depth_format(GpuContext* ctx) {
    const VkFormat candidates[] = {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT};
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
        VkFormatProperties props;
        vkGetPhysicalDeviceFormatProperties(ctx->physical_device, candidates[i], &props);
        /* Sampled too: ambient occlusion reads the depth buffer. */
        VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        if ((props.optimalTilingFeatures & needed) == needed) return candidates[i];
    }
    FATAL("No supported depth format");
}

void swapchain_create(Swapchain* sc, GpuContext* ctx, const Window* window, VkSwapchainKHR old_handle) {
    memset(sc, 0, sizeof(*sc));

    VkSurfaceCapabilitiesKHR caps;
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(ctx->physical_device, ctx->surface, &caps));

    VkSurfaceFormatKHR surface_format = choose_surface_format(ctx);
    sc->format = surface_format.format;

    /* Pre-rotation. Phones report the screen's rotation relative to its
     * natural orientation (a portrait phone held sideways: 90 or 270
     * degrees). Either the compositor rotates every frame we present, which
     * costs GPU time and power, or we draw the frame already rotated and say
     * so with preTransform. We do the latter: the images keep the natural
     * orientation and the renderer rotates its projection (see
     * build_scene_data). Desktops report IDENTITY, so nothing changes there.
     * Mirrored transforms aren't handled: leave those to the compositor. */
    VkSurfaceTransformFlagsKHR rotations = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR |
                                              VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR |
                                              VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR |
                                              VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
    sc->transform = (caps.currentTransform & rotations) ? caps.currentTransform : VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    if (!(caps.supportedTransforms & sc->transform)) sc->transform = caps.currentTransform;

    /* currentExtent is 0xFFFFFFFF when the window manager lets us pick. */
    if (caps.currentExtent.width != UINT32_MAX) {
        sc->extent = caps.currentExtent;
        /* It is given in the current orientation; the images want the natural one. */
        if (sc->transform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)) {
            sc->extent = (VkExtent2D){caps.currentExtent.height, caps.currentExtent.width};
        }
    } else {
        uint32_t w, h;
        window_framebuffer_size(window, &w, &h);
        if (w < caps.minImageExtent.width) w = caps.minImageExtent.width;
        if (w > caps.maxImageExtent.width) w = caps.maxImageExtent.width;
        if (h < caps.minImageExtent.height) h = caps.minImageExtent.height;
        if (h > caps.maxImageExtent.height) h = caps.maxImageExtent.height;
        sc->extent = (VkExtent2D){w, h};
    }

    /* One more than the minimum so we don't wait on the driver to release an image. */
    uint32_t image_count = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && image_count > caps.maxImageCount) image_count = caps.maxImageCount;

    uint32_t families[] = {ctx->graphics_family, ctx->present_family};
    bool shared = ctx->graphics_family != ctx->present_family;

    VkSwapchainCreateInfoKHR info = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = ctx->surface,
        .minImageCount = image_count,
        .imageFormat = surface_format.format,
        .imageColorSpace = surface_format.colorSpace,
        .imageExtent = sc->extent,
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        /* CONCURRENT avoids explicit queue ownership transfers when the
         * graphics and present queues differ (rare on desktop). */
        .imageSharingMode = shared ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = shared ? 2u : 0u,
        .pQueueFamilyIndices = shared ? families : NULL,
        .preTransform = sc->transform,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = choose_present_mode(ctx),
        .clipped = VK_TRUE,
        .oldSwapchain = old_handle,
    };
    VK_CHECK(vkCreateSwapchainKHR(ctx->device, &info, NULL, &sc->handle));

    VK_CHECK(vkGetSwapchainImagesKHR(ctx->device, sc->handle, &sc->image_count, NULL));
    sc->images = malloc(sizeof(VkImage) * sc->image_count);
    sc->views = malloc(sizeof(VkImageView) * sc->image_count);
    sc->render_finished = malloc(sizeof(VkSemaphore) * sc->image_count);
    VK_CHECK(vkGetSwapchainImagesKHR(ctx->device, sc->handle, &sc->image_count, sc->images));

    VkSemaphoreCreateInfo sem_info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (uint32_t i = 0; i < sc->image_count; ++i) {
        VkImageViewCreateInfo view_info = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = sc->images[i],
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = sc->format,
            .subresourceRange = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .levelCount = 1, .layerCount = 1},
        };
        VK_CHECK(vkCreateImageView(ctx->device, &view_info, NULL, &sc->views[i]));
        VK_CHECK(vkCreateSemaphore(ctx->device, &sem_info, NULL, &sc->render_finished[i]));
    }

    gpu_image_create(ctx, sc->extent, 1, choose_depth_format(ctx),
                     VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_DEPTH_BIT, &sc->depth);
}

void swapchain_destroy(Swapchain* sc, GpuContext* ctx) {
    if (!sc->handle) return;
    gpu_image_destroy(ctx, &sc->depth);
    for (uint32_t i = 0; i < sc->image_count; ++i) {
        vkDestroyImageView(ctx->device, sc->views[i], NULL);
        vkDestroySemaphore(ctx->device, sc->render_finished[i], NULL);
    }
    vkDestroySwapchainKHR(ctx->device, sc->handle, NULL);
    free(sc->images);
    free(sc->views);
    free(sc->render_finished);
    memset(sc, 0, sizeof(*sc));
}
