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
#include <android/window.h>
#include <android_native_app_glue.h>
#include <stdlib.h>

#include "app.h"
#include "core/file.h"
#include "core/log.h"
#include "platform/window_android.h"

#define STATUS_LOG_SECONDS 5.0 /* how often the fps line goes to logcat */

typedef struct AndroidState {
    Window window;
    App* app; /* created when the first window arrives */
    bool focused;
    double last_status_log;
} AndroidState;

static bool can_render(const AndroidState* s) { return s->app && s->window.native && s->focused; }

static void handle_command(struct android_app* android, int32_t command) {
    AndroidState* s = android->userData;
    switch (command) {
        case APP_CMD_INIT_WINDOW:
            window_android_set_native(&s->window, android->window);
            if (!s->app) {
                s->app = malloc(sizeof(App));
                if (!s->app) FATAL("Out of memory");
                AppOptions opts = app_default_options();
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

void android_main(struct android_app* android) {
    AndroidState state = {0};
    android->userData = &state;
    android->onAppCmd = handle_command;
    android->onInputEvent = handle_input;
    file_set_asset_manager(android->activity->assetManager);
    /* A demo is watched, not touched all the time: don't let the screen dim. */
    ANativeActivity_setWindowFlags(android->activity, AWINDOW_FLAG_KEEP_SCREEN_ON | AWINDOW_FLAG_FULLSCREEN, 0);
    LOG_INFO("Starting");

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
