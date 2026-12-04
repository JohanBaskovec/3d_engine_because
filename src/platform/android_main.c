/*
 * The Android entry point. The app is a NativeActivity: Android's own Java
 * activity that loads libengine.so and hands everything to native code, so
 * the project needs no Java or Kotlin. android_native_app_glue (from the
 * NDK) runs android_main on its own thread and turns the activity's
 * callbacks into events we poll for.
 *
 * The lifecycle to respect: Android creates the window after the app starts
 * and takes it away whenever the app leaves the screen (home button, another
 * app, screen off). The Vulkan surface must be destroyed before the window
 * goes, so the renderer drops it then and gets a new one when the window
 * comes back; the device, the scene and the camera all stay.
 */
#include <android/native_window.h>
#include <android/window.h>
#include <android_native_app_glue.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/system_properties.h>

#include "app.h"
#include "core/file.h"
#include "core/log.h"
#include "platform/crash_report.h"
#include "platform/error_screen.h"
#include "platform/window_android.h"

#define STATUS_LOG_SECONDS 5.0 /* how often the fps line goes to logcat */
/* Error reports go to the shared Download folder, where the Files app shows
 * them. If Android refuses (older versions), to the app's own folder. */
#define REPORT_PATH "/sdcard/Download/engine-log.txt"

typedef struct AndroidState {
    Window window;
    App* app; /* created when the first window arrives */
    bool focused;
    double last_status_log;
    bool error_redraw; /* the error screen needs drawing again */
} AndroidState;

/* For the fatal error handler, which gets called from deep inside the engine. */
static struct android_app* g_android;

static bool can_render(const AndroidState* s) { return s->app && s->window.native && s->focused; }

static void handle_command(struct android_app* android, int32_t command) {
    AndroidState* s = android->userData;
    switch (command) {
        case APP_CMD_INIT_WINDOW:
            window_android_set_native(&s->window, android->window);
            if (!s->app) {
                /* Zeroed, so the error screen can tell what was created if
                 * app_init fails halfway. */
                s->app = calloc(1, sizeof(App));
                if (!s->app) FATAL("Out of memory");
                AppOptions opts = app_default_options();
                opts.stats = true; /* no window title to show them in */
                opts.quality = QUALITY_LOW;
                opts.quality_hint = "tap the left half to change";
                app_init(s->app, &s->window, &opts);
            } else {
                renderer_attach_surface(&s->app->renderer);
            }
            break;
        case APP_CMD_TERM_WINDOW:
            /* The window is still valid until we return from here. */
            if (s->app) renderer_release_surface(&s->app->renderer);
            window_android_set_native(&s->window, NULL);
            break;
        case APP_CMD_WINDOW_RESIZED:
        case APP_CMD_CONTENT_RECT_CHANGED:
        case APP_CMD_CONFIG_CHANGED:
            s->window.resized = true;
            break;
        case APP_CMD_GAINED_FOCUS: s->focused = true; break;
        case APP_CMD_LOST_FOCUS: s->focused = false; break;
        default: break;
    }
}

static int32_t handle_input(struct android_app* android, AInputEvent* event) {
    AndroidState* s = android->userData;
    return window_android_handle_input(&s->window, event) ? 1 : 0;
}

/* ---------------------------------------------------------------------------
 * The error screen
 *
 * When the engine hits a fatal error, Android would just make the app vanish.
 * Instead, the error and the recent log are saved to a file and drawn on
 * screen by the CPU, until the user taps to close the app.
 * ------------------------------------------------------------------------- */

static void error_command(struct android_app* android, int32_t command) {
    AndroidState* s = android->userData;
    switch (command) {
        case APP_CMD_INIT_WINDOW:
        case APP_CMD_WINDOW_RESIZED:
        case APP_CMD_WINDOW_REDRAW_NEEDED:
        case APP_CMD_CONTENT_RECT_CHANGED:
        case APP_CMD_GAINED_FOCUS: s->error_redraw = true; break;
        default: break;
    }
}

static int32_t error_input(struct android_app* android, AInputEvent* event) {
    if (AInputEvent_getType(event) == AINPUT_EVENT_TYPE_MOTION &&
        (AMotionEvent_getAction(event) & AMOTION_EVENT_ACTION_MASK) == AMOTION_EVENT_ACTION_UP) {
        ANativeActivity_finish(android->activity);
    }
    return 1;
}

/* A window takes pictures from one producer at a time. While a Vulkan surface
 * is attached to it, the CPU can't draw into it, so take Vulkan off it
 * (whatever state the failure left things in: the App starts zeroed). */
