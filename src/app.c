#include "app.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "core/log.h"
#include "render/gltf_loader.h"

AppOptions app_default_options(void) {
    return (AppOptions){
#ifdef NDEBUG
        .validation = false,
#else
        .validation = true,
#endif
        .exposure = 1.0f,
        .sun_intensity = -1.0f,
        .env_intensity = 1.0f,
        .shadow_distance = -1.0f,
        .ao_radius = -1.0f,
        .ao_power = 2.0f,
        .bloom = 0.04f,
        .quality = QUALITY_HIGH,
        .quality_hint = "P to change",
        .anim_speed = 1.0f,
    };
}

/* Low suits a phone: a quarter of the pixels, two small shadow cascades, and
 * none of the screen-space extras. High is everything at full resolution. */
static const QualityPreset k_quality_presets[QUALITY_COUNT] = {
    [QUALITY_LOW] = {"low", 0.5f, 2, 1024, false, false, false},
    [QUALITY_MEDIUM] = {"medium", 0.75f, 3, 1024, true, true, true},
    [QUALITY_HIGH] = {"high", 1.0f, SHADOW_CASCADE_COUNT, SHADOW_MAP_SIZE, true, true, true},
};

const QualityPreset* app_quality_preset(Quality quality) {
    return &k_quality_presets[(uint32_t)quality < QUALITY_COUNT ? quality : QUALITY_HIGH];
}

Quality app_quality_from_name(const char* name) {
    for (int i = 0; i < QUALITY_COUNT; ++i) {
        if (strcmp(name, k_quality_presets[i].name) == 0) return (Quality)i;
    }
    return QUALITY_COUNT;
}

/* The preset's settings, except those the options turned off or set. */
static void apply_quality(App* app, Quality quality) {
    Renderer* renderer = &app->renderer;
    const QualityPreset* preset = app_quality_preset(quality);
    app->quality = quality;
    LOG_INFO("Quality: %s", preset->name);
    renderer_set_render_scale(renderer, app->opts.render_scale > 0.0f ? app->opts.render_scale : preset->render_scale);
    renderer_set_shadow_quality(renderer, preset->shadow_cascades, preset->shadow_map_size);
    renderer->fxaa = preset->fxaa && !app->opts.no_fxaa;
}

static float bounds_radius(Vec3 lo, Vec3 hi) {
    float radius = 0.5f * vec3_length(vec3_sub(hi, lo));
    return radius > 0.0f ? radius : 1.0f;
}

/* Places the camera so the whole model is in view, and scales speed and
 * clip planes to its size (models range from millimetres to kilometres). */
