/* The platform layer on desktops, through GLFW. */
#include "platform/window.h"

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include <string.h>

#include "core/log.h"

/* Mouse-look speed: radians per pixel of mouse movement. */
#define LOOK_SENSITIVITY 0.0025f

static GLFWwindow* handle_of(const Window* window) { return (GLFWwindow*)window->native; }

static void glfw_error_callback(int code, const char* description) {
    LOG_ERROR("GLFW error %d: %s", code, description);
}

static void framebuffer_size_callback(GLFWwindow* handle, int width, int height) {
    Window* window = glfwGetWindowUserPointer(handle);
    window->resized = true;
}

static void cursor_pos_callback(GLFWwindow* handle, double x, double y) {
    Window* window = glfwGetWindowUserPointer(handle);
    PlatformInput* in = &window->input;
    if (in->has_mouse_position) {
        in->mouse_dx += x - in->mouse_x;
        in->mouse_dy += y - in->mouse_y;
    }
    in->mouse_x = x;
    in->mouse_y = y;
    in->has_mouse_position = true;
}

static void scroll_callback(GLFWwindow* handle, double dx, double dy) {
    Window* window = glfwGetWindowUserPointer(handle);
    window->input.scroll_dy += dy;
}

/* A file dragged from the file manager and dropped on the window. */
static void drop_callback(GLFWwindow* handle, int count, const char** paths) {
    if (count > 0) window_file_opened(glfwGetWindowUserPointer(handle), paths[0]);
}

void window_init(Window* window, const char* title, int width, int height) {
    glfwSetErrorCallback(glfw_error_callback);
    if (!glfwInit()) FATAL("glfwInit failed");
    if (!glfwVulkanSupported()) FATAL("GLFW reports no Vulkan loader/ICD on this system");

    /* We render with Vulkan, so GLFW must not create an OpenGL context. */
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);

    *window = (Window){0};
    GLFWwindow* handle = glfwCreateWindow(width, height, title, NULL, NULL);
    if (!handle) FATAL("glfwCreateWindow failed");
    window->native = handle;

    glfwSetWindowUserPointer(handle, window);
    glfwSetFramebufferSizeCallback(handle, framebuffer_size_callback);
    glfwSetCursorPosCallback(handle, cursor_pos_callback);
    glfwSetScrollCallback(handle, scroll_callback);
    glfwSetDropCallback(handle, drop_callback);
}

void window_shutdown(Window* window) {
    if (window->native) glfwDestroyWindow(handle_of(window));
    window->native = NULL;
    glfwTerminate();
}

bool window_should_close(const Window* window) { return glfwWindowShouldClose(handle_of(window)); }
void window_wait_events(void) { glfwWaitEvents(); }
double window_time(void) { return glfwGetTime(); }
void window_set_title(Window* window, const char* title) { glfwSetWindowTitle(handle_of(window), title); }

void window_poll_events(Window* window) {
    window->input.mouse_dx = 0.0;
    window->input.mouse_dy = 0.0;
    window->input.scroll_dy = 0.0;
    glfwPollEvents();
}

void window_framebuffer_size(const Window* window, uint32_t* width, uint32_t* height) {
    int w = 0, h = 0;
    glfwGetFramebufferSize(handle_of(window), &w, &h);
    *width = (uint32_t)(w > 0 ? w : 0);
    *height = (uint32_t)(h > 0 ? h : 0);
}

const char* const* window_vulkan_extensions(uint32_t* count) {
    const char** extensions = glfwGetRequiredInstanceExtensions(count);
    if (!extensions) FATAL("GLFW could not determine the Vulkan surface extensions");
    return extensions;
}

VkResult window_create_surface(const Window* window, VkInstance instance, VkSurfaceKHR* out) {
    return glfwCreateWindowSurface(instance, handle_of(window), NULL, out);
}

