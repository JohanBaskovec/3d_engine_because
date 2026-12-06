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
 *
 * Opening a model: the activity is EngineActivity (android/app/src/main/java),
 * a NativeActivity with a little Java for the system's file picker. Native
 * code asks it to show the picker (open_file_picker); it copies the chosen
 * file into the app's cache folder and calls nativeFileOpened with the path,
 * from Android's UI thread, which hands it over to android_main's thread.
 * A file another app opens with the engine ("Open with", or shared to it)
 * arrives the same way; EngineActivity holds it until native code says it's
 * ready (nativeReady), as the app may only just be starting.
 *
 * The model menu is the engine's own (menu.h); Java only lends it the back
 * gesture while it's open (setMenuOpen, then nativeBack), as from Android 13
 * on back no longer reaches native code as a key.
 *
 * Gyroscope look reads the gyroscope through the NDK's sensor API, on this
 * thread's looper, while the user has it on and the app is on screen.
 */
#include <android/native_window.h>
#include <android/sensor.h>
#include <android/window.h>
#include <android_native_app_glue.h>
#include <jni.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/system_properties.h>

#include "app.h"
#include "core/array.h"
#include "core/file.h"
#include "core/log.h"
#include "platform/crash_report.h"
#include "platform/error_screen.h"
#include "platform/window_android.h"

#define STATUS_LOG_SECONDS 5.0 /* how often the fps line goes to logcat */
/* Error reports go to the shared Download folder, where the Files app shows
 * them. If Android refuses (older versions), to the app's own folder. */
#define REPORT_PATH "/sdcard/Download/engine-log.txt"
/* The log of a run without errors, saved each time the app goes to the background. */
#define RUN_LOG_PATH "/sdcard/Download/engine-run-log.txt"
#define MAX_BUNDLED_MODELS 64 /* scenes and models packed in the APK (scenes/, assets/models/) */

typedef struct AndroidState {
    Window window;
    App* app; /* created when the first window arrives */
    bool focused;
    bool menu_open;   /* what EngineActivity was last told */
    int rotation;     /* quarter turns of the screen from the device's natural orientation */
    ASensorManager* sensors;
    const ASensor* gyroscope; /* NULL: the device has none */
    ASensorEventQueue* sensor_queue;
    bool gyro_on;
    int64_t gyro_last_ns;     /* the last reading's time stamp; 0 = none yet */
    double last_status_log;
    bool error_redraw; /* the error screen needs drawing again */
} AndroidState;

/* For the fatal error handler, which gets called from deep inside the engine. */
static struct android_app* g_android;

/* ---------------------------------------------------------------------------
 * Opening a file (see the top of this file)
 * ------------------------------------------------------------------------- */

/* Written by Android's UI thread, read by android_main's: guarded. */
static pthread_mutex_t g_opened_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_opened_path[WINDOW_PATH_MAX];
static bool g_opened, g_open_failed;
static bool g_back; /* the back gesture, while the menu is open */

static void JNICALL native_file_opened(JNIEnv* env, jclass cls, jstring path) {
    (void)cls;
    const char* chars = path ? (*env)->GetStringUTFChars(env, path, NULL) : NULL;
    pthread_mutex_lock(&g_opened_lock);
    if (chars && strlen(chars) < sizeof(g_opened_path)) {
        memcpy(g_opened_path, chars, strlen(chars) + 1);
        g_opened = true;
    } else {
        g_open_failed = true;
    }
    pthread_mutex_unlock(&g_opened_lock);
    if (chars) (*env)->ReleaseStringUTFChars(env, path, chars);
    /* android_main may be asleep (the app was in the background while the
     * picker was up): wake it. */
    if (g_android) ALooper_wake(g_android->looper);
}

static void JNICALL native_back(JNIEnv* env, jclass cls) {
    (void)env;
    (void)cls;
    pthread_mutex_lock(&g_opened_lock);
    g_back = true;
    pthread_mutex_unlock(&g_opened_lock);
    if (g_android) ALooper_wake(g_android->looper);
}

/* Calls into the activity's Java code from this (native) thread, which Java
 * has to know about first: AttachCurrentThread. */
static JNIEnv* attach_java(struct android_app* android) {
    JNIEnv* env = NULL;
    JavaVM* vm = android->activity->vm;
    return (*vm)->AttachCurrentThread(vm, &env, NULL) == JNI_OK ? env : NULL;
}

static void detach_java(struct android_app* android) {
    JavaVM* vm = android->activity->vm;
    (*vm)->DetachCurrentThread(vm);
}

/* A Java exception left pending would break the next JNI call: log it and
 * clear it. */
static bool java_failed(JNIEnv* env) {
    if (!(*env)->ExceptionCheck(env)) return false;
    (*env)->ExceptionDescribe(env); /* to logcat */
    (*env)->ExceptionClear(env);
    return true;
}

