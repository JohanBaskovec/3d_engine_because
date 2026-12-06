/* The platform layer on Android: the activity's native window, and touch
 * controls. android_main.c runs the app and feeds events in here. */
#define VK_USE_PLATFORM_ANDROID_KHR
#include "platform/window_android.h"

#include "platform/gyro.h"

#include <android/input.h>
#include <android/native_window.h>
#include <math.h>
#include <string.h>
#include <time.h>

/*
 * Touch controls, for a phone held sideways:
 *
 *   left half   a virtual joystick: put a finger down anywhere and slide it
 *               away from that spot to move (forward, back, sideways), more
 *               slowly for small slides
 *   right half  drag to look around; a quick flick upwards jumps in play mode
 *   two-finger tap  right half: volumetric fog on or off
 *   quick tap   right half: next animation (after the model's own, a blend
 *               of its walk and run, then play mode: the stick walks the
 *               model around); left half: next quality preset
 *   hold still  right half: the model menu (tap a row to choose, outside it
 *               or the back button to close); left half: open a file (the
 *               system's file picker), once the finger lifts
 *   turning the phone  turns the camera, once gyroscope look is on (in the menu)
 *
 * The camera flies where it looks, so look up and push forward to climb.
 */
#define STICK_RADIUS 0.12f            /* finger travel for full speed, as a fraction of the screen height */
#define LOOK_RADIANS_PER_WIDTH 3.0f   /* turning for a drag across the whole screen width */
#define TAP_SECONDS 0.25              /* longer than this is a press, not a tap */
#define HOLD_SECONDS 0.6              /* a press still this long is a hold */
#define TAP_SLOP 0.02f                /* finger travel still counted as a tap, as a fraction of the height */
#define FLICK_SECONDS 0.3             /* a flick is quick, */
#define FLICK_DISTANCE 0.08f          /* this far (a fraction of the height), and mostly up */

static ANativeWindow* native_of(const Window* window) { return (ANativeWindow*)window->native; }

void window_android_set_native(Window* window, ANativeWindow* native) {
    window->native = native;
    bool menu_open = window->input.menu_open;
    window->input = (PlatformInput){.menu_open = menu_open}; /* fingers down before the switch don't count */
    window->resized = true;
}

void window_framebuffer_size(const Window* window, uint32_t* width, uint32_t* height) {
    ANativeWindow* native = native_of(window);
    int32_t w = native ? ANativeWindow_getWidth(native) : 0;
    int32_t h = native ? ANativeWindow_getHeight(native) : 0;
    *width = (uint32_t)(w > 0 ? w : 0);
    *height = (uint32_t)(h > 0 ? h : 0);
}

