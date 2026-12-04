#ifndef ENGINE_APP_H
#define ENGINE_APP_H

#include <stdbool.h>

#include "platform/window.h"
#include "render/model.h"
#include "render/renderer.h"
#include "scene/demo_scene.h"
#include "scene/fly_camera.h"

/*
 * The "game": what is shown and how it moves, shared by every platform. The
 * desktop main (main.c) and Android's (android_main.c) only differ in how
 * they get a window, options and input, and in how they run the loop.
 */

typedef struct AppOptions {
    bool validation;
    const char* model_path; /* NULL = built-in demo scene */
    bool has_camera;        /* camera given */
    float camera[5];        /* x, y, z, yaw (degrees), pitch (degrees) */
    const char* env_path;   /* NULL = procedural sky */
    float exposure;
    bool no_auto_exposure;
    float sun_intensity;    /* < 0 = default (3.5 with the sky, 0 with an HDR) */
    float env_intensity;
    float shadow_distance;  /* < 0 = default (fits the scene) */
    bool show_cascades;
    float ao_radius;        /* < 0 = default (fits the scene) */
    float ao_power;
    bool show_ao;
    float bloom;
    bool no_fxaa;
    bool floor;             /* put a floor under the model */
    int animation;          /* which of the model's animations plays; -1 = rest pose */
    float anim_time;        /* start this many seconds into it */
    float anim_speed;       /* playback speed (0 = frozen) */
    bool night;             /* no sun, dim sky */
    bool has_sun;           /* sun_direction given */
    Vec3 sun_direction;
} AppOptions;

AppOptions app_default_options(void);

typedef struct App {
    AppOptions opts;
    Renderer renderer;
    FlyCamera camera;
    Lighting lighting;

    DemoScene demo;
    Model model;
    bool has_model;
    Model floor;
    bool has_floor;
    Mat4 floor_transform;

    /* Animated models get a pose, updated every frame. */
    ModelPose pose;
    bool posed;
    int32_t animation;
    float anim_time;
    int32_t fade_from;    /* animation being faded out */
    float fade_from_time;
    float fade;           /* 0..1 through a cross-fade; 1 = none */

    double start_time, last_time;
    long frame_count;

    /* "N fps | drawn | lights | exposure | speed", refreshed about once a second. */
    double status_timer;
    long status_frames;
    char status[192];
    bool status_changed; /* set when status is refreshed; the caller clears it */
} App;

/* Creates the renderer on `window`, then the scene the options ask for. */
void app_init(App* app, Window* window, const AppOptions* opts);
/* Steps the camera and animations by the time since the last call, then
 * renders a frame. Returns false if nothing could be drawn (the window is
 * minimised, or has no surface). */
bool app_frame(App* app, const Controls* controls);
void app_shutdown(App* app);

#endif
