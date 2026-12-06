#include "render/gpu_context.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "render/texture_compress.h"

#define VALIDATION_LAYER "VK_LAYER_KHRONOS_validation"
#define MAX_INSTANCE_EXTENSIONS 16

/* Extensions every device we pick must support. */
static const char* const k_device_extensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
#define DEVICE_EXTENSION_COUNT (sizeof(k_device_extensions) / sizeof(k_device_extensions[0]))

/* ---------------------------------------------------------------------------
 * Instance + validation
 * ------------------------------------------------------------------------- */

static bool has_instance_layer(const char* name) {
    uint32_t count = 0;
    vkEnumerateInstanceLayerProperties(&count, NULL);
    VkLayerProperties* layers = malloc(sizeof(*layers) * (count ? count : 1));
    vkEnumerateInstanceLayerProperties(&count, layers);
    bool found = false;
    for (uint32_t i = 0; i < count && !found; ++i) found = strcmp(layers[i].layerName, name) == 0;
    free(layers);
    return found;
}

static bool has_instance_extension(const char* name) {
    uint32_t count = 0;
    vkEnumerateInstanceExtensionProperties(NULL, &count, NULL);
    VkExtensionProperties* exts = malloc(sizeof(*exts) * (count ? count : 1));
    vkEnumerateInstanceExtensionProperties(NULL, &count, exts);
    bool found = false;
    for (uint32_t i = 0; i < count && !found; ++i) found = strcmp(exts[i].extensionName, name) == 0;
    free(exts);
    return found;
}

static VKAPI_ATTR VkBool32 VKAPI_CALL debug_callback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                     VkDebugUtilsMessageTypeFlagsEXT types,
                                                     const VkDebugUtilsMessengerCallbackDataEXT* data,
                                                     void* user_data) {
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
        LOG_ERROR("[vulkan] %s", data->pMessage);
    } else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
        LOG_WARN("[vulkan] %s", data->pMessage);
    } else {
        LOG_INFO("[vulkan] %s", data->pMessage);
    }
    return VK_FALSE;
}

static VkDebugUtilsMessengerCreateInfoEXT debug_messenger_info(void) {
    return (VkDebugUtilsMessengerCreateInfoEXT){
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                       VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
        .pfnUserCallback = debug_callback,
    };
}

static void create_instance(GpuContext* ctx, bool enable_validation) {
    uint32_t api_version = VK_API_VERSION_1_0;
    vkEnumerateInstanceVersion(&api_version);
    if (api_version < VK_API_VERSION_1_1) {
        FATAL("Vulkan 1.1 loader required (found %u.%u)", VK_API_VERSION_MAJOR(api_version),
              VK_API_VERSION_MINOR(api_version));
    }

    if (enable_validation && !has_instance_layer(VALIDATION_LAYER)) {
        LOG_WARN("%s not available, continuing without validation", VALIDATION_LAYER);
        enable_validation = false;
    }
    ctx->validation_enabled = enable_validation;

    const char* extensions[MAX_INSTANCE_EXTENSIONS];
    uint32_t extension_count = 0;

    /* Whatever the platform needs to put images in its windows. */
    uint32_t platform_count = 0;
    const char* const* platform_exts = window_vulkan_extensions(&platform_count);
    for (uint32_t i = 0; i < platform_count && extension_count < MAX_INSTANCE_EXTENSIONS; ++i) {
        extensions[extension_count++] = platform_exts[i];
    }
    if (enable_validation) extensions[extension_count++] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;

    /* Needed to see MoltenVK (macOS) devices, harmless elsewhere. */
    VkInstanceCreateFlags flags = 0;
    if (has_instance_extension(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
        extensions[extension_count++] = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
        flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    }

    VkApplicationInfo app_info = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "engine",
        .applicationVersion = VK_MAKE_API_VERSION(0, 0, 1, 0),
        .pEngineName = "engine",
        .engineVersion = VK_MAKE_API_VERSION(0, 0, 1, 0),
        /* The highest version we use, not the highest available: with the
         * validation layers on, anything newer is reported as an error. 1.1
         * keeps the engine running on older phones (many Android devices
         * stop there). */
        .apiVersion = VK_API_VERSION_1_1,
    };

    /* Chaining a messenger here also catches errors in vkCreate/DestroyInstance. */
    VkDebugUtilsMessengerCreateInfoEXT debug_info = debug_messenger_info();
    const char* layers[] = {VALIDATION_LAYER};

    VkInstanceCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pNext = enable_validation ? &debug_info : NULL,
        .flags = flags,
        .pApplicationInfo = &app_info,
        .enabledLayerCount = enable_validation ? 1u : 0u,
        .ppEnabledLayerNames = layers,
        .enabledExtensionCount = extension_count,
        .ppEnabledExtensionNames = extensions,
    };
    VK_CHECK(vkCreateInstance(&info, NULL, &ctx->instance));

    if (enable_validation) {
        PFN_vkCreateDebugUtilsMessengerEXT create_messenger =
            (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(ctx->instance,
                                                                       "vkCreateDebugUtilsMessengerEXT");
        if (create_messenger) {
            VK_CHECK(create_messenger(ctx->instance, &debug_info, NULL, &ctx->debug_messenger));
        }
    }
}

