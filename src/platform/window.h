#ifndef ENGINE_WINDOW_H
#define ENGINE_WINDOW_H

#include <stdbool.h>
#include <stdint.h>

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

/* Per-frame mouse input, accumulated from GLFW callbacks. */
typedef struct MouseInput {
    double x, y;          /* cursor position in screen coordinates */
    double dx, dy;        /* movement since the last window_poll_events */
    double scroll_dy;     /* wheel movement since the last window_poll_events */
    bool has_position;    /* false until the first cursor event (avoids a jump) */
    bool captured;        /* cursor hidden and locked to the window */
} MouseInput;

typedef struct Window {
    GLFWwindow* handle;
    bool resized; /* set when the framebuffer size changes; cleared by the renderer */
    MouseInput mouse;
} Window;

void window_init(Window* window, const char* title, int width, int height);
void window_shutdown(Window* window);

bool window_should_close(const Window* window);
/* Resets per-frame input deltas, then processes pending events. */
void window_poll_events(Window* window);
void window_wait_events(void);
void window_framebuffer_size(const Window* window, uint32_t* width, uint32_t* height);
double window_time(void);
void window_set_title(Window* window, const char* title);

bool window_key_down(const Window* window, int glfw_key);
bool window_mouse_button_down(const Window* window, int glfw_button);
/* Hide the cursor and report unbounded relative motion (for mouse-look). */
void window_capture_mouse(Window* window, bool capture);

#endif
