#include "platform/window.h"

#include "core/log.h"

static void glfw_error_callback(int code, const char* description) {
    LOG_ERROR("GLFW error %d: %s", code, description);
}

static void framebuffer_size_callback(GLFWwindow* handle, int width, int height) {
    Window* window = glfwGetWindowUserPointer(handle);
    window->resized = true;
}

static void cursor_pos_callback(GLFWwindow* handle, double x, double y) {
    Window* window = glfwGetWindowUserPointer(handle);
    MouseInput* m = &window->mouse;
    if (m->has_position) {
        m->dx += x - m->x;
        m->dy += y - m->y;
    }
    m->x = x;
    m->y = y;
    m->has_position = true;
}

static void scroll_callback(GLFWwindow* handle, double dx, double dy) {
    Window* window = glfwGetWindowUserPointer(handle);
    window->mouse.scroll_dy += dy;
}

void window_init(Window* window, const char* title, int width, int height) {
    glfwSetErrorCallback(glfw_error_callback);
    if (!glfwInit()) FATAL("glfwInit failed");
    if (!glfwVulkanSupported()) FATAL("GLFW reports no Vulkan loader/ICD on this system");

    /* We render with Vulkan, so GLFW must not create an OpenGL context. */
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);

    *window = (Window){0};
    window->handle = glfwCreateWindow(width, height, title, NULL, NULL);
    if (!window->handle) FATAL("glfwCreateWindow failed");

    glfwSetWindowUserPointer(window->handle, window);
    glfwSetFramebufferSizeCallback(window->handle, framebuffer_size_callback);
    glfwSetCursorPosCallback(window->handle, cursor_pos_callback);
    glfwSetScrollCallback(window->handle, scroll_callback);
}

void window_shutdown(Window* window) {
    if (window->handle) glfwDestroyWindow(window->handle);
    window->handle = NULL;
    glfwTerminate();
}

bool window_should_close(const Window* window) { return glfwWindowShouldClose(window->handle); }
void window_wait_events(void) { glfwWaitEvents(); }
double window_time(void) { return glfwGetTime(); }
void window_set_title(Window* window, const char* title) { glfwSetWindowTitle(window->handle, title); }

void window_poll_events(Window* window) {
    window->mouse.dx = 0.0;
    window->mouse.dy = 0.0;
    window->mouse.scroll_dy = 0.0;
    glfwPollEvents();
}

void window_framebuffer_size(const Window* window, uint32_t* width, uint32_t* height) {
    int w = 0, h = 0;
    glfwGetFramebufferSize(window->handle, &w, &h);
    *width = (uint32_t)(w > 0 ? w : 0);
    *height = (uint32_t)(h > 0 ? h : 0);
}

bool window_key_down(const Window* window, int glfw_key) {
    return glfwGetKey(window->handle, glfw_key) == GLFW_PRESS;
}

bool window_mouse_button_down(const Window* window, int glfw_button) {
    return glfwGetMouseButton(window->handle, glfw_button) == GLFW_PRESS;
}

void window_capture_mouse(Window* window, bool capture) {
    if (window->mouse.captured == capture) return;
    window->mouse.captured = capture;
    glfwSetInputMode(window->handle, GLFW_CURSOR, capture ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL);
    /* Raw motion skips OS mouse acceleration, which feels better for camera control. */
    if (glfwRawMouseMotionSupported()) {
        glfwSetInputMode(window->handle, GLFW_RAW_MOUSE_MOTION, capture ? GLFW_TRUE : GLFW_FALSE);
    }
    /* The cursor jumps when the mode changes; don't turn that into a camera jerk. */
    window->mouse.has_position = false;
}
