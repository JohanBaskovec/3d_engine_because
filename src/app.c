#include "app.h"

#include <math.h>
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
        .anim_speed = 1.0f,
    };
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
    renderer->fxaa = !opts->no_fxaa;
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

bool app_frame(App* app, const Controls* controls) {
    Renderer* renderer = &app->renderer;
    Model* model = &app->model;
    double now = window_time();
    float dt = (float)(now - app->last_time);
    if (dt > 0.1f) dt = 0.1f; /* don't teleport after a hitch */
    app->last_time = now;
    float t = (float)(now - app->start_time);

    fly_camera_update(&app->camera, controls, dt);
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

    if (!renderer_begin_frame(renderer, &view, &app->lighting)) return false;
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
        snprintf(app->status, sizeof(app->status), "%.0f fps | %u/%u drawn | %u lights%s | speed %.2f",
                 app->status_frames / (now - app->status_timer), renderer->stats_drawn, renderer->stats_total,
                 renderer->stats_lights, exposure, app->camera.move_speed);
        app->status_changed = true;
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