static void frame_model(FlyCamera* cam, Vec3 lo, Vec3 hi) {
    Vec3 center = vec3_scale(vec3_add(lo, hi), 0.5f);
    float radius = 0.5f * vec3_length(vec3_sub(hi, lo));
    LOG_INFO("Model bounds: (%.2f, %.2f, %.2f) to (%.2f, %.2f, %.2f)", lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
    if (radius <= 0.0f) radius = 1.0f;
    /* Far enough for the bounding sphere to fit the view vertically. */
    float distance = radius / sinf(cam->fov_y_radians * 0.5f);
    Vec3 eye = vec3_add(center, vec3_scale(vec3_normalize(vec3(0.0f, 0.3f, 1.0f)), distance));
    FlyCamera framed = fly_camera_create(eye, center);
    framed.move_speed = radius * 0.5f;
    framed.near_z = radius * 0.001f;
    framed.far_z = radius * 100.0f;
    *cam = framed;
}

#define CROSS_FADE_SECONDS 0.3f

/* Only the sun casts shadows, so a model's own directional light (the first,
 * if it has several) takes its place, at its rest-pose direction. */
static void take_model_sun(Renderer* r, Model* model, Lighting* lighting, bool procedural_sky) {
    for (uint32_t i = 0; i < model->light_count; ++i) {
        const ModelLight* ml = &model->lights[i];
        if (ml->light.type != LIGHT_DIRECTIONAL) continue;
        /* It shines down its node's -Z, so the sun is towards +Z. */
        Vec3 towards = vec3(MAT4_AT(ml->transform, 0, 2), MAT4_AT(ml->transform, 1, 2), MAT4_AT(ml->transform, 2, 2));
        if (vec3_length(towards) == 0.0f) continue;
        lighting->sun_direction = vec3_normalize(towards);
        lighting->sun_color = ml->light.color;
        lighting->sun_intensity = ml->light.intensity;
        if (procedural_sky) renderer_set_sky_environment(r, lighting->sun_direction);
        LOG_INFO("The model's directional light is the sun: (%.2f, %.2f, %.2f), intensity %.2f",
                 lighting->sun_direction.x, lighting->sun_direction.y, lighting->sun_direction.z,
                 lighting->sun_intensity);
        model->lights[i] = model->lights[--model->light_count]; /* so it isn't drawn twice */
        return;
    }
}

void app_init(App* app, Window* window, const AppOptions* options) {
    memset(app, 0, sizeof(*app));
    app->opts = *options;
    const AppOptions* opts = &app->opts;
    Renderer* renderer = &app->renderer;
    renderer_init(renderer, window, opts->validation);

    app->camera = fly_camera_create(vec3(0.0f, 2.5f, 7.0f), vec3(0.0f, 1.0f, 0.0f));
    if (opts->model_path) {
        app->has_model = gltf_load(renderer, opts->model_path, &app->model);
        if (!app->has_model) LOG_WARN("Falling back to the demo scene");
    }
    if (!app->has_model) demo_scene_create(renderer, &app->demo);

    Model* model = &app->model;
    app->posed = app->has_model && (model->skin_count > 0 || model->animation_count > 0 || model->weight_count > 0);
    app->animation = opts->animation < (int)model->animation_count ? opts->animation : -1;
    app->anim_time = opts->anim_time;
    app->fade_from = -1;
    app->fade = 1.0f;
    Vec3 bounds_min = model->bounds_min, bounds_max = model->bounds_max;
    if (app->posed) {
        model_pose_init(model, &app->pose);
        /* Frame what the animation shows: skeletons often turn the bind pose around. */
        model_pose_update(model, &app->pose, app->animation, app->anim_time);
        bounds_min = app->pose.bounds_min;
        bounds_max = app->pose.bounds_max;
    }
    float radius = bounds_radius(bounds_min, bounds_max);
    if (app->has_model) frame_model(&app->camera, bounds_min, bounds_max);

    /* Optional floor under the model, about ten times its size. */
    app->has_floor = app->has_model && opts->floor;
    app->floor_transform = mat4_identity();
    if (app->has_floor) {
        demo_create_floor(renderer, &app->floor);
        Vec3 center = vec3_scale(vec3_add(bounds_min, bounds_max), 0.5f);
        float s = radius / 4.0f;
        app->floor_transform =
            mat4_mul(mat4_translate(vec3(center.x, bounds_min.y, center.z)), mat4_scale(vec3(s, s, s)));
    }
    if (opts->has_camera) {
        app->camera.position = vec3(opts->camera[0], opts->camera[1], opts->camera[2]);
        app->camera.yaw = vm_radians(opts->camera[3]);
        app->camera.pitch = vm_radians(opts->camera[4]);
    }

    /* The renderer starts with a procedural sky whose sun is at this
     * direction; an HDR panorama replaces it and brings its own sun. */
    Lighting* lighting = &app->lighting;
    *lighting = (Lighting){
        .sun_direction = vec3(0.4f, 1.0f, 0.6f),
        .sun_color = vec3(1.0f, 0.96f, 0.88f),
        .sun_intensity = 3.5f,
        .environment_intensity = opts->env_intensity,
        .exposure = opts->exposure,
        .auto_exposure = !opts->no_auto_exposure,
        /* Shadows reach about as far as the scene is big (the demo floor is 40 m). */
        .shadow_distance = app->has_model ? 3.0f * radius : 30.0f,
        /* Ambient occlusion looks for blockers within about a metre in
         * room-sized scenes (Sponza's radius is about 17 m). */
        .ao_radius = app->has_model ? 0.06f * radius : 1.0f,
        .ao_power = opts->ao_power,
        .bloom_strength = opts->bloom,
    };
    if (opts->shadow_distance >= 0.0f) lighting->shadow_distance = opts->shadow_distance;
    if (opts->ao_radius >= 0.0f) lighting->ao_radius = opts->ao_radius;
    renderer->show_cascades = opts->show_cascades;
    renderer->show_ao = opts->show_ao;
    apply_quality(app, opts->quality);
    if (opts->env_path && !renderer_load_environment(renderer, opts->env_path)) {
        LOG_WARN("Keeping the procedural sky");
    } else if (opts->env_path) {
        /* Its brightest spot is (almost always) the sun: keep the directional
         * light there, but off by default, as the panorama already lights the
         * scene from that direction. */
        lighting->sun_direction = renderer->environment.brightest_direction;
        lighting->sun_intensity = 0.0f;
        LOG_INFO("Brightest direction: (%.2f, %.2f, %.2f)", lighting->sun_direction.x, lighting->sun_direction.y,
                 lighting->sun_direction.z);
    }
    if (app->has_model) take_model_sun(renderer, model, lighting, !opts->env_path);
    if (opts->night) {
        lighting->sun_intensity = 0.0f;
        lighting->environment_intensity = 0.05f * opts->env_intensity;
    }
    if (opts->has_sun) {
        lighting->sun_direction = opts->sun_direction;
        /* The procedural sky's glow follows the sun. */
        if (!opts->env_path) renderer_set_sky_environment(renderer, opts->sun_direction);
    }
    if (opts->sun_intensity >= 0.0f) lighting->sun_intensity = opts->sun_intensity;

    app->start_time = window_time();
    app->last_time = app->start_time;
    app->status_timer = app->start_time;
}

/* snprintf at the end of what `text` holds, keeping it terminated. */
#if defined(__GNUC__)
__attribute__((format(printf, 3, 4)))
#endif
static void append(char* text, size_t size, const char* format, ...) {
    size_t n = strlen(text);
    va_list args;
    va_start(args, format);
    vsnprintf(text + n, size - n, format, args);
    va_end(args);
}

/* The stats overlay: what the window title shows, and more, for screens
 * without one (phones). */
static void update_overlay(App* app, double fps, const float* gpu_ms) {
    Renderer* renderer = &app->renderer;
    char text[OVERLAY_TEXT_MAX] = "";
    append(text, sizeof(text), "%.0f fps (%.1f ms)\n", fps, fps > 0.0 ? 1000.0 / fps : 0.0);
    if (gpu_ms) {
        float total = 0.0f;
        for (int i = 0; i < GPU_TIMER_COUNT; ++i) total += gpu_ms[i];
        append(text, sizeof(text), "GPU %.1f ms", total);
        /* Three parts to a line, to fit a phone held upright. */
        for (int i = 0; i < GPU_TIMER_COUNT; ++i) {
            append(text, sizeof(text), "%s%s %.1f", i % 3 == 0 ? "\n  " : ", ", renderer_gpu_timer_name((GpuTimer)i),
                   gpu_ms[i]);
        }
        append(text, sizeof(text), "\n");
    }
    append(text, sizeof(text), "Quality %s (%s)\n", app_quality_preset(app->quality)->name, app->opts.quality_hint);
    /* As the user sees it: the images of a phone held sideways are stored turned. */
    VkExtent2D size = renderer->render_extent;
    if ((renderer_aspect_ratio(renderer) > 1.0f) != (size.width > size.height)) size = (VkExtent2D){size.height, size.width};
    append(text, sizeof(text), "%ux%u (%.0f%%), shadows %u x %u\n", size.width, size.height,
           100.0f * renderer->render_scale, renderer->shadows.cascades, renderer->shadows.size);
    append(text, sizeof(text), "%u/%u drawn, %u lights", renderer->stats_drawn, renderer->stats_total,
           renderer->stats_lights);
    if (renderer->environment_probe[0]) append(text, sizeof(text), "\n%s", renderer->environment_probe);
    renderer_set_overlay_text(renderer, text);
}

bool app_frame(App* app, const Controls* controls) {
    Renderer* renderer = &app->renderer;
    Model* model = &app->model;
    double now = window_time();
    float dt = (float)(now - app->last_time);
    if (dt > 0.1f) dt = 0.1f; /* don't teleport after a hitch */
    app->last_time = now;
    float t = (float)(now - app->start_time);

    fly_camera_update(&app->camera, controls, dt);
    if (controls->next_quality) apply_quality(app, (Quality)((app->quality + 1) % QUALITY_COUNT));
    if (app->posed && controls->next_animation && model->animation_count > 0) {
        /* Cross-fade from the current animation (which keeps playing
         * meanwhile) into the next one. */
        app->fade_from = app->animation;
        app->fade_from_time = app->anim_time;
        app->fade = 0.0f;
        app->animation = (app->animation + 1) % (int32_t)model->animation_count;
        app->anim_time = 0.0f;
        LOG_INFO("Playing animation %d: '%s'", app->animation, model->animations[app->animation].name);
    }
    if (app->posed) {
        if (app->fade < 1.0f) {
            model_pose_blend(model, &app->pose, app->fade_from, app->fade_from_time, app->animation, app->anim_time,
                             app->fade);
            app->fade_from_time += dt * app->opts.anim_speed;
            app->fade += dt / CROSS_FADE_SECONDS;
        } else {
            model_pose_update(model, &app->pose, app->animation, app->anim_time);
        }
        app->anim_time += dt * app->opts.anim_speed;
    }
    Camera view = fly_camera_to_camera(&app->camera);

    /* Ambient occlusion and bloom are switched off through the lighting. */
    Lighting lighting = app->lighting;
    const QualityPreset* preset = app_quality_preset(app->quality);
    if (!preset->ssao && !renderer->show_ao) lighting.ao_radius = 0.0f;
    if (!preset->bloom) lighting.bloom_strength = 0.0f;
    if (!renderer_begin_frame(renderer, &view, &lighting)) return false;
    if (app->posed) renderer_draw_model_posed(renderer, model, &app->pose, mat4_identity());
    else if (app->has_model) renderer_draw_model(renderer, model, mat4_identity());
    if (app->has_floor) renderer_draw_model(renderer, &app->floor, app->floor_transform);
    else if (!app->has_model) demo_scene_draw(renderer, &app->demo, t);
    renderer_end_frame(renderer);

    ++app->frame_count;
    ++app->status_frames;
    if (now - app->status_timer >= 1.0) {
        char exposure[32] = "";
        if (app->lighting.auto_exposure) {
            snprintf(exposure, sizeof(exposure), " | exposure %+.1f EV", renderer->stats_exposure_stops);
        }
        double fps = app->status_frames / (now - app->status_timer);
        float gpu_ms[GPU_TIMER_COUNT];
        bool has_gpu_times = renderer_take_gpu_times(renderer, gpu_ms);
        float gpu_total = 0.0f;
        for (int i = 0; i < GPU_TIMER_COUNT; ++i) gpu_total += has_gpu_times ? gpu_ms[i] : 0.0f;
        char gpu[32] = "";
        if (has_gpu_times) snprintf(gpu, sizeof(gpu), " | GPU %.1f ms", gpu_total);
        snprintf(app->status, sizeof(app->status), "%.0f fps%s | %u/%u drawn | %u lights%s | speed %.2f", fps, gpu,
                 renderer->stats_drawn, renderer->stats_total, renderer->stats_lights, exposure,
                 app->camera.move_speed);
        app->status_changed = true;
        if (app->opts.stats) update_overlay(app, fps, has_gpu_times ? gpu_ms : NULL);
        app->status_timer = now;
        app->status_frames = 0;
    }
    return true;
}

void app_shutdown(App* app) {
    Renderer* renderer = &app->renderer;
    vkDeviceWaitIdle(renderer->ctx.device);
    if (app->posed) model_pose_free(&app->pose);
    if (app->has_floor) model_destroy(renderer, &app->floor);
    if (app->has_model) model_destroy(renderer, &app->model);
    else demo_scene_destroy(renderer, &app->demo);
    renderer_shutdown(renderer);
    LOG_INFO("Rendered %ld frames", app->frame_count);
}
