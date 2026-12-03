#ifndef ENGINE_WINDOW_H
#define ENGINE_WINDOW_H

#include <stdbool.h>
#include <stdint.h>

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

typedef struct Window {
    GLFWwindow* handle;
    bool resized; /* set when the framebuffer size changes; cleared by the renderer */
} Window;

void window_init(Window* window, const char* title, int width, int height);
void window_shutdown(Window* window);

bool window_should_close(const Window* window);
void window_poll_events(void);
void window_wait_events(void);
void window_framebuffer_size(const Window* window, uint32_t* width, uint32_t* height);
bool window_key_down(const Window* window, int glfw_key);
double window_time(void);

#endif