/* Calls one of EngineActivity's methods (void, or returning an int into
 * *result). False if it can't (an older or missing EngineActivity). */
static bool call_activity(struct android_app* android, const char* name, const char* signature, const jvalue* args,
                          jint* result) {
    JNIEnv* env = attach_java(android);
    if (!env) return false;
    jclass cls = (*env)->GetObjectClass(env, android->activity->clazz);
    jmethodID method = (*env)->GetMethodID(env, cls, name, signature);
    bool ok = method && !java_failed(env);
    if (ok && result) *result = (*env)->CallIntMethodA(env, android->activity->clazz, method, args);
    else if (ok) (*env)->CallVoidMethodA(env, android->activity->clazz, method, args);
    if (ok) ok = !java_failed(env);
    else java_failed(env);
    (*env)->DeleteLocalRef(env, cls);
    detach_java(android);
    return ok;
}

/* Tells Java which C functions nativeFileOpened and nativeBack are. (The
 * alternative, functions named Java_dev_because_engine_EngineActivity_...,
 * are only found in libraries Java loaded itself, and NativeActivity loads
 * ours its own way.) Then that they're ready: a file opened with the engine
 * may be waiting. */
static void register_natives(struct android_app* android) {
    JNIEnv* env = attach_java(android);
    if (!env) return;
    jclass cls = (*env)->GetObjectClass(env, android->activity->clazz);
    JNINativeMethod methods[] = {
        {"nativeFileOpened", "(Ljava/lang/String;)V", (void*)native_file_opened},
        {"nativeBack", "()V", (void*)native_back},
    };
    bool ok = (*env)->RegisterNatives(env, cls, methods, (jint)ARRAY_COUNT(methods)) == JNI_OK && !java_failed(env);
    (*env)->DeleteLocalRef(env, cls);
    detach_java(android);
    if (!ok) {
        LOG_WARN("Opening files is unavailable (no EngineActivity)");
        return;
    }
    call_activity(android, "nativeReady", "()V", NULL, NULL);
}

static void open_file_picker(struct android_app* android) {
    if (!call_activity(android, "openModelFile", "()V", NULL, NULL)) {
        LOG_WARN("Opening files is unavailable (no EngineActivity)");
    }
}

/* How the screen is turned (Surface.ROTATION_*), for the gyroscope. */
static int display_rotation(struct android_app* android) {
    jint rotation = 0;
    return call_activity(android, "displayRotation", "()I", NULL, &rotation) ? (int)rotation : 0;
}

/* ---------------------------------------------------------------------------
 * Gyroscope look (see gyro.h)
 * ------------------------------------------------------------------------- */

static void gyro_init(AndroidState* s, struct android_app* android) {
    s->sensors = ASensorManager_getInstanceForPackage("dev.because.engine");
    if (!s->sensors) return;
    s->gyroscope = ASensorManager_getDefaultSensor(s->sensors, ASENSOR_TYPE_GYROSCOPE);
    if (!s->gyroscope) return;
    /* Readings wake this thread's looper with LOOPER_ID_USER. */
    s->sensor_queue = ASensorManager_createEventQueue(s->sensors, android->looper, LOOPER_ID_USER, NULL, NULL);
    if (!s->sensor_queue) s->gyroscope = NULL;
}

/* On only while it's wanted and the app is on screen: the sensor costs
 * battery. */
static void gyro_enable(AndroidState* s, bool on) {
    if (!s->gyroscope || on == s->gyro_on) return;
    if (on) {
        /* 60 readings a second, delivered as they come (no batching). */
        if (ASensorEventQueue_registerSensor(s->sensor_queue, s->gyroscope, 1000000 / 60, 0) < 0) return;
        s->gyro_last_ns = 0;
    } else {
        ASensorEventQueue_disableSensor(s->sensor_queue, s->gyroscope);
    }
    s->gyro_on = on;
}

static void gyro_read(AndroidState* s) {
    if (!s->sensor_queue) return;
    ASensorEvent events[16];
    ssize_t n;
    while ((n = ASensorEventQueue_getEvents(s->sensor_queue, events, ARRAY_COUNT(events))) > 0) {
        for (ssize_t i = 0; i < n; ++i) {
            const ASensorEvent* e = &events[i];
            if (e->type != ASENSOR_TYPE_GYROSCOPE || !s->gyro_on) continue;
            /* Rate times the time since the last reading: how far it turned.
             * The first reading has nothing before it; a long gap (the app
             * was paused) counts as a tenth of a second at most. */
            if (s->gyro_last_ns) {
                float dt = (float)((double)(e->timestamp - s->gyro_last_ns) * 1e-9);
                if (dt > 0.0f) {
                    window_android_add_gyro(&s->window, s->rotation, e->gyro.x, e->gyro.y, dt > 0.1f ? 0.1f : dt);
                }
            }
            s->gyro_last_ns = e->timestamp;
        }
    }
}