/* Hide the cursor and report unbounded relative motion (for mouse-look). */
static void capture_mouse(Window* window, bool capture) {
    PlatformInput* in = &window->input;
    if (in->mouse_captured == capture) return;
    in->mouse_captured = capture;
    GLFWwindow* handle = handle_of(window);
    glfwSetInputMode(handle, GLFW_CURSOR, capture ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
    /* Raw motion skips OS mouse acceleration, which feels better for camera control. */
    if (glfwRawMouseMotionSupported()) {
        glfwSetInputMode(handle, GLFW_RAW_MOUSE_MOTION, capture ? GLFW_TRUE : GLFW_FALSE);
    }
    /* The cursor jumps when the mode changes; don't turn that into a camera jerk. */
    in->has_mouse_position = false;
}

static bool key(GLFWwindow* handle, int glfw_key) { return glfwGetKey(handle, glfw_key) == GLFW_PRESS; }

/*
 *   Hold right mouse button : look around
 *   W / A / S / D           : move forward / left / back / right
 *   Space or E / Ctrl or Q  : move up / down (world space)
 *   Shift                   : move 4x faster
 *   Mouse wheel             : change movement speed
 *   N                       : next animation
 *   P                       : next quality preset
 *   M                       : next model (of those given on the command line)
 *   F                       : volumetric fog on or off
 *   I                       : light probes on or off
 *   T                       : temporal anti-aliasing on or off
 *   Esc                     : quit
 */
void window_read_controls(Window* window, Controls* out) {
    GLFWwindow* handle = handle_of(window);
    PlatformInput* in = &window->input;
    *out = (Controls){0};

    bool looking = glfwGetMouseButton(handle, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS;
    capture_mouse(window, looking);
    if (looking) {
        out->look_yaw = (float)in->mouse_dx * LOOK_SENSITIVITY;
        out->look_pitch = -(float)in->mouse_dy * LOOK_SENSITIVITY;
    }
    out->speed_steps = (float)in->scroll_dy;

    out->move_forward = (float)key(handle, GLFW_KEY_W) - (float)key(handle, GLFW_KEY_S);
    out->move_right = (float)key(handle, GLFW_KEY_D) - (float)key(handle, GLFW_KEY_A);
    out->move_up = (float)(key(handle, GLFW_KEY_SPACE) || key(handle, GLFW_KEY_E)) -
                   (float)(key(handle, GLFW_KEY_LEFT_CONTROL) || key(handle, GLFW_KEY_Q));
    out->fast = key(handle, GLFW_KEY_LEFT_SHIFT) || key(handle, GLFW_KEY_RIGHT_SHIFT);

    bool next = key(handle, GLFW_KEY_N);
    out->next_animation = next && !in->next_key_was_down;
    in->next_key_was_down = next;
    bool quality = key(handle, GLFW_KEY_P);
    out->next_quality = quality && !in->quality_key_was_down;
    in->quality_key_was_down = quality;
    bool model = key(handle, GLFW_KEY_M);
    out->next_model = model && !in->model_key_was_down;
    in->model_key_was_down = model;
    bool fog = key(handle, GLFW_KEY_F);
    out->toggle_fog = fog && !in->fog_key_was_down;
    in->fog_key_was_down = fog;
    bool probes = key(handle, GLFW_KEY_I);
    out->toggle_probes = probes && !in->probes_key_was_down;
    in->probes_key_was_down = probes;
    bool taa = key(handle, GLFW_KEY_T);
    out->toggle_taa = taa && !in->taa_key_was_down;
    in->taa_key_was_down = taa;
    bool ssr = key(handle, GLFW_KEY_R);
    out->toggle_ssr = ssr && !in->ssr_key_was_down;
    in->ssr_key_was_down = ssr;
    out->quit = key(handle, GLFW_KEY_ESCAPE);

    if (window->opened_path[0]) {
        memcpy(window->open_path, window->opened_path, sizeof(window->open_path));
        window->opened_path[0] = '\0';
        out->open_path = window->open_path;
    }
}
