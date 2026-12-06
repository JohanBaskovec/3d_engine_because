/* The platform layer on desktops, through GLFW. */
#define _POSIX_C_SOURCE 200809L /* mkdir */
#include "platform/window.h"

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#include <errno.h>
#endif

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

static bool make_folder(const char* path) {
#ifdef _WIN32
    return _mkdir(path) == 0 || errno == EEXIST;
#else
    struct stat st;
    return mkdir(path, 0755) == 0 || (stat(path, &st) == 0 && S_ISDIR(st.st_mode));
#endif
}

/* Where the XDG convention puts caches ($XDG_CACHE_HOME, else ~/.cache), or
 * %LOCALAPPDATA% on Windows, plus a folder of ours: "" if there's none. */
static void find_cache_dir(char* out, size_t size) {
    out[0] = '\0';
    char base[WINDOW_PATH_MAX];
#ifdef _WIN32
    const char* local = getenv("LOCALAPPDATA");
    if (!local || !local[0]) return;
    snprintf(base, sizeof(base), "%s", local);
#else
    const char* xdg = getenv("XDG_CACHE_HOME");
    const char* home = getenv("HOME");
    if (xdg && xdg[0]) snprintf(base, sizeof(base), "%s", xdg);
    else if (home && home[0]) snprintf(base, sizeof(base), "%s/.cache", home);
    else return;
#endif
    char dir[WINDOW_PATH_MAX + 16];
    snprintf(dir, sizeof(dir), "%s/engine", base);
    if (strlen(dir) >= size || !make_folder(base) || !make_folder(dir)) return;
    snprintf(out, size, "%s", dir);
}

