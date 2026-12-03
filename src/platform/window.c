#include "platform/window.h"

#include "core/log.h"

static void glfw_error_callback(int code, const char* description) {
    LOG_ERROR("GLFW error %d: %s", code, description);
}

static void framebuffer_size_callback(GLFWwindow* handle, int width, int height) {
    Window* window = glfwGetWindowUserPointer(handle);
    window->resized = true;
}

void window_init(Window* window, const char* title, int width, int height) {
    glfwSetErrorCallback(glfw_error_callback);
    if (!glfwInit()) FATAL("glfwInit failed");
    if (!glfwVulkanSupported()) FATAL("GLFW reports no Vulkan loader/ICD on this system");

    /* We render with Vulkan, so GLFW must not create an OpenGL context. */
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);

    window->handle = glfwCreateWindow(width, height, title, NULL, NULL);
    if (!window->handle) FATAL("glfwCreateWindow failed");
    window->resized = false;

    glfwSetWindowUserPointer(window->handle, window);
    glfwSetFramebufferSizeCallback(window->handle, framebuffer_size_callback);
}

void window_shutdown(Window* window) {
    if (window->handle) glfwDestroyWindow(window->handle);
    window->handle = NULL;
    glfwTerminate();
}

bool window_should_close(const Window* window) { return glfwWindowShouldClose(window->handle); }
void window_poll_events(void) { glfwPollEvents(); }
void window_wait_events(void) { glfwWaitEvents(); }
double window_time(void) { return glfwGetTime(); }

void window_framebuffer_size(const Window* window, uint32_t* width, uint32_t* height) {
    int w = 0, h = 0;
    glfwGetFramebufferSize(window->handle, &w, &h);
    *width = (uint32_t)(w > 0 ? w : 0);
    *height = (uint32_t)(h > 0 ? h : 0);
}

bool window_key_down(const Window* window, int glfw_key) {
    return glfwGetKey(window->handle, glfw_key) == GLFW_PRESS;
}