/* ---------------------------------------------------------------------------
 * Physical device selection
 * ------------------------------------------------------------------------- */

typedef struct DeviceCandidate {
    VkPhysicalDevice device;
    uint32_t graphics_family;
    uint32_t present_family;
    bool has_portability_subset;
} DeviceCandidate;

static bool device_has_extension(VkExtensionProperties* exts, uint32_t count, const char* name) {
    for (uint32_t i = 0; i < count; ++i) {
        if (strcmp(exts[i].extensionName, name) == 0) return true;
    }
    return false;
}

/* Returns a score > 0 if the device is usable, filling `out`. */
static int rate_device(VkPhysicalDevice device, VkSurfaceKHR surface, DeviceCandidate* out) {
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(device, &props);
    if (props.apiVersion < VK_API_VERSION_1_1) return 0;

    /* Required extensions. */
    uint32_t ext_count = 0;
    vkEnumerateDeviceExtensionProperties(device, NULL, &ext_count, NULL);
    VkExtensionProperties* exts = malloc(sizeof(*exts) * (ext_count ? ext_count : 1));
    vkEnumerateDeviceExtensionProperties(device, NULL, &ext_count, exts);
    bool ok = true;
    for (size_t i = 0; i < DEVICE_EXTENSION_COUNT; ++i) {
        ok = ok && device_has_extension(exts, ext_count, k_device_extensions[i]);
    }
    out->has_portability_subset = device_has_extension(exts, ext_count, "VK_KHR_portability_subset");
    free(exts);
    if (!ok) return 0;

    /* Queue families: one that can draw, one that can present (often the same). */
    uint32_t family_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(device, &family_count, NULL);
    VkQueueFamilyProperties* families = malloc(sizeof(*families) * (family_count ? family_count : 1));
    vkGetPhysicalDeviceQueueFamilyProperties(device, &family_count, families);

    uint32_t graphics = UINT32_MAX, present = UINT32_MAX;
    for (uint32_t i = 0; i < family_count; ++i) {
        VkBool32 can_present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(device, i, surface, &can_present);
        bool can_draw = (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
        if (can_draw && can_present) { graphics = present = i; break; } /* prefer a shared family */
        if (can_draw && graphics == UINT32_MAX) graphics = i;
        if (can_present && present == UINT32_MAX) present = i;
    }
    free(families);
    if (graphics == UINT32_MAX || present == UINT32_MAX) return 0;

    /* The surface must offer at least one format and present mode. */
    uint32_t format_count = 0, mode_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(device, surface, &format_count, NULL);
    vkGetPhysicalDeviceSurfacePresentModesKHR(device, surface, &mode_count, NULL);
    if (format_count == 0 || mode_count == 0) return 0;

    out->device = device;
    out->graphics_family = graphics;
    out->present_family = present;

    switch (props.deviceType) {
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return 1000;
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return 500;
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return 250;
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return 10;
        default: return 1;
    }
}

static DeviceCandidate pick_physical_device(GpuContext* ctx) {
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(ctx->instance, &count, NULL);
    if (count == 0) FATAL("No Vulkan devices found");
    VkPhysicalDevice* devices = malloc(sizeof(*devices) * count);
    vkEnumeratePhysicalDevices(ctx->instance, &count, devices);

    DeviceCandidate best = {0};
    int best_score = 0;
    for (uint32_t i = 0; i < count; ++i) {
        DeviceCandidate candidate = {0};
        int score = rate_device(devices[i], ctx->surface, &candidate);
        if (score > best_score) {
            best_score = score;
            best = candidate;
        }
    }
    free(devices);
    if (best_score == 0) FATAL("No Vulkan 1.1 device with swapchain support found");
    return best;
}

/* ---------------------------------------------------------------------------
 * Logical device
 * ------------------------------------------------------------------------- */

static void create_device(GpuContext* ctx, const DeviceCandidate* candidate) {
    VkPhysicalDeviceFeatures supported;
    vkGetPhysicalDeviceFeatures(ctx->physical_device, &supported);
    float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_infos[2] = {
        {
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex = candidate->graphics_family,
            .queueCount = 1,
            .pQueuePriorities = &priority,
        },
        {
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex = candidate->present_family,
            .queueCount = 1,
            .pQueuePriorities = &priority,
        },
    };
    uint32_t queue_info_count = candidate->graphics_family == candidate->present_family ? 1 : 2;

    const char* extensions[DEVICE_EXTENSION_COUNT + 1];
    uint32_t extension_count = 0;
    for (size_t i = 0; i < DEVICE_EXTENSION_COUNT; ++i) extensions[extension_count++] = k_device_extensions[i];
    if (candidate->has_portability_subset) extensions[extension_count++] = "VK_KHR_portability_subset";

    /* Everything else we use is core Vulkan 1.1 with no optional features,
     * except compressed texture formats if there are any (see
     * texture_compress.h): BC on desktop GPUs, else ASTC and ETC2 (phones;
     * ASTC for colour, ETC2's EAC for normal maps). None is required:
     * textures stay RGBA8 without. */
    VkPhysicalDeviceFeatures compression = {0};
    TextureCompression compression_kind = texture_compression_supported(&supported);
    if (compression_kind == TEXTURE_COMPRESSION_BC) compression.textureCompressionBC = VK_TRUE;
    if (compression_kind == TEXTURE_COMPRESSION_ASTC) compression.textureCompressionASTC_LDR = VK_TRUE;
    if (compression_kind != TEXTURE_COMPRESSION_BC) compression.textureCompressionETC2 = supported.textureCompressionETC2;
    VkPhysicalDeviceFeatures features = {.samplerAnisotropy = supported.samplerAnisotropy,
                                         .textureCompressionBC = compression.textureCompressionBC,
                                         .textureCompressionETC2 = compression.textureCompressionETC2,
                                         .textureCompressionASTC_LDR = compression.textureCompressionASTC_LDR};
    ctx->max_anisotropy = supported.samplerAnisotropy ? ctx->properties.limits.maxSamplerAnisotropy : 0.0f;
    ctx->texture_compression = (uint32_t)compression_kind;
    ctx->texture_etc2 = compression.textureCompressionETC2 == VK_TRUE;
    ctx->astc_block = 5;

    VkDeviceCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = queue_info_count,
        .pQueueCreateInfos = queue_infos,
        .enabledExtensionCount = extension_count,
        .ppEnabledExtensionNames = extensions,
        .pEnabledFeatures = &features,
    };
    VK_CHECK(vkCreateDevice(ctx->physical_device, &info, NULL, &ctx->device));

    vkGetDeviceQueue(ctx->device, ctx->graphics_family, 0, &ctx->graphics_queue);
    vkGetDeviceQueue(ctx->device, ctx->present_family, 0, &ctx->present_queue);
}