void window_init(Window* window, const char* title, int width, int height) {
    glfwSetErrorCallback(glfw_error_callback);
    if (!glfwInit()) FATAL("glfwInit failed");
    if (!glfwVulkanSupported()) FATAL("GLFW reports no Vulkan loader/ICD on this system");

    /* We render with Vulkan, so GLFW must not create an OpenGL context. */
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);

    *window = (Window){0};
    find_cache_dir(window->cache_dir, sizeof(window->cache_dir));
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
 *   Space or E / Ctrl or Q  : move up / down (world space); Space jumps in play mode
 *   Shift                   : move 4x faster
 *   Mouse wheel             : change movement speed
 *   N                       : next animation
 *   P                       : next quality preset
 *   M                       : next model (of those given on the command line)
 *   F                       : volumetric fog on or off
 *   I                       : light probes on or off
 *   T                       : temporal anti-aliasing on or off
 *   R                       : screen-space reflections on or off
 *   Tab                     : the model menu (arrows and Enter, or click, to choose)
 *   F2                      : the scene editor (click to select, drag to move, Ctrl+S saves;
 *                             Insert or Ctrl+N adds, Ctrl+D copies, Delete deletes, G the grid,
 *                             Ctrl+wheel scales)
 *   Esc                     : close the menu or the editor, or quit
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

    /* Ctrl+S and Ctrl+Z are the editor's: S doesn't move back meanwhile (and
     * with the editor open, Ctrl doesn't fly down while it's held). */
    bool ctrl = key(handle, GLFW_KEY_LEFT_CONTROL) || key(handle, GLFW_KEY_RIGHT_CONTROL);
    bool save = ctrl && key(handle, GLFW_KEY_S), undo = ctrl && key(handle, GLFW_KEY_Z);
    out->save = save && !in->save_key_was_down;
    out->undo = undo && !in->undo_key_was_down;
    in->save_key_was_down = save;
    in->undo_key_was_down = undo;
    /* The editor's other keys. */
    bool add = key(handle, GLFW_KEY_INSERT) || (ctrl && key(handle, GLFW_KEY_N));
    bool duplicate = ctrl && key(handle, GLFW_KEY_D);
    bool remove = key(handle, GLFW_KEY_DELETE) || key(handle, GLFW_KEY_BACKSPACE);
    bool grid = key(handle, GLFW_KEY_G);
    out->add_entity = add && !in->add_key_was_down;
    out->duplicate_entity = duplicate && !in->duplicate_key_was_down;
    out->delete_entity = remove && !in->delete_key_was_down;
    out->toggle_grid = grid && !in->grid_key_was_down;
    in->add_key_was_down = add;
    in->duplicate_key_was_down = duplicate;
    in->delete_key_was_down = remove;
    in->grid_key_was_down = grid;
    out->command = ctrl;
    bool editor = key(handle, GLFW_KEY_F2);
    out->toggle_editor = editor && !in->editor_key_was_down;
    in->editor_key_was_down = editor;
    out->move_forward = (float)key(handle, GLFW_KEY_W) - (float)(key(handle, GLFW_KEY_S) && !ctrl);
    /* With the editor open, Ctrl+D copies rather than moving right. */
    bool shortcut = ctrl && in->editor_open;
    out->move_right = (float)(key(handle, GLFW_KEY_D) && !shortcut) - (float)key(handle, GLFW_KEY_A);
    out->move_up = (float)(key(handle, GLFW_KEY_SPACE) || key(handle, GLFW_KEY_E)) -
                   (float)((key(handle, GLFW_KEY_LEFT_CONTROL) && !in->editor_open) || key(handle, GLFW_KEY_Q));
    out->fast = key(handle, GLFW_KEY_LEFT_SHIFT) || key(handle, GLFW_KEY_RIGHT_SHIFT);

    bool next = key(handle, GLFW_KEY_N) && !shortcut;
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
    bool jump = key(handle, GLFW_KEY_SPACE);
    out->jump = jump && !in->jump_key_was_down;
    in->jump_key_was_down = jump;
    bool menu = key(handle, GLFW_KEY_TAB);
    out->toggle_menu = menu && !in->menu_key_was_down;
    in->menu_key_was_down = menu;
    bool up = key(handle, GLFW_KEY_UP), down = key(handle, GLFW_KEY_DOWN);
    bool enter = key(handle, GLFW_KEY_ENTER) || key(handle, GLFW_KEY_KP_ENTER);
    out->menu_up = up && !in->up_key_was_down;
    out->menu_down = down && !in->down_key_was_down;
    out->menu_choose = enter && !in->enter_key_was_down;
    in->up_key_was_down = up;
    in->down_key_was_down = down;
    in->enter_key_was_down = enter;
    /* One press: closes the menu if it's open (the app says), else quits. */
    bool escape = key(handle, GLFW_KEY_ESCAPE);
    out->back = escape && !in->escape_key_was_down;
    out->quit = out->back;
    in->escape_key_was_down = escape;
    /* A left click, where the cursor is, in framebuffer pixels (the cursor's
     * coordinates are the screen's, which a high-density display scales). */
    bool click = glfwGetMouseButton(handle, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
    {
        double x, y;
        int window_w, window_h, fb_w, fb_h;
        glfwGetCursorPos(handle, &x, &y);
        glfwGetWindowSize(handle, &window_w, &window_h);
        glfwGetFramebufferSize(handle, &fb_w, &fb_h);
        out->pointer_x = (float)(x * (window_w > 0 ? (double)fb_w / window_w : 1.0));
        out->pointer_y = (float)(y * (window_h > 0 ? (double)fb_h / window_h : 1.0));
    }
    out->pointer_down = click && !looking;
    if (click && !in->click_was_down && !looking) {
        out->tapped = true;
        out->tap_x = out->pointer_x;
        out->tap_y = out->pointer_y;
    }
    in->click_was_down = click;

    if (window->opened_path[0]) {
        memcpy(window->open_path, window->opened_path, sizeof(window->open_path));
        window->opened_path[0] = '\0';
        out->open_path = window->open_path;
    }
}
