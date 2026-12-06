#ifndef ENGINE_WINDOW_H
#define ENGINE_WINDOW_H

#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

/*
 * The platform layer: the window Vulkan draws into, a clock, and the
 * player's controls. window_glfw.c implements it on desktops (GLFW: Linux,
 * Windows, macOS), window_android.c on Android. Everything else in the
 * engine only uses this header.
 */

/* What the player asks for this frame, whatever the input device: keyboard
 * and mouse on desktops, touch sticks on phones. */
typedef struct Controls {
    float move_right, move_up, move_forward; /* -1..1 each; touch gives in-between values */
    float look_yaw, look_pitch;              /* radians to turn this frame (+ = right, up) */
    float speed_steps;                       /* change of movement speed, in 20% steps */
    bool fast;                               /* move 4x faster (and run, in play mode) */
    bool jump;                               /* pressed this frame: in play mode, the character jumps */
    bool analog_move;                        /* move_* come from a stick: how far it's pushed sets the pace */
    bool next_animation;                     /* pressed this frame */
    bool next_quality;                       /* pressed this frame: cycle the quality presets */
    bool next_model;                         /* pressed this frame: the next model in the list */
    bool toggle_fog;                         /* pressed this frame: volumetric fog on or off */
    bool toggle_probes;                      /* pressed this frame: light probes on or off */
    bool toggle_taa;                         /* pressed this frame: temporal anti-aliasing on or off */
    bool toggle_ssr;                         /* pressed this frame: screen-space reflections on or off */
    bool toggle_menu;                        /* pressed this frame: the model menu opens or closes */
    /* A tap (a click on desktops) this frame, at (tap_x, tap_y) in pixels
     * of the screen as the user holds it, origin top left: what the menu
     * reads. */
    bool tapped;
    float tap_x, tap_y;
    bool menu_up, menu_down, menu_choose;    /* pressed this frame: the menu by keyboard */
    bool back;                               /* pressed this frame: Esc, Android's back: closes the menu */
    /* The scene editor (desktop only): F2 opens and closes it; the left
     * button held (not while looking) at (pointer_x, pointer_y), framebuffer
     * pixels like tap_x, tap_y; Ctrl+S saves and Ctrl+Z undoes. */
    bool toggle_editor;
    bool pointer_down;
    float pointer_x, pointer_y;
    bool save, undo;
    /* Pressed this frame: Insert or Ctrl+N (add an entity, from a list of
     * models), Ctrl+D (copy the selected one), Delete or Backspace (delete
     * it), G (the next grid size). `command`: Ctrl is held (with the wheel,
     * the editor scales what's selected). */
    bool add_entity, duplicate_entity, delete_entity, toggle_grid;
    bool command;
    /* A file the user chose this frame (dropped on the window, or picked
     * with Android's file picker), or NULL. Valid until the next
     * window_read_controls. */
    const char* open_path;
    bool quit;
} Controls;

#define WINDOW_PATH_MAX 1024

#ifdef __ANDROID__
/* One finger on the screen, tracked from the moment it touched down. */
typedef struct TouchPointer {
    bool active;
    int32_t id;              /* the pointer id Android gives it */
    float start_x, start_y;  /* where it touched down, in pixels */
    float x, y;              /* where it is now */
    double down_time;        /* window_time() when it touched down */
    bool moved;              /* went farther than a tap allows */
} TouchPointer;

typedef struct PlatformInput {
    TouchPointer move_stick; /* left half of the screen: a virtual joystick */
    TouchPointer look_drag;  /* right half: drag to look around */
    TouchPointer second_look; /* a second finger on the right half, for a two-finger tap */
    float look_dx, look_dy;  /* drag since the last window_read_controls, in pixels */
    bool tapped;             /* a quick tap on the right half since the last window_read_controls */
    bool tapped_left;        /* and on the left half */
    bool held;               /* a finger held still on the right half, then lifted */
    bool held_left;          /* and on the left half (window_android_take_picker_request) */
    bool tapped_two;         /* a quick tap with two fingers on the right half */
    bool flicked_up;         /* a quick upward flick on the right half */
    bool tapped_anywhere;    /* any quick tap, at tap_x, tap_y (for the menu) */
    float tap_x, tap_y;
    bool back;               /* the back button or gesture, while the menu is open */
    bool menu_open;          /* told by android_main: the back button closes it instead of the app */
    float gyro_yaw, gyro_pitch; /* turning from the gyroscope since the last window_read_controls, radians */
} PlatformInput;
#else
typedef struct PlatformInput {
    double mouse_x, mouse_y;   /* cursor position in screen coordinates */
    double mouse_dx, mouse_dy; /* movement since the last window_poll_events */
    double scroll_dy;          /* wheel movement since the last window_poll_events */
    bool has_mouse_position;   /* false until the first cursor event (avoids a jump) */
    bool mouse_captured;       /* cursor hidden and locked to the window */
    bool next_key_was_down;    /* for turning the N key into a single press */
    bool quality_key_was_down; /* the same for P */
    bool model_key_was_down;   /* and for M */
    bool fog_key_was_down;     /* and for F */
    bool probes_key_was_down;  /* and for I */
    bool taa_key_was_down;     /* and for T */
    bool ssr_key_was_down;     /* and for R */
    bool jump_key_was_down;    /* and for Space */
    bool menu_key_was_down;    /* and for Tab */
    bool up_key_was_down, down_key_was_down, enter_key_was_down, escape_key_was_down;
    bool click_was_down;       /* the left mouse button */
    bool editor_key_was_down, save_key_was_down, undo_key_was_down; /* F2, Ctrl+S, Ctrl+Z */
    bool add_key_was_down, duplicate_key_was_down, delete_key_was_down, grid_key_was_down;
    bool editor_open;          /* told by main.c: Ctrl is for the editor's shortcuts, not for flying down */
} PlatformInput;
#endif

typedef struct Window {
    /* GLFWwindow*, or ANativeWindow* (NULL while Android has taken it away,
     * for example while the app is in the background). */
    void* native;
    bool resized; /* set when the drawable size changes; cleared by the renderer */
    PlatformInput input;
    char opened_path[WINDOW_PATH_MAX]; /* a file chosen since the last window_read_controls ("" = none) */
    char open_path[WINDOW_PATH_MAX];   /* the one handed out in Controls.open_path */
    /* A folder for files worth keeping between runs, but safe to lose (the
     * pipeline cache): ~/.cache/engine on Linux, the app's own storage on
     * Android ("" = none). */
    char cache_dir[WINDOW_PATH_MAX];
} Window;

/* Records a file the user chose, for the next window_read_controls. */
void window_file_opened(Window* window, const char* path);

/* Fills `out` from this frame's input and resets the per-frame deltas. */
void window_read_controls(Window* window, Controls* out);
/* The drawable size in pixels (0 x 0 while minimised or without a surface). */
void window_framebuffer_size(const Window* window, uint32_t* width, uint32_t* height);
/* Seconds since some fixed point in the past. */
double window_time(void);

/* The instance extensions Vulkan needs to draw into this platform's windows. */
const char* const* window_vulkan_extensions(uint32_t* count);
VkResult window_create_surface(const Window* window, VkInstance instance, VkSurfaceKHR* out);

#ifndef __ANDROID__
/* Desktop only: a real window with a title bar, opened and closed by the program. */
void window_init(Window* window, const char* title, int width, int height);
void window_shutdown(Window* window);
bool window_should_close(const Window* window);
/* Resets per-frame input deltas, then processes pending events. */
void window_poll_events(Window* window);
void window_wait_events(void);
void window_set_title(Window* window, const char* title);
#endif

#endif