/* ---------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */

void gpu_context_init(GpuContext* ctx, Window* window, bool enable_validation) {
    memset(ctx, 0, sizeof(*ctx));
    create_instance(ctx, enable_validation);
    VK_CHECK(window_create_surface(window, ctx->instance, &ctx->surface));

    DeviceCandidate candidate = pick_physical_device(ctx);
    ctx->physical_device = candidate.device;
    ctx->graphics_family = candidate.graphics_family;
    ctx->present_family = candidate.present_family;
    vkGetPhysicalDeviceProperties(ctx->physical_device, &ctx->properties);
    vkGetPhysicalDeviceMemoryProperties(ctx->physical_device, &ctx->memory_properties);

    LOG_INFO("GPU: %s (Vulkan %u.%u.%u)%s", ctx->properties.deviceName,
             VK_API_VERSION_MAJOR(ctx->properties.apiVersion), VK_API_VERSION_MINOR(ctx->properties.apiVersion),
             VK_API_VERSION_PATCH(ctx->properties.apiVersion),
             ctx->validation_enabled ? ", validation on" : "");

    create_device(ctx, &candidate);

    VkCommandPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
        .queueFamilyIndex = ctx->graphics_family,
    };
    VK_CHECK(vkCreateCommandPool(ctx->device, &pool_info, NULL, &ctx->immediate_pool));
}