/* Hands a file the UI thread opened to the app's controls. */
static void take_opened_file(AndroidState* s) {
    pthread_mutex_lock(&g_opened_lock);
    if (g_opened) window_file_opened(&s->window, g_opened_path);
    bool failed = g_open_failed;
    g_opened = g_open_failed = false;
    if (g_back) window_android_back(&s->window);
    g_back = false;
    pthread_mutex_unlock(&g_opened_lock);
    if (failed && s->app) app_show_message(s->app, "Could not open that file");
}

static bool can_render(const AndroidState* s) { return s->app && s->window.native && s->focused; }

static void handle_command(struct android_app* android, int32_t command) {
    AndroidState* s = android->userData;
    switch (command) {
        case APP_CMD_INIT_WINDOW:
            window_android_set_native(&s->window, android->window);
            s->rotation = display_rotation(android);
            if (!s->app) {
                /* Zeroed, so the error screen can tell what was created if
                 * app_init fails halfway. */
                s->app = calloc(1, sizeof(App));
                if (!s->app) FATAL("Out of memory");
                AppOptions opts = app_default_options();
                opts.stats = true; /* no window title to show them in */
                opts.quality = QUALITY_LOW;
                /* A phone's GPU time varies with the model and the view far
                 * more than a desktop's: hold 30 fps by lowering the
                 * resolution where it must (see adaptive_resolution.h). */
                opts.target_fps = 30.0f;
                opts.quality_hint = "tap the left half to change";
                /* The scenes and models packed into the APK, after the demo
                 * scene. They sit where they are in the repository, so a
                 * scene's relative paths reach the models it names. The
                 * scenes folder also holds each scene's own folder of
                 * models, but listing a folder only gives its files. */
                char* bundled[MAX_BUNDLED_MODELS];
                uint32_t count = file_list_assets("scenes", bundled, MAX_BUNDLED_MODELS);
                count += file_list_assets("assets/models", bundled + count, MAX_BUNDLED_MODELS - count);
                opts.model_paths = (const char* const*)bundled;
                opts.model_count = count;
                opts.start_on_demo = true;
                opts.floor = true;
                opts.model_hint = "hold right: menu, hold left: open a .glb file";
                opts.can_open_files = true;
                opts.has_gyroscope = s->gyroscope != NULL;
                opts.play_hint = "left: walk (push far to run), right: look, flick up: jump";
                app_init(s->app, &s->window, &opts);
                for (uint32_t i = 0; i < count; ++i) free(bundled[i]); /* the app keeps copies */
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
            s->rotation = display_rotation(android); /* turned the other way up, say */
            break;
        case APP_CMD_GAINED_FOCUS: s->focused = true; break;
        case APP_CMD_LOST_FOCUS: s->focused = false; break;
        case APP_CMD_PAUSE: {
            /* Leaving the app (to open the Files app, say) saves its log. */
            char fallback[512];
            snprintf(fallback, sizeof(fallback), "%s/engine-run-log.txt", android->activity->externalDataPath);
            const char* saved = crash_report_save_log(RUN_LOG_PATH, fallback);
            if (saved) LOG_INFO("Log saved to %s", saved);
            break;
        }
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
    /* The app's own storage keeps the pipeline cache (it may not exist yet). */
    const char* data_dir = android->activity->internalDataPath;
    if (data_dir) {
        mkdir(data_dir, 0700);
        snprintf(state.window.cache_dir, sizeof(state.window.cache_dir), "%s", data_dir);
    }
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
    register_natives(android);
    gyro_init(&state, android);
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
            if (ident == LOOPER_ID_USER) gyro_read(&state);
            else if (source) source->process(android, source);
            if (android->destroyRequested) break;
        }
        gyro_enable(&state, can_render(&state) && state.app->gyro_look);
        if (android->destroyRequested || !can_render(&state)) continue;

        take_opened_file(&state);
        if (window_android_take_picker_request(&state.window)) open_file_picker(android);
        if (state.app->wants_file_picker) {
            state.app->wants_file_picker = false;
            open_file_picker(android);
        }
        /* The menu takes the back button while it's open (see the top). */
        if (state.app->menu.open != state.menu_open) {
            state.menu_open = state.app->menu.open;
            state.window.input.menu_open = state.menu_open;
            jvalue open = {.z = state.menu_open ? JNI_TRUE : JNI_FALSE};
            call_activity(android, "setMenuOpen", "(Z)V", &open, NULL);
        }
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

    gyro_enable(&state, false);
    if (state.sensor_queue) ASensorManager_destroyEventQueue(state.sensors, state.sensor_queue);
    if (state.app) {
        app_shutdown(state.app);
        free(state.app);
    }
    LOG_INFO("Stopped");
}