static void detach_vulkan(App* app) {
    if (!app) return;
    GpuContext* ctx = &app->renderer.ctx;
    if (ctx->device) {
        vkDeviceWaitIdle(ctx->device);
        vkDestroySwapchainKHR(ctx->device, app->renderer.swapchain.handle, NULL);
        app->renderer.swapchain.handle = VK_NULL_HANDLE;
    }
    if (ctx->instance && ctx->surface) {
        vkDestroySurfaceKHR(ctx->instance, ctx->surface, NULL);
        ctx->surface = VK_NULL_HANDLE;
    }
}

static void draw_error_screen(ANativeWindow* window, const char* header, const char* body) {
    /* The CPU's pictures are shown the way they are, unrotated, 8 bits per channel. */
    ANativeWindow_setBuffersTransform(window, ANATIVEWINDOW_TRANSFORM_IDENTITY);
    ANativeWindow_setBuffersGeometry(window, 0, 0, AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM);
    ANativeWindow_Buffer buffer;
    if (ANativeWindow_lock(window, &buffer, NULL) != 0) return;
    error_screen_draw(buffer.bits, buffer.width, buffer.height, buffer.stride, header, body);
    ANativeWindow_unlockAndPost(window);
}

static void show_fatal_error(const char* message) {
    const char* saved = crash_report_write(message);
    struct android_app* android = g_android;
    if (!android) return;
    AndroidState* s = android->userData;
    detach_vulkan(s->app);

    char header[2 * LOG_LINE_LENGTH + 512];
    snprintf(header, sizeof(header), "The engine stopped because of an error:\n%s\n\n%s%s\nTap the screen to close.",
             message, saved ? "The log is saved in " : "The log couldn't be saved to a file.", saved ? saved : "");
    static char body[LOG_HISTORY_LINES * (LOG_LINE_LENGTH + 1)];
    log_history(body, sizeof(body));

    /* Our own little event loop, until the user taps or leaves. */
    android->onAppCmd = error_command;
    android->onInputEvent = error_input;
    s->error_redraw = true;
    while (!android->destroyRequested) {
        if (s->error_redraw && android->window) {
            draw_error_screen(android->window, header, body);
            s->error_redraw = false;
        }
        struct android_poll_source* source = NULL;
        if (ALooper_pollOnce(-1, NULL, NULL, (void**)&source) >= 0 && source) source->process(android, source);
    }
}

/* "Xiaomi Redmi Note 9 Pro, Android 12 (API 31)", for logs and reports. */
static void describe_device(char* out, size_t size) {
    char maker[PROP_VALUE_MAX] = "", model[PROP_VALUE_MAX] = "", release[PROP_VALUE_MAX] = "", sdk[PROP_VALUE_MAX] = "";
    __system_property_get("ro.product.manufacturer", maker);
    __system_property_get("ro.product.model", model);
    __system_property_get("ro.build.version.release", release);
    __system_property_get("ro.build.version.sdk", sdk);
    snprintf(out, size, "%s %s, Android %s (API %s)", maker, model, release, sdk);
}

void android_main(struct android_app* android) {
    AndroidState state = {0};
    android->userData = &state;
    android->onAppCmd = handle_command;
    android->onInputEvent = handle_input;
    file_set_asset_manager(android->activity->assetManager);

    char device[3 * PROP_VALUE_MAX];
    describe_device(device, sizeof(device));
    char fallback[512];
    snprintf(fallback, sizeof(fallback), "%s/engine-log.txt", android->activity->externalDataPath);
    crash_report_init(REPORT_PATH, fallback, device);
    g_android = android;
    log_set_fatal_handler(show_fatal_error);
    /* A demo is watched, not touched all the time: don't let the screen dim. */
    ANativeActivity_setWindowFlags(android->activity, AWINDOW_FLAG_KEEP_SCREEN_ON | AWINDOW_FLAG_FULLSCREEN, 0);
    LOG_INFO("Starting on %s", device);

    while (!android->destroyRequested) {
        /* Handle every pending event. With nothing to draw (no window, or in
         * the background) sleep until the next one instead of spinning. */
        for (;;) {
            struct android_poll_source* source = NULL;
            int ident = ALooper_pollOnce(can_render(&state) ? 0 : -1, NULL, NULL, (void**)&source);
            if (ident < 0) break; /* timed out (nothing left), woken up, or an error */
            if (source) source->process(android, source);
            if (android->destroyRequested) break;
        }
        if (android->destroyRequested || !can_render(&state)) continue;

        Controls controls;
        window_read_controls(&state.window, &controls);
        app_frame(state.app, &controls);
        if (state.app->status_changed) {
            state.app->status_changed = false;
            double now = window_time();
            if (now - state.last_status_log >= STATUS_LOG_SECONDS) {
                LOG_INFO("%s", state.app->status);
                state.last_status_log = now;
            }
        }
    }

    if (state.app) {
        app_shutdown(state.app);
        free(state.app);
    }
    LOG_INFO("Stopped");
}