void gpu_context_destroy_surface(GpuContext* ctx) {
    if (ctx->surface) vkDestroySurfaceKHR(ctx->instance, ctx->surface, NULL);
    ctx->surface = VK_NULL_HANDLE;
}

void gpu_context_create_surface(GpuContext* ctx, const Window* window) {
    VK_CHECK(window_create_surface(window, ctx->instance, &ctx->surface));
    /* The device was picked for a surface it could present to; check that
     * it can present to this one too (Vulkan requires asking). */
    VkBool32 can_present = VK_FALSE;
    VK_CHECK(vkGetPhysicalDeviceSurfaceSupportKHR(ctx->physical_device, ctx->present_family, ctx->surface,
                                                  &can_present));
    if (!can_present) FATAL("The GPU cannot present to the new window surface");
}

void gpu_context_shutdown(GpuContext* ctx) {
    if (ctx->device) {
        vkDestroyCommandPool(ctx->device, ctx->immediate_pool, NULL);
        vkDestroyDevice(ctx->device, NULL);
    }
    if (ctx->surface) vkDestroySurfaceKHR(ctx->instance, ctx->surface, NULL);
    if (ctx->debug_messenger) {
        PFN_vkDestroyDebugUtilsMessengerEXT destroy_messenger =
            (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(ctx->instance,
                                                                        "vkDestroyDebugUtilsMessengerEXT");
        if (destroy_messenger) destroy_messenger(ctx->instance, ctx->debug_messenger, NULL);
    }
    if (ctx->instance) vkDestroyInstance(ctx->instance, NULL);
    memset(ctx, 0, sizeof(*ctx));
}

VkCommandBuffer gpu_immediate_begin(GpuContext* ctx) {
    VkCommandBufferAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = ctx->immediate_pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    VkCommandBuffer cmd;
    VK_CHECK(vkAllocateCommandBuffers(ctx->device, &alloc, &cmd));
    VkCommandBufferBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    VK_CHECK(vkBeginCommandBuffer(cmd, &begin));
    return cmd;
}

void gpu_immediate_submit(GpuContext* ctx, VkCommandBuffer cmd) {
    VK_CHECK(vkEndCommandBuffer(cmd));
    VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers = &cmd,
    };
    VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    VK_CHECK(vkCreateFence(ctx->device, &fence_info, NULL, &fence));
    VK_CHECK(vkQueueSubmit(ctx->graphics_queue, 1, &submit, fence));
    VK_CHECK(vkWaitForFences(ctx->device, 1, &fence, VK_TRUE, UINT64_MAX));
    vkDestroyFence(ctx->device, fence, NULL);
    vkFreeCommandBuffers(ctx->device, ctx->immediate_pool, 1, &cmd);
}