double window_time(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

const char* const* window_vulkan_extensions(uint32_t* count) {
    static const char* const extensions[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_ANDROID_SURFACE_EXTENSION_NAME};
    *count = 2;
    return extensions;
}

VkResult window_create_surface(const Window* window, VkInstance instance, VkSurfaceKHR* out) {
    VkAndroidSurfaceCreateInfoKHR info = {
        .sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR,
        .window = native_of(window),
    };
    return vkCreateAndroidSurfaceKHR(instance, &info, NULL, out);
}

/* The screen size touches are measured against (the window is the whole screen). */
static void screen_size(const Window* window, float* width, float* height) {
    uint32_t w, h;
    window_framebuffer_size(window, &w, &h);
    *width = w ? (float)w : 1.0f;
    *height = h ? (float)h : 1.0f;
}

static void touch_down(Window* window, int32_t id, float x, float y) {
    PlatformInput* in = &window->input;
    float width, height;
    screen_size(window, &width, &height);
    TouchPointer* p = x < 0.5f * width ? &in->move_stick : &in->look_drag;
    if (p->active) {
        /* A second finger on the right half may be a two-finger tap; the
         * first finger's lift then isn't a tap of its own. Other extra
         * fingers are ignored. */
        if (p == &in->look_drag && !in->second_look.active) {
            p->moved = true;
            in->second_look = (TouchPointer){.active = true, .id = id, .start_x = x, .start_y = y, .x = x, .y = y,
                                             .down_time = window_time()};
        }
        return;
    }
    *p = (TouchPointer){.active = true, .id = id, .start_x = x, .start_y = y, .x = x, .y = y,
                        .down_time = window_time()};
}

static void touch_move(Window* window, int32_t id, float x, float y) {
    PlatformInput* in = &window->input;
    float width, height;
    screen_size(window, &width, &height);
    TouchPointer* pointers[3] = {&in->move_stick, &in->look_drag, &in->second_look};
    for (int i = 0; i < 3; ++i) {
        TouchPointer* p = pointers[i];
        if (!p->active || p->id != id) continue;
        if (p == &in->look_drag) {
            in->look_dx += x - p->x;
            in->look_dy += y - p->y;
        }
        p->x = x;
        p->y = y;
        if (hypotf(x - p->start_x, y - p->start_y) > TAP_SLOP * height) p->moved = true;
    }
}

static void touch_up(Window* window, int32_t id) {
    PlatformInput* in = &window->input;
    if (in->move_stick.active && in->move_stick.id == id) {
        TouchPointer* p = &in->move_stick;
        double held_for = window_time() - p->down_time;
        if (!p->moved && held_for < TAP_SECONDS) {
            in->tapped_left = true;
            in->tapped_anywhere = true;
            in->tap_x = p->x;
            in->tap_y = p->y;
        }
        if (!p->moved && held_for >= HOLD_SECONDS) in->held_left = true;
        p->active = false;
    }
    if (in->second_look.active && in->second_look.id == id) {
        TouchPointer* p = &in->second_look;
        if (!p->moved && window_time() - p->down_time < TAP_SECONDS) in->tapped_two = true;
        p->active = false;
    }
    if (in->look_drag.active && in->look_drag.id == id) {
        TouchPointer* p = &in->look_drag;
        double held_for = window_time() - p->down_time;
        if (!p->moved && held_for < TAP_SECONDS) {
            in->tapped = true;
            in->tapped_anywhere = true;
            in->tap_x = p->x;
            in->tap_y = p->y;
        }
        if (!p->moved && held_for >= HOLD_SECONDS) in->held = true;
        float width, height;
        screen_size(window, &width, &height);
        float up = p->start_y - p->y, across = fabsf(p->x - p->start_x);
        if (held_for < FLICK_SECONDS && up > FLICK_DISTANCE * height && up > 2.0f * across) in->flicked_up = true;
        p->active = false;
    }
}

bool window_android_handle_input(Window* window, const AInputEvent* event) {
    if (AInputEvent_getType(event) == AINPUT_EVENT_TYPE_KEY) {
        /* The back button closes the menu while it's open; otherwise it's
         * left to Android, which closes the app. (From Android 13 on, back
         * comes through EngineActivity's callback instead: see
         * window_android_back.) */
        if (AKeyEvent_getKeyCode(event) != AKEYCODE_BACK || !window->input.menu_open) return false;
        if (AKeyEvent_getAction(event) == AKEY_EVENT_ACTION_UP) window->input.back = true;
        return true;
    }
    if (AInputEvent_getType(event) != AINPUT_EVENT_TYPE_MOTION) return false;
    int32_t action = AMotionEvent_getAction(event);
    int32_t kind = action & AMOTION_EVENT_ACTION_MASK;
    size_t index =
        (size_t)((action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);

    switch (kind) {
        case AMOTION_EVENT_ACTION_DOWN:
        case AMOTION_EVENT_ACTION_POINTER_DOWN:
            touch_down(window, AMotionEvent_getPointerId(event, index), AMotionEvent_getX(event, index),
                       AMotionEvent_getY(event, index));
            break;
        case AMOTION_EVENT_ACTION_MOVE:
            /* One event carries every finger that is down. */
            for (size_t i = 0; i < AMotionEvent_getPointerCount(event); ++i) {
                touch_move(window, AMotionEvent_getPointerId(event, i), AMotionEvent_getX(event, i),
                           AMotionEvent_getY(event, i));
            }
            break;
        case AMOTION_EVENT_ACTION_UP:
        case AMOTION_EVENT_ACTION_POINTER_UP:
            touch_up(window, AMotionEvent_getPointerId(event, index));
            break;
        case AMOTION_EVENT_ACTION_CANCEL:
            window->input.move_stick.active = false;
            window->input.look_drag.active = false;
            window->input.second_look.active = false;
            break;
        default: break;
    }
    return true;
}

void window_read_controls(Window* window, Controls* out) {
    PlatformInput* in = &window->input;
    float width, height;
    screen_size(window, &width, &height);
    *out = (Controls){0};

    const TouchPointer* stick = &in->move_stick;
    if (stick->active) {
        /* Offset from where the finger came down, as a fraction of full tilt. */
        float radius = STICK_RADIUS * height;
        float dx = (stick->x - stick->start_x) / radius;
        float dy = (stick->y - stick->start_y) / radius;
        float length = hypotf(dx, dy);
        if (length > 1.0f) {
            dx /= length;
            dy /= length;
        }
        out->move_right = dx;
        out->move_forward = -dy; /* screen y grows downwards: sliding up moves forward */
        out->analog_move = true;
    }

    float radians_per_pixel = LOOK_RADIANS_PER_WIDTH / width;
    out->look_yaw = in->look_dx * radians_per_pixel;
    out->look_pitch = -in->look_dy * radians_per_pixel;
    out->next_animation = in->tapped;
    out->next_quality = in->tapped_left;
    out->toggle_menu = in->held;
    out->tapped = in->tapped_anywhere;
    out->tap_x = in->tap_x;
    out->tap_y = in->tap_y;
    out->back = in->back;
    out->look_yaw += in->gyro_yaw;
    out->look_pitch += in->gyro_pitch;
    out->toggle_fog = in->tapped_two;
    out->jump = in->flicked_up;
    if (window->opened_path[0]) {
        memcpy(window->open_path, window->opened_path, sizeof(window->open_path));
        window->opened_path[0] = '\0';
        out->open_path = window->open_path;
    }

    in->look_dx = 0.0f;
    in->look_dy = 0.0f;
    in->tapped = false;
    in->tapped_left = false;
    in->held = false;
    in->tapped_two = false;
    in->flicked_up = false;
    in->tapped_anywhere = false;
    in->back = false;
    in->gyro_yaw = 0.0f;
    in->gyro_pitch = 0.0f;
}

void window_android_back(Window* window) {
    if (window->input.menu_open) window->input.back = true;
}

void window_android_add_gyro(Window* window, int rotation, float gx, float gy, float dt) {
    gyro_to_look(rotation, gx, gy, dt, &window->input.gyro_yaw, &window->input.gyro_pitch);
}

bool window_android_take_picker_request(Window* window) {
    bool requested = window->input.held_left;
    window->input.held_left = false;
    return requested;
}
