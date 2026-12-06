#include "app.h"

#include <float.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/array.h"
#include "core/file.h"
#include "core/log.h"
#include "render/gltf_loader.h"
#include "render/texture_cache.h"
#include "render/texture_compress.h"
#include "scene/scene_edit.h"

AppOptions app_default_options(void) {
    return (AppOptions){
#ifdef NDEBUG
        .validation = false,
#else
        .validation = true,
#endif
        .exposure = 1.0f,
        .npcs = -1,
        .sun_intensity = -1.0f,
        .env_intensity = 1.0f,
        .shadow_distance = -1.0f,
        .ao_radius = -1.0f,
        .ao_power = 2.0f,
        .effect_scale = 1.0f,
        .bloom = 0.04f,
        .quality = QUALITY_HIGH,
        .quality_hint = "P to change",
        .anim_speed = 1.0f,
        .blend = {-1, -1},
        .blend_weight = -1.0f,
        .additive = -1,
        .fog_anisotropy = 0.6f,
        .fog_wind = 1.0f,
        .character_height = 1.2f,
    };
}

/* Low suits a phone: a quarter of the pixels, two small shadow cascades, and
 * none of the screen-space extras, light shadows or OIT's extra targets.
 * High is everything at full resolution. */
static const QualityPreset k_quality_presets[QUALITY_COUNT] = {
    [QUALITY_LOW] = {.name = "low", .render_scale = 0.5f, .shadow_cascades = 2, .shadow_map_size = 1024,
                     .bloom_scale = 4, .fog_scale = FOG_DEFAULT_SCALE, .particles = 0.5f},
    /* Medium's fog marches one texel per 4x4 pixels (high: per 2x2), with
     * half the steps, and lets point and spot lights through everywhere: at
     * each step only the sun's shadow map is read, not one map per light.
     * SSAO takes half the samples (its blur hides the extra noise) and bloom
     * starts at a quarter of the render size: both are full-screen passes
     * whose cost is mostly texture reads. */
    [QUALITY_MEDIUM] = {.name = "medium", .render_scale = 0.75f, .shadow_cascades = 3, .shadow_map_size = 1024,
                        .light_shadow_size = 512, .ssao = true, .ssao_lean = true, .bloom = true, .bloom_scale = 4,
                        .fxaa = true, .oit = true, .fog_steps = FOG_DEFAULT_STEPS / 2, .fog_scale = 4,
                        .probe_batch = PROBE_DEFAULT_BATCH / 4, .particles = 1.0f},
    [QUALITY_HIGH] = {.name = "high", .render_scale = 1.0f, .shadow_cascades = SHADOW_CASCADE_COUNT,
                      .shadow_map_size = SHADOW_MAP_SIZE, .light_shadow_size = LOCAL_SHADOW_SIZE, .ssao = true,
                      .bloom = true, .bloom_scale = 2, .fxaa = true, .oit = true, .fog_steps = FOG_DEFAULT_STEPS,
                      .fog_scale = FOG_DEFAULT_SCALE, .fog_light_shadows = true, .probe_batch = PROBE_DEFAULT_BATCH,
                      .particles = 1.0f},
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
    float scale = app->opts.render_scale > 0.0f ? app->opts.render_scale : preset->render_scale;
    renderer_set_render_scale(renderer, scale);
    /* Adaptive resolution starts over from the preset's scale, its ceiling. */
    adaptive_resolution_reset(&app->adaptive, app->opts.target_fps > 0.0f ? 1000.0f / app->opts.target_fps : 0.0f,
                              renderer->render_scale);
    renderer_set_shadow_quality(renderer, preset->shadow_cascades, preset->shadow_map_size);
    renderer_set_light_shadow_size(renderer, app->opts.no_light_shadows ? 0 : preset->light_shadow_size);
    renderer->fxaa = preset->fxaa && !app->opts.no_fxaa;
    renderer->ssao_lean = preset->ssao_lean;
    renderer_set_bloom_scale(renderer, preset->bloom_scale);
    renderer->use_oit = preset->oit && !app->opts.no_oit;
    renderer->fog_steps = preset->fog_steps;
    renderer_set_fog_scale(renderer, preset->fog_scale);
    renderer->fog_light_shadows = preset->fog_light_shadows;
    renderer->probes.batch = app->probes ? preset->probe_batch : 0;
    renderer->particle_density = preset->particles;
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
#define BLEND_SWEEP_SECONDS 10.0f

/* Only the sun casts shadows, so a model's own directional light (the first,
 * if it has several) takes its place, at its rest-pose direction. */
static void take_model_sun(Model* model, Lighting* lighting) {
    for (uint32_t i = 0; i < model->light_count; ++i) {
        const ModelLight* ml = &model->lights[i];
        if (ml->light.type != LIGHT_DIRECTIONAL) continue;
        /* It shines down its node's -Z, so the sun is towards +Z. */
        Vec3 towards = vec3(MAT4_AT(ml->transform, 0, 2), MAT4_AT(ml->transform, 1, 2), MAT4_AT(ml->transform, 2, 2));
        if (vec3_length(towards) == 0.0f) continue;
        lighting->sun_direction = vec3_normalize(towards);
        lighting->sun_color = ml->light.color;
        lighting->sun_intensity = ml->light.intensity;
        LOG_INFO("The model's directional light is the sun: (%.2f, %.2f, %.2f), intensity %.2f",
                 lighting->sun_direction.x, lighting->sun_direction.y, lighting->sun_direction.z,
                 lighting->sun_intensity);
        model->lights[i] = model->lights[--model->light_count]; /* so it isn't drawn twice */
        return;
    }
}

void app_show_message(App* app, const char* format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(app->message, sizeof(app->message), format, args);
    va_end(args);
    app->message_until = window_time() + 8.0;
    LOG_INFO("%s", app->message);
}

/* "models/Fox.glb" -> "Fox.glb" */
/* A scene file (see entity.h) rather than a model: by its extension. */
static bool is_scene_file(const char* path) {
    size_t n = strlen(path);
    return n >= 6 && strcmp(path + n - 6, ".scene") == 0;
}

static const char* file_name(const char* path) {
    const char* slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static void add_path(App* app, const char* path) {
    if (app->path_count == app->path_capacity) {
        uint32_t capacity = app->path_capacity ? 2 * app->path_capacity : 8;
        char** grown = realloc(app->paths, capacity * sizeof(char*));
        if (!grown) FATAL("Out of memory");
        app->paths = grown;
        app->path_capacity = capacity;
    }
    size_t size = strlen(path) + 1;
    char* copy = malloc(size);
    if (!copy) FATAL("Out of memory");
    memcpy(copy, path, size);
    app->paths[app->path_count++] = copy;
}

static bool is_blend(const App* app, int32_t motion) {
    return app->blend_a >= 0 && motion == (int32_t)app->model.animation_count;
}

/* Play mode comes after the blend (a model with walk and run has both). */
static bool is_play(const App* app, int32_t motion) {
    return app->has_gaits && motion == (int32_t)app->model.animation_count + 1;
}

/* The MIX layers of a motion, mixed in at `fade` over what's below them
 * (1: replacing it). */
static uint32_t motion_layers(const App* app, int32_t motion, float time, float fade, AnimationLayer* out) {
    if (is_play(app, motion)) {
        /* Idle, walk and run, shared out by the character's speed, and the
         * clips of its actions. */
        int32_t animations[CHARACTER_MAX_SHARES];
        float times[CHARACTER_MAX_SHARES], shares[CHARACTER_MAX_SHARES], weights[CHARACTER_MAX_SHARES];
        uint32_t count = character_shares(&app->character, &app->gaits, &app->model, animations, times, shares);
        for (uint32_t i = 0; i < count; ++i) shares[i] *= fade;
        animation_mix_weights(shares, count, weights);
        uint32_t n = 0;
        for (uint32_t i = 0; i < count; ++i) {
            /* Without an idle animation, the pose below (the rest pose) stands in. */
            if (animations[i] < 0 || weights[i] <= 0.0f) continue;
            out[n++] = (AnimationLayer){.animation = animations[i], .time = times[i], .weight = weights[i]};
        }
        return n;
    }
    if (!is_blend(app, motion)) {
        out[0] = (AnimationLayer){.animation = motion, .time = time, .weight = fade};
        return 1;
    }
    const Model* model = &app->model;
    float weight_a, weight_b;
    animation_blend_layer_weights(fade, app->blend_weight, &weight_a, &weight_b);
    out[0] = (AnimationLayer){
        .animation = app->blend_a, .time = time * model->animations[app->blend_a].duration, .weight = weight_a};
    out[1] = (AnimationLayer){
        .animation = app->blend_b, .time = time * model->animations[app->blend_b].duration, .weight = weight_b};
    return 2;
}

/* Moves a motion's time on by dt (seconds at normal speed). */
static void motion_advance(const App* app, int32_t motion, float dt, float* time) {
    if (is_play(app, motion)) return; /* the character keeps its own time (play_update) */
    if (!is_blend(app, motion)) {
        *time += dt;
        return;
    }
    float time_a, time_b;
    animation_sync_advance(&app->model, app->blend_a, app->blend_b, app->blend_weight, dt, time, &time_a, &time_b);
}

static const char* motion_name(const App* app, int32_t motion) {
    if (is_play(app, motion)) return "play";
    if (motion < 0 || motion > (int32_t)app->model.animation_count) return "rest pose";
    return is_blend(app, motion) ? "blend" : app->model.animations[motion].name;
}

/* --clips: "start=NAME,land=NAME,...", the clips of the character's
 * actions, by (part of) their animation's name; "turn" sets both turns. */
static void set_action_clips(App* app, const char* list) {
    const char* p = list;
    while (*p) {
        const char* end = strchr(p, ',');
        size_t length = end ? (size_t)(end - p) : strlen(p);
        char item[160];
        if (length >= sizeof(item)) length = sizeof(item) - 1;
        memcpy(item, p, length);
        item[length] = '\0';
        p += length + (end ? 1 : 0);
        char* name = strchr(item, '=');
        if (!name) {
            app_show_message(app, "--clips: '%s' should be ACTION=ANIMATION", item);
            continue;
        }
        *name++ = '\0';
        int32_t animation = model_find_animation(&app->model, name);
        if (animation < 0) {
            app_show_message(app, "--clips: no animation named like '%s'", name);
            continue;
        }
        bool found = false;
        for (uint32_t a = 1; a < CHARACTER_ACTION_COUNT; ++a) {
            const char* action = character_action_name(a);
            bool turn = strcmp(item, "turn") == 0 && strncmp(action, "turn", 4) == 0;
            if (turn || strcmp(item, action) == 0 || (strncmp(action, "turn ", 5) == 0 && strncmp(item, "turn_", 5) == 0 &&
                                                      strcmp(item + 5, action + 5) == 0)) {
                app->gaits.actions[a] = animation;
                found = true;
            }
        }
        if (!found) app_show_message(app, "--clips: no action '%s' (start, stop, turn, jump, fall, land)", item);
    }
}

/* The blend of two cycles (walk and run, say) and the additive layer, for
 * the model just loaded. The blend is one more motion that N cycles to,
 * after the model's own animations. */
static void setup_blending(App* app, bool first) {
    const AppOptions* opts = &app->opts;
    const Model* model = &app->model;
    int32_t count = (int32_t)model->animation_count;
    bool given = first && opts->blend[0] >= 0 && opts->blend[1] >= 0;
    app->blend_a = given ? opts->blend[0] : model_find_animation(model, "walk");
    app->blend_b = given ? opts->blend[1] : model_find_animation(model, "run");
    if (app->blend_a < 0 || app->blend_a >= count || app->blend_b < 0 || app->blend_b >= count ||
        app->blend_a == app->blend_b) {
        if (given) app_show_message(app, "--blend: this model has no animations %d and %d", opts->blend[0], opts->blend[1]);
        app->blend_a = app->blend_b = -1;
    }
    app->blend_clock = 0.0f;
    app->blend_weight = opts->blend_weight >= 0.0f ? fminf(opts->blend_weight, 1.0f) : 0.0f;
    if (given && app->blend_a >= 0) {
        app->animation = count;
        app->anim_time = 0.0f;
        motion_advance(app, app->animation, opts->anim_time, &app->anim_time);
    }

    /* Play mode needs walk and run cycles, and how fast each moves. */
    app->character = (Character){.ground_body = -1, .clips = {{.animation = -1}, {.animation = -1}}};
    app->has_gaits = app->posed && character_find_gaits(model, &app->gaits);
    if (app->has_gaits) {
        CharacterGaits* g = &app->gaits;
        if (opts->clips) set_action_clips(app, opts->clips);
        LOG_INFO("Gaits: '%s' at %.3g units/s, '%s' at %.3g units/s, idle '%s'%s", model->animations[g->walk].name,
                 g->walk_speed, model->animations[g->run].name, g->run_speed,
                 g->idle >= 0 ? model->animations[g->idle].name : "(rest pose)",
                 g->root_node >= 0 ? ", root motion" : ", in place");
        for (uint32_t a = 1; a < CHARACTER_ACTION_COUNT; ++a) {
            if (g->actions[a] >= 0) {
                LOG_INFO("Action '%s': '%s'", character_action_name(a), model->animations[g->actions[a]].name);
            }
        }
    }
    bool scene_play = app->has_scene && app->scene_world.desc.play;
    if ((first && opts->play) || scene_play) {
        if (app->has_gaits) app->animation = count + 1;
        else app_show_message(app, "%s: this model has no walk and run cycles", scene_play ? "play" : "--play");
    }

    app->additive = first && opts->additive < count ? opts->additive : -1;
    app->additive_time = first ? opts->anim_time : 0.0f;
    app->additive_mask = NULL;
    if (app->additive >= 0 && opts->additive_node) {
        int32_t node = model_find_node(model, opts->additive_node);
        if (node < 0) {
            app_show_message(app, "--additive-node: no node named '%s'", opts->additive_node);
        } else {
            app->additive_mask = malloc(sizeof(float) * model->node_count);
            if (!app->additive_mask) FATAL("Out of memory");
            model_node_mask(model, (uint32_t)node, app->additive_mask);
        }
    }
}

/* In a level: the camera moved in front of whatever is between it and
 * `target` (what it looks at), so walls don't hide the character. A ray
 * from the target back to the camera stops a little short of what it meets. */
static void keep_camera_in_view(App* app, Vec3 target) {
    FlyCamera* cam = &app->camera;
    Vec3 back = vec3_sub(cam->position, target);
    float distance = vec3_length(back);
    if (!app->has_level || distance <= 0.0f) return;
    back = vec3_scale(back, 1.0f / distance);
    float t;
    Vec3 normal;
    float margin = 0.1f * app->model_size;
    if (collision_world_raycast(&app->world, target, back, distance + margin, &t, &normal, NULL)) {
        cam->position = vec3_add(target, vec3_scale(back, fmaxf(0.0f, t - margin)));
    }
}

/* Where the model is drawn in play mode: the character's transform, lifted
 * so that in a level the model's feet are where the character stands. */
static Mat4 character_model_transform(const App* app) {
    Mat4 m = character_transform(&app->character);
    if (app->has_level) m = mat4_mul(m, mat4_translate(vec3(0.0f, app->feet_offset, 0.0f)));
    return m;
}

/* A loaded model in the level: scaled to the character height, standing at
 * the spawn point, with a body (for collisions) to fit. Model units become
 * level units: the gaits' speeds, and the sizes the follow camera uses. */
static void place_in_level(App* app, Vec3 bounds_min, Vec3 bounds_max) {
    float scale = app->character_height / app->model_height;
    app->feet_offset = -bounds_min.y;
    app->character.position = app->spawn;
    app->character.heading = app->spawn_heading;
    app->character.on_ground = true; /* the spawn point is on the floor */
    app->character.ground_body = -1;
    app->character.scale = scale;
    app->gaits.walk_speed *= scale;
    app->gaits.run_speed *= scale;
    float width = scale * fmaxf(bounds_max.x - bounds_min.x, bounds_max.z - bounds_min.z);
    app->body_length = scale * (bounds_max.z - bounds_min.z); /* models face +Z */
    app->model_height *= scale;
    app->model_ground = 0.0f; /* the feet are at the character's position */
    app->model_size *= scale;
    float h = app->model_height;
    /* A capsule about as wide as the model, with steps up to a third of its
     * height. */
    app->shape = (CharacterShape){
        .radius = fmaxf(0.15f * h, fminf(0.4f * h, 0.3f * width)),
        .height = h,
        .step_height = 0.35f * h,
        .max_slope = cosf(vm_radians(45.0f)),
        .gravity = 9.8f, /* level units taken as metres */
    };
    if (app->body_length > 1.2f * h) {
        /* A four-legged model is longer than it is tall: a row of capsules
         * from its nose to its tail (where its bounds reach ahead of and
         * behind its origin), as wide as its body is, instead of one fat
         * capsule whose middle stops it while its head goes into walls. */
        app->shape.radius = fmaxf(0.15f * h, fminf(0.4f * h, 0.5f * scale * (bounds_max.x - bounds_min.x)));
        app->shape.front = scale * fmaxf(0.0f, bounds_max.z);
        app->shape.back = scale * fmaxf(0.0f, -bounds_min.z);
    }
    app->model_transform = character_model_transform(app);
    LOG_INFO("In the level: scaled %.3g times to %.3g high, at (%.2f, %.2f, %.2f), radius %.3g, front %.3g, back %.3g",
             scale, h, app->spawn.x, app->spawn.y, app->spawn.z, app->shape.radius, app->shape.front,
             app->shape.back);
}

/* ---- NPCs ---- */

static void free_npcs(App* app) {
    for (uint32_t i = 0; i < app->npc_count; ++i) model_pose_free(&app->npc_poses[i]);
    free(app->npcs);
    free(app->npc_poses);
    app->npcs = NULL;
    app->npc_poses = NULL;
    app->npc_count = 0;
    if (app->has_nav) nav_grid_free(&app->nav);
    app->has_nav = false;
}

/* In a level, with a character that walks: the navigation grid from the
 * level's static surfaces, for a body the character's size, then `count`
 * copies of the character on random floors of the island the player
 * starts on, a little apart. */
static void spawn_npcs(App* app, uint32_t count) {
    double start = window_time();
    /* Columns one and a half times the body's radius: fine enough that a
     * passage a little wider than the body stays open (the floors are
     * already a radius from the walls), coarse enough to build in a moment
     * (the work grows with the square of how fine). */
    if (!nav_grid_build(&app->nav, &app->collision, &app->shape, 1.5f * app->shape.radius)) {
        LOG_WARN("Navigation: nowhere to walk in the level, no NPCs");
        return;
    }
    app->has_nav = true;
    LOG_INFO("Navigation: %u floors in %ux%u columns of %.3g, %u islands, built in %.2f s", app->nav.node_count,
             app->nav.nx, app->nav.nz, app->nav.cell, app->nav.component_count, window_time() - start);
    int32_t home = nav_nearest_node(&app->nav, app->character.position, app->shape.step_height, 8);
    if (home < 0) {
        LOG_WARN("Navigation: the character doesn't start on a floor the grid has, no NPCs");
        return;
    }
    app->npcs = calloc(count, sizeof(Npc));
    app->npc_poses = calloc(count, sizeof(ModelPose));
    if (!app->npcs || !app->npc_poses) FATAL("Out of memory");
    uint32_t rng = 20240611u;
    float apart = 4.0f * app->shape.radius + app->body_length;
    for (uint32_t i = 0; i < count; ++i) {
        /* A free spot: away from the player and from those placed already. */
        int32_t node = -1;
        for (int tries = 0; tries < 64 && node < 0; ++tries) {
            int32_t n = nav_random_node(&app->nav, app->nav.component[home], &rng);
            if (n < 0) break;
            Vec3 p = app->nav.positions[n];
            bool free_spot = vec3_length(vec3_sub(p, app->character.position)) > 2.0f * apart;
            for (uint32_t j = 0; j < i && free_spot; ++j) {
                free_spot = vec3_length(vec3_sub(p, app->npcs[j].character.position)) > apart;
            }
            if (free_spot) node = n;
        }
        if (node < 0) break; /* no room for more */
        float heading = 2.0f * VM_PI * (float)(nav_random(&rng) % 360) / 360.0f;
        npc_init(&app->npcs[i], &app->nav, node, heading, app->character.scale, 2654435761u * (i + 1));
        model_pose_init(&app->model, &app->npc_poses[i]);
        ++app->npc_count;
    }
    LOG_INFO("NPCs: %u wandering", app->npc_count);
}

/* A frame of the NPCs: each follows its path, steered round the others
 * and the player, then walks as the player's character does, and is
 * posed the same way. */
static void update_npcs(App* app, float dt) {
    uint32_t n = app->npc_count;
    if (n == 0 || dt <= 0.0f) return;
    /* Everyone's position and velocity: the NPCs, then the player. */
    Vec3 positions[65], velocities[65];
    for (uint32_t i = 0; i <= n; ++i) {
        const Character* c = i < n ? &app->npcs[i].character : &app->character;
        positions[i] = c->position;
        velocities[i] = vec3_scale(vec3(sinf(c->heading), 0.0f, cosf(c->heading)), c->speed);
    }
    NpcWorld w = {&app->nav, app->shape.radius, app->shape.height, app->shape.step_height};
    CharacterBounds bounds = {.world = &app->world, .shape = app->shape};
    for (uint32_t i = 0; i < n; ++i) {
        Npc* npc = &app->npcs[i];
        float speed;
        Vec2 dir = npc_follow(npc, &w, dt, &speed);
        /* The others: everyone but this one. */
        Vec3 others[64], other_velocities[64];
        uint32_t count = 0;
        for (uint32_t j = 0; j <= n; ++j) {
            if (j == i) continue;
            others[count] = positions[j];
            other_velocities[count++] = velocities[j];
        }
        /* A long body (a fox) needs more room than its radius: half its
         * length, as it turns. */
        float radius = fmaxf(app->shape.radius, 0.5f * app->body_length);
        Vec2 stick = npc_avoid(positions[i], velocities[i], (Vec2){dir.x * speed, dir.y * speed}, others,
                               other_velocities, count, radius, app->shape.height);
        /* The stick as play mode reads it, from a camera looking down -Z:
         * x to the right (+X), y forward (-Z). */
        Vec2 input = {stick.x, -stick.y};
        character_update(&npc->character, &app->gaits, &app->model, input, app->gaits.walk_speed * npc->pace, 0.0f,
                         dt, &bounds);
    }
    /* Their poses: idle, walk and run shared by speed, as the player's. */
    for (uint32_t i = 0; i < n; ++i) {
        int32_t animations[CHARACTER_MAX_SHARES];
        float times[CHARACTER_MAX_SHARES], shares[CHARACTER_MAX_SHARES], weights[CHARACTER_MAX_SHARES];
        uint32_t count = character_shares(&app->npcs[i].character, &app->gaits, &app->model, animations, times, shares);
        animation_mix_weights(shares, count, weights);
        AnimationLayer layers[CHARACTER_MAX_SHARES];
        uint32_t used = 0;
        for (uint32_t k = 0; k < count; ++k) {
            if (animations[k] < 0 || weights[k] <= 0.0f) continue;
            layers[used++] = (AnimationLayer){.animation = animations[k], .time = times[k], .weight = weights[k]};
        }
        ModelPose* pose = &app->npc_poses[i];
        pose->pin_node = app->gaits.root_node;
        pose->pin_x = app->pin_x;
        pose->pin_z = app->pin_z;
        model_pose_layers(&app->model, pose, layers, used);
    }
}

static void draw_npcs(App* app) {
    for (uint32_t i = 0; i < app->npc_count; ++i) {
        Mat4 m = character_transform(&app->npcs[i].character);
        m = mat4_mul(m, mat4_translate(vec3(0.0f, app->feet_offset, 0.0f)));
        renderer_draw_model_posed(&app->renderer, &app->model, &app->npc_poses[i], m);
    }
}

static void free_level_bodies(App* app) {
    for (uint32_t i = 0; i < app->body_count; ++i) collision_body_free(&app->bodies[i]);
    free(app->bodies);
    app->bodies = NULL;
    app->body_count = 0;
    app->world = (CollisionWorld){0};
    if (app->level_animated) model_pose_free(&app->level_pose);
    free(app->level_layers);
    free(app->level_masks);
    app->level_layers = NULL;
    app->level_masks = NULL;
    app->level_animated = false;
}

/* Only once the GPU is done with it. */
static void unload_level(App* app) {
    if (!app->has_level) return;
    free_level_bodies(app);
    model_destroy(&app->renderer, &app->level);
    collision_mesh_free(&app->collision);
    app->has_level = false;
    app->level_from_scene = false;
    app->level_time = 0.0f;
}

/* The level is drawn with a loaded model standing in it, or with the scene
 * file that brought it. */
static bool level_shown(const App* app) { return app->has_level && (app->has_model || app->level_from_scene); }

/* The level's animations, at level_time: all of them at once (a file with
 * a platform and a lift often has an animation for each), and the moving
 * bodies follow their nodes. A MIX layer at full weight replaces the whole
 * pose, so each is masked to the nodes it moves: they stack instead. */
static void animate_level(App* app, float dt) {
    if (!app->level_animated) return;
    Model* level = &app->level;
    app->level_time += dt;
    for (uint32_t i = 0; i < level->animation_count; ++i) app->level_layers[i].time = app->level_time;
    model_pose_layers(level, &app->level_pose, app->level_layers, level->animation_count);
    for (uint32_t i = 0; i < app->body_count; ++i) {
        collision_body_move(&app->bodies[i], app->level_pose.node_world[app->bodies[i].node]);
    }
}

/* A level (--level, or a scene file's): a model with a collision mesh made from
 * its static, solid surfaces (not what's blended, transmissive or cut out
 * by alpha, like leaves; not what's skinned). Models are placed on its
 * floor at the spawn point. */
static void load_level(App* app, const char* path) {
    Model* level = &app->level;
    if (!gltf_load_with_geometry(&app->renderer, path, level)) {
        app_show_message(app, "Could not load the level %s", file_name(path));
        memset(level, 0, sizeof(*level));
        return;
    }
    /* The nodes its animations move, and everything under them: their
     * draws become moving bodies, the rest the static mesh. */
    bool* moving = calloc(level->node_count ? level->node_count : 1, sizeof(bool));
    if (!moving) FATAL("Out of memory");
    for (uint32_t a = 0; a < level->animation_count; ++a) {
        for (uint32_t c = 0; c < level->animations[a].channel_count; ++c) {
            uint32_t node = level->animations[a].channels[c].node;
            if (node < level->node_count) moving[node] = true;
        }
    }
    for (uint32_t n = 0; n < level->node_count; ++n) {
        for (int32_t up = level->nodes[n].parent; up >= 0 && !moving[n]; up = level->nodes[up].parent) {
            if (moving[up]) moving[n] = true;
        }
    }
    app->level_animated = level->animation_count > 0;
    if (app->level_animated) {
        uint32_t nodes = level->node_count, count = level->animation_count;
        app->level_layers = calloc(count, sizeof(AnimationLayer));
        app->level_masks = calloc((size_t)nodes * count, sizeof(float));
        if (!app->level_layers || !app->level_masks) FATAL("Out of memory");
        for (uint32_t a = 0; a < count; ++a) {
            float* mask = app->level_masks + (size_t)a * nodes;
            for (uint32_t c = 0; c < level->animations[a].channel_count; ++c) {
                uint32_t node = level->animations[a].channels[c].node;
                if (node < nodes) mask[node] = 1.0f;
            }
            app->level_layers[a] = (AnimationLayer){.animation = (int32_t)a, .weight = 1.0f, .node_mask = mask};
        }
        model_pose_init(level, &app->level_pose);
        app->body_count = 0;
        animate_level(app, 0.0f); /* the first frame, where the bodies start */
    }

    /* World-space triangles: every static draw's primitive through its
     * transform. Moving ones keep theirs in their node's space. */
    uint32_t vertex_total = 0, index_total = 0;
    app->body_count = 0;
    for (uint32_t i = 0; i < level->draw_count; ++i) {
        const ModelDraw* d = &level->draws[i];
        const Primitive* p = &level->primitives[d->primitive];
        const Material* material = &level->materials[p->material];
        if (d->skin >= 0 || !material_is_solid(material) || material->alpha_mode == ALPHA_MODE_MASK) continue;
        if (d->node < level->node_count && moving[d->node]) {
            ++app->body_count;
            continue;
        }
        vertex_total += p->vertex_count;
        index_total += p->index_count;
    }
    Vec3* positions = malloc(sizeof(Vec3) * (vertex_total ? vertex_total : 1));
    uint32_t* indices = malloc(sizeof(uint32_t) * (index_total ? index_total : 1));
    if (!positions || !indices) FATAL("Out of memory");
    uint32_t vertex_count = 0, index_count = 0;
    app->bodies = app->body_count ? calloc(app->body_count, sizeof(CollisionBody)) : NULL;
    if (app->body_count && !app->bodies) FATAL("Out of memory");
    uint32_t body_count = 0;
    for (uint32_t i = 0; i < level->draw_count; ++i) {
        const ModelDraw* d = &level->draws[i];
        const Primitive* p = &level->primitives[d->primitive];
        const Material* material = &level->materials[p->material];
        if (d->skin >= 0 || !material_is_solid(material) || material->alpha_mode == ALPHA_MODE_MASK) continue;
        if (d->node < level->node_count && moving[d->node]) {
            /* A body: the primitive's own vertices, placed by its node. */
            CollisionBody* b = &app->bodies[body_count];
            if (collision_body_init(b, level->cpu_positions + p->vertex_offset, p->vertex_count,
                                    level->cpu_indices + p->first_index, p->index_count,
                                    app->level_pose.node_world[d->node])) {
                b->node = d->node;
                ++body_count;
            }
            continue;
        }
        /* Indices count from the primitive's first vertex (vertex_offset). */
        for (uint32_t v = 0; v < p->vertex_count; ++v) {
            Vec3 local = level->cpu_positions[(uint32_t)p->vertex_offset + v];
            Vec4 world = mat4_mul_vec4(d->transform, vec4_from_vec3(local, 1.0f));
            positions[vertex_count + v] = vec3(world.x, world.y, world.z);
        }
        for (uint32_t k = 0; k < p->index_count; ++k) {
            indices[index_count + k] = vertex_count + level->cpu_indices[p->first_index + k];
        }
        vertex_count += p->vertex_count;
        index_count += p->index_count;
    }
    bool built = collision_mesh_build(&app->collision, positions, indices, index_count);
    free(positions);
    free(indices);
    free(moving);
    app->body_count = body_count;
    app->world = (CollisionWorld){.level = &app->collision, .bodies = app->bodies, .body_count = body_count};
    if (body_count) LOG_INFO("Level: %u moving bodies, carried by its %u animations", body_count, level->animation_count);
    /* The GPU has its own copy: the CPU's is no longer needed. */
    free(level->cpu_positions);
    free(level->cpu_indices);
    level->cpu_positions = NULL;
    level->cpu_indices = NULL;
    if (!built) {
        app_show_message(app, "The level %s has no solid surfaces to stand on", file_name(path));
        free_level_bodies(app);
        model_destroy(&app->renderer, level);
        return;
    }
    app->has_level = true;

    /* Where models stand: the spawn point given, else the floor found by a
     * ray down through the middle of the level. */
    CollisionMesh* m = &app->collision;
    Vec3 center = vec3_scale(vec3_add(m->bounds_min, m->bounds_max), 0.5f);
    Vec3 above = app->has_spawn_point ? vec3_add(app->spawn_point, vec3(0.0f, 0.5f * app->character_height, 0.0f))
                                     : vec3(center.x, m->bounds_max.y + 1.0f, center.z);
    float t;
    Vec3 normal;
    float reach = above.y - m->bounds_min.y + 1.0f;
    if (collision_world_raycast(&app->world, above, vec3(0.0f, -1.0f, 0.0f), reach, &t, &normal, NULL)) {
        app->spawn = vec3(above.x, above.y - t, above.z);
    } else {
        app->spawn = app->has_spawn_point ? app->spawn_point : vec3(center.x, m->bounds_min.y, center.z);
    }
}

/* ---- Effects (--effect): particle emitters from a text file ---- */

/* The effect's particle systems, placed at app->effect_origin. */
static void create_effect_systems(App* app) {
    effect_instance_create(&app->renderer, &app->effect, app->opts.effect_path, app->effect_origin, app->effect_scale,
                           &app->effect_instance);
    app->effect_placed = true;
}

/* Only once the GPU is done with them. */
static void destroy_effect_systems(App* app) {
    if (app->effect_placed) effect_instance_destroy(&app->renderer, &app->effect_instance);
    app->effect_placed = false;
}

/* Hot reload: once a second, looks whether the file changed, and if it reads
 * well, swaps the systems for new ones. A file with a mistake keeps the old
 * effect on screen and logs the line to fix. */
static void reload_effect(App* app, double now) {
    if (!app->opts.effect_path || now - app->effect_check < 1.0) return;
    app->effect_check = now;
    int64_t mtime = file_modified_time(app->opts.effect_path);
    if (mtime == app->effect_mtime) return;
    app->effect_mtime = mtime;
    Effect effect;
    if (!effect_read_file(app->opts.effect_path, &effect)) return;
    vkDeviceWaitIdle(app->renderer.ctx.device); /* frames in flight may still draw the old systems */
    destroy_effect_systems(app);
    app->effect = effect;
    app->has_effect = true;
    create_effect_systems(app);
    LOG_INFO("Effect reloaded: %u emitters", app->effect.count);
}

/* Model number `index` (0 = the demo scene), with its camera, animation and
 * lighting. `first` is the model shown at startup, which the options can
 * place the camera for and start the animation of. */
static void scene_load(App* app, uint32_t index, bool first) {
    const AppOptions* opts = &app->opts;
    Renderer* renderer = &app->renderer;
    Model* model = &app->model;

    app->current = 0;
    app->has_model = false;
    app->has_scene = false;
    /* The level and character asked for on the command line, unless the
     * scene file asks for its own. */
    app->has_spawn_point = opts->has_spawn;
    app->spawn_point = opts->spawn;
    app->spawn_heading = opts->spawn_heading;
    app->character_height = opts->character_height;
    const char* level_path = opts->level_path;
    char scene_level[WORLD_PATH_MAX];
    if (index > 0 && index <= app->path_count) {
        const char* path = app->paths[index - 1];
        if (is_scene_file(path)) {
            app->has_scene = world_load(renderer, path, &app->scene_world);
            const SceneDesc* d = &app->scene_world.desc;
            if (app->has_scene && d->level[0]) {
                scene_resolve_path(path, d->level, scene_level, sizeof(scene_level));
                level_path = scene_level;
            }
            if (app->has_scene && d->character[0]) {
                /* Play mode in the scene: the character is the loaded model,
                 * and the scene's entities are drawn around it. */
                char character[WORLD_PATH_MAX];
                scene_resolve_path(path, d->character, character, sizeof(character));
                app->has_model = gltf_load(renderer, character, model);
                if (!app->has_model) app_show_message(app, "Could not load the character %s", file_name(character));
                if (d->has_spawn) {
                    app->has_spawn_point = true;
                    app->spawn_point = d->spawn;
                    app->spawn_heading = vm_radians(d->spawn_heading);
                }
                if (d->character_height > 0.0f) app->character_height = d->character_height;
            }
        } else {
            app->has_model = gltf_load(renderer, path, model);
        }
        if (app->has_model || app->has_scene) app->current = index;
        else app_show_message(app, "Could not load %s: showing the demo scene", file_name(path));
    }
    /* The command line's level stays loaded from one model to the next; a
     * scene file's comes and goes with it (scene_unload). */
    if (level_path == scene_level && app->has_level) unload_level(app); /* the command line's: back after */
    if (level_path && !app->has_level) {
        load_level(app, level_path);
        app->level_from_scene = app->has_level && level_path == scene_level;
    }
    /* What the rest is fitted to: a model or a scene file's entities. */
    bool loaded = app->has_model || app->has_scene;
    if (!app->has_model) memset(model, 0, sizeof(*model));
    if (!loaded) demo_scene_create(renderer, &app->demo);

    app->posed = app->has_model && (model->skin_count > 0 || model->animation_count > 0 || model->weight_count > 0);
    int animation = first ? opts->animation : 0;
    app->animation = animation < (int)model->animation_count ? animation : -1;
    app->anim_time = first ? opts->anim_time : 0.0f;
    app->fade_from = -1;
    app->fade = 1.0f;
    setup_blending(app, first);
    Vec3 bounds_min = model->bounds_min, bounds_max = model->bounds_max;
    if (app->posed) {
        model_pose_init(model, &app->pose);
        /* Frame what the animation shows: skeletons often turn the bind pose around. */
        model_pose_update(model, &app->pose, app->animation, app->anim_time);
        bounds_min = app->pose.bounds_min;
        bounds_max = app->pose.bounds_max;
    }
    if (app->has_scene && !app->has_model) {
        bounds_min = app->scene_world.bounds_min;
        bounds_max = app->scene_world.bounds_max;
    }
    app->model_transform = mat4_identity();
    app->model_height = fmaxf(bounds_max.y - bounds_min.y, 1e-3f);
    app->model_ground = bounds_min.y;
    app->model_size = fmaxf(app->model_height, fmaxf(bounds_max.x - bounds_min.x, bounds_max.z - bounds_min.z));
    bool in_level = app->has_level && app->has_model;
    if (in_level) place_in_level(app, bounds_min, bounds_max);
    if (app->has_gaits && app->gaits.root_node >= 0) {
        /* Root motion: the root stays where it is in the walk's first frame,
         * and the character's own movement replaces the cycle's. */
        ModelPose first_frame;
        model_pose_init(model, &first_frame);
        model_pose_update(model, &first_frame, app->gaits.walk, 0.0f);
        Mat4 root = first_frame.node_world[app->gaits.root_node];
        app->pin_x = MAT4_AT(root, 0, 3);
        app->pin_z = MAT4_AT(root, 2, 3);
        model_pose_free(&first_frame);
    }
    uint32_t npcs = opts->npcs >= 0 ? (uint32_t)opts->npcs : app->has_scene ? app->scene_world.desc.npcs : 0;
    if (in_level && app->has_gaits && npcs > 0) spawn_npcs(app, npcs);
    else if (npcs > 0) app_show_message(app, "NPCs need a level and a model with walk and run cycles");
    app->leg_count = 0;
    memset(app->leg_offsets, 0, sizeof(app->leg_offsets));
    app->body_tilt = 0.0f;
    if (in_level && app->posed && !opts->no_foot_ik) {
        /* The legs, from the walk if there is one (the gaits' speeds are
         * in level units by now: back to the model's), or what plays. */
        const CharacterGaits* g = &app->gaits;
        float scale = app->character.scale > 0.0f ? app->character.scale : 1.0f;
        app->leg_count = model_find_legs(model, app->has_gaits ? g->walk : app->animation,
                                         app->has_gaits ? g->walk_speed / scale : 0.0f, g->root_node >= 0, app->legs,
                                         ARRAY_COUNT(app->legs));
        for (uint32_t i = 0; i < app->leg_count; ++i) {
            LOG_INFO("Foot IK: leg %u, foot '%s'", i, model->nodes[app->legs[i].foot].name);
        }
    }
    float radius = bounds_radius(bounds_min, bounds_max);
    /* What the lighting fits: the level if there is one, else the model. */
    Vec3 scene_min = in_level ? app->level.bounds_min : bounds_min;
    Vec3 scene_max = in_level ? app->level.bounds_max : bounds_max;
    float scene_radius = bounds_radius(scene_min, scene_max);
    /* Height fog settles on the scene's ground (the demo's floor, under
     * boxes about 3 m high). */
    app->fog_ground = loaded ? scene_min.y : 0.0f;
    app->fog_scene_height = loaded ? fmaxf(scene_max.y - scene_min.y, 1e-3f) : 3.0f;
    /* The swarm of lights: over the model (or level), or the demo's floor. */
    app->swarm_min = loaded ? scene_min : vec3(-12.0f, 0.0f, -12.0f);
    app->swarm_max = loaded ? scene_max : vec3(12.0f, 3.0f, 12.0f);
    /* Light probes fill the model's box (the demo scene is out in the open,
     * where the environment map is right). */
    if (loaded) probes_set_volume(&renderer->probes, scene_min, scene_max);
    else probes_clear_volume(&renderer->probes);
    /* Smoke sized to the model: the demo's is for a scene about 20 m across. */
    app->has_smoke = loaded && opts->has_smoke;
    if (app->has_smoke) {
        ParticleEmitter smoke = demo_smoke_emitter(opts->smoke_position, radius / 10.0f);
        renderer_create_particles(renderer, &smoke, &app->smoke);
        LOG_INFO("Smoke at %.2f, %.2f, %.2f, %.2f times the demo's size", smoke.position.x, smoke.position.y,
                 smoke.position.z, radius / 10.0f);
    }
    /* The effect stands on the ground beside the model (to its right, seen
     * from the front), sized like the smoke: effects are made for the demo,
     * about 20 m across. A level is in metres already. On the demo, it's in
     * the open space left of the glass panes. --effect-at places it, at its
     * own scale. */
    if (app->has_effect) {
        if (opts->has_effect_at) {
            app->effect_origin = opts->effect_at;
            app->effect_scale = opts->effect_scale;
        } else if (loaded) {
            Vec3 c = vec3_scale(vec3_add(bounds_min, bounds_max), 0.5f);
            app->effect_scale = in_level ? 1.0f : radius / 10.0f;
            app->effect_origin = vec3(bounds_max.x + 2.0f * app->effect_scale, bounds_min.y, c.z);
            if (in_level) {
                Vec3 feet = app->character.position;
                app->effect_origin = vec3(feet.x + app->model_size + 1.0f, feet.y, feet.z);
            }
        } else {
            app->effect_origin = vec3(-3.0f, 0.0f, 2.5f);
            app->effect_scale = 1.0f;
        }
        create_effect_systems(app);
    }
    app->camera = fly_camera_create(vec3(0.0f, 2.5f, 7.0f), vec3(0.0f, 1.0f, 0.0f));
    if (in_level) {
        /* Framing the model where it stands, seeing as far as the level goes. */
        Vec3 half = vec3(0.5f * app->model_size, 0.0f, 0.5f * app->model_size);
        Vec3 feet = app->character.position;
        frame_model(&app->camera, vec3_sub(feet, half), vec3_add(vec3_add(feet, half), vec3(0, app->model_height, 0)));
        app->camera.far_z = fmaxf(app->camera.far_z, 4.0f * scene_radius);
        keep_camera_in_view(app, vec3_add(feet, vec3(0.0f, 0.5f * app->model_height, 0.0f)));
    } else if (loaded) {
        frame_model(&app->camera, bounds_min, bounds_max);
    }
    const SceneDesc* desc = &app->scene_world.desc;
    if (app->has_scene && desc->has_camera) {
        app->camera.position = vec3(desc->camera[0], desc->camera[1], desc->camera[2]);
        app->camera.yaw = vm_radians(desc->camera[3]);
        app->camera.pitch = vm_radians(desc->camera[4]);
    }

    /* Optional floor under the model, about ten times its size (a level
     * brings its own). */
    if (app->has_scene && desc->floor && !app->floor_created) {
        demo_create_floor(renderer, &app->floor);
        app->floor_created = true;
    }
    app->has_floor = loaded && app->floor_created && !in_level && (opts->floor || (app->has_scene && desc->floor));
    app->floor_transform = mat4_identity();
    if (app->has_floor) {
        Vec3 center = vec3_scale(vec3_add(bounds_min, bounds_max), 0.5f);
        float s = radius / 4.0f;
        app->floor_transform =
            mat4_mul(mat4_translate(vec3(center.x, bounds_min.y, center.z)), mat4_scale(vec3(s, s, s)));
    }
    /* Play mode keeps the character on the floor, or near the model without one. */
    Vec3 center = vec3_scale(vec3_add(bounds_min, bounds_max), 0.5f);
    app->play_lo = vec3_sub(center, vec3(5.0f * radius, 0.0f, 5.0f * radius));
    app->play_hi = vec3_add(center, vec3(5.0f * radius, 0.0f, 5.0f * radius));
    if (app->has_floor) {
        Vec4 lo = mat4_mul_vec4(app->floor_transform, vec4_from_vec3(app->floor.bounds_min, 1.0f));
        Vec4 hi = mat4_mul_vec4(app->floor_transform, vec4_from_vec3(app->floor.bounds_max, 1.0f));
        float margin = 0.5f * fmaxf(bounds_max.x - bounds_min.x, bounds_max.z - bounds_min.z);
        app->play_lo = vec3(lo.x + margin, 0.0f, lo.z + margin);
        app->play_hi = vec3(hi.x - margin, 0.0f, hi.z - margin);
    }
    app->follow_distance = 0.0f; /* set on entering play mode */
    if (first && opts->has_camera) {
        app->camera.position = vec3(opts->camera[0], opts->camera[1], opts->camera[2]);
        app->camera.yaw = vm_radians(opts->camera[3]);
        app->camera.pitch = vm_radians(opts->camera[4]);
    }

    /* The procedural sky's sun starts at this direction; an HDR panorama
     * brings its own sun. */
    Lighting* lighting = &app->lighting;
    *lighting = (Lighting){
        .sun_direction = vec3(0.4f, 1.0f, 0.6f),
        .sun_color = vec3(1.0f, 0.96f, 0.88f),
        .sun_intensity = 3.5f,
        .environment_intensity = opts->env_intensity,
        .exposure = opts->exposure,
        .auto_exposure = !opts->no_auto_exposure,
        /* Shadows reach about as far as the scene is big (the demo floor is 40 m). */
        .shadow_distance = loaded ? 3.0f * scene_radius : 30.0f,
        /* Ambient occlusion looks for blockers within about a metre in
         * room-sized scenes (Sponza's radius is about 17 m). */
        .ao_radius = loaded ? 0.06f * scene_radius : 1.0f,
        .ao_power = opts->ao_power,
        .bloom_strength = opts->bloom,
    };
    if (opts->shadow_distance >= 0.0f) lighting->shadow_distance = opts->shadow_distance;
    if (opts->ao_radius >= 0.0f) lighting->ao_radius = opts->ao_radius;
    if (app->has_environment) {
        /* Its brightest spot is (almost always) the sun: keep the directional
         * light there, but off by default, as the panorama already lights the
         * scene from that direction. */
        lighting->sun_direction = renderer->environment.brightest_direction;
        lighting->sun_intensity = 0.0f;
    }
    if (app->has_model) take_model_sun(model, lighting);
    /* A scene file's sky, which the command line can still change. */
    if (app->has_scene && desc->has_sun) lighting->sun_direction = desc->sun;
    if (opts->night || (app->has_scene && desc->night)) {
        lighting->sun_intensity = 0.0f;
        lighting->environment_intensity = 0.05f * opts->env_intensity;
    }
    if (app->has_scene && desc->sun_intensity >= 0.0f && !opts->night) lighting->sun_intensity = desc->sun_intensity;
    if (opts->has_sun) lighting->sun_direction = opts->sun_direction;
    if (opts->sun_intensity >= 0.0f) lighting->sun_intensity = opts->sun_intensity;
    /* The procedural sky's glow follows the sun. Baking it takes a moment,
     * so only when the sun moved. */
    Vec3 sun = lighting->sun_direction;
    if (!app->has_environment && (sun.x != app->sky_sun.x || sun.y != app->sky_sun.y || sun.z != app->sky_sun.z)) {
        renderer_set_sky_environment(renderer, sun);
        app->sky_sun = sun;
    }
}

/* The editor's undo steps go (each holds a copy of the list). */
static void editor_forget_undo(Editor* ed) {
    for (uint32_t i = 0; i < ed->undo_count; ++i) free(ed->undo[i].entities);
    ed->undo_count = 0;
}

static void scene_unload(App* app) {
    Renderer* renderer = &app->renderer;
    vkDeviceWaitIdle(renderer->ctx.device); /* frames in flight may still use it */
    if (app->posed) model_pose_free(&app->pose);
    app->posed = false;
    free(app->additive_mask);
    app->additive_mask = NULL;
    if (app->has_model) model_destroy(renderer, &app->model);
    if (app->has_scene) world_destroy(renderer, &app->scene_world);
    if (!app->has_model && !app->has_scene) demo_scene_destroy(renderer, &app->demo);
    if (app->editor.open) { /* its entities are gone */
        if (app->editor.unsaved) app_show_message(app, "The editor's changes weren't saved");
        editor_forget_undo(&app->editor);
        app->editor.open = false;
        app->editor.dragging = false;
        app->editor.picker.open = false;
        app->editor.selected = -1;
        renderer_set_overlay_lines(renderer, NULL, 0);
        renderer_set_overlay_text(renderer, "");
    }
    /* A scene file's level goes with it; the command line's stays. */
    free_npcs(app);
    if (app->level_from_scene) unload_level(app);
    if (app->has_smoke) renderer_destroy_particles(renderer, &app->smoke);
    app->has_smoke = false;
    destroy_effect_systems(app);
    app->has_model = false;
    app->has_scene = false;
}

void app_show_model(App* app, uint32_t index) {
    double start = window_time();
    scene_unload(app);
    scene_load(app, index, false);
    LOG_INFO("Model switch: %.2f s", window_time() - start);
    /* The load took a while: don't count it as one long frame. */
    app->last_time = window_time();
}

uint32_t app_add_model_path(App* app, const char* path) {
    for (uint32_t i = 0; i < app->path_count; ++i) {
        if (strcmp(app->paths[i], path) == 0) return i + 1;
    }
    add_path(app, path);
    return app->path_count;
}

void app_open_model(App* app, const char* path) { app_show_model(app, app_add_model_path(app, path)); }

void app_init(App* app, Window* window, const AppOptions* options) {
    memset(app, 0, sizeof(*app));
    app->opts = *options;
    const AppOptions* opts = &app->opts;
    Renderer* renderer = &app->renderer;
    renderer_init(renderer, window, opts->validation);
    renderer->shadows.cache = !opts->no_shadow_cache;
    renderer->use_occlusion = !opts->no_occlusion_culling;
    GpuContext* ctx = &renderer->ctx;
    if (opts->astc_block) ctx->astc_block = opts->astc_block;
    if (opts->no_astc && ctx->texture_compression == TEXTURE_COMPRESSION_ASTC) {
        ctx->texture_compression = ctx->texture_etc2 ? TEXTURE_COMPRESSION_ETC2 : TEXTURE_COMPRESSION_NONE;
    }
    if (opts->no_texture_compression) ctx->texture_compression = TEXTURE_COMPRESSION_NONE;
    /* The check encodes each texture as it's made: none may come from the cache. */
    ctx->astc_check = opts->astc_check;
    ctx->texture_background = !opts->no_background_textures;
    if (opts->no_texture_cache || opts->astc_check) texture_cache_close(ctx);
    if (ctx->texture_compression == TEXTURE_COMPRESSION_ASTC) {
        LOG_INFO("Texture compression: %s, %ux%u blocks for opaque textures",
                 texture_compression_name(TEXTURE_COMPRESSION_ASTC), ctx->astc_block, ctx->astc_block);
    } else {
        LOG_INFO("Texture compression: %s", texture_compression_name((TextureCompression)ctx->texture_compression));
    }
    /* renderer_init's procedural sky has its sun there (see scene_load). */
    app->sky_sun = vec3(0.4f, 1.0f, 0.6f);

    for (uint32_t i = 0; i < opts->model_count; ++i) add_path(app, opts->model_paths[i]);
    app->opts.model_paths = NULL; /* copied: the caller's array may go */
    app->opts.model_count = 0;

    renderer->show_cascades = opts->show_cascades;
    renderer->show_ao = opts->show_ao;
    app->probes = !opts->no_probes;
    apply_quality(app, opts->quality);
    renderer_set_taa(renderer, opts->taa);
    renderer_set_ssr(renderer, opts->ssr);
    app->fog = opts->fog;
    if (opts->env_path) {
        app->has_environment = renderer_load_environment(renderer, opts->env_path);
        if (!app->has_environment) LOG_WARN("Keeping the procedural sky");
        else {
            Vec3 d = renderer->environment.brightest_direction;
            LOG_INFO("Brightest direction: (%.2f, %.2f, %.2f)", d.x, d.y, d.z);
        }
    }
    if (opts->floor) {
        demo_create_floor(renderer, &app->floor);
        app->floor_created = true;
    }
    /* --level is loaded by scene_load, unless the first scene brings its own. */
    if (opts->effect_path) {
        /* A file with a mistake isn't fatal: hot reload picks it up once fixed. */
        app->effect_mtime = file_modified_time(opts->effect_path);
        app->has_effect = effect_read_file(opts->effect_path, &app->effect);
        if (app->has_effect) LOG_INFO("Effect %s: %u emitters", opts->effect_path, app->effect.count);
    }
    scene_load(app, app->path_count > 0 && !opts->start_on_demo ? 1 : 0, true);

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
    /* Cascades and layers drawn this frame: the others in use were kept from before. */
    append(text, sizeof(text), "%ux%u (%.0f%%), shadows %u x %u (%u drawn), ", size.width, size.height,
           100.0f * renderer->render_scale, renderer->shadows.cascades, renderer->shadows.size,
           renderer->shadows.cascades_drawn);
    if (renderer->shadows.local_size) {
        append(text, sizeof(text), "lights %u (%u drawn)", renderer->shadows.local_size, renderer->shadows.local_drawn);
    }
    else append(text, sizeof(text), "lights off");
    if (renderer->use_taa) append(text, sizeof(text), ", TAA");
    if (renderer->use_ssr) append(text, sizeof(text), ", SSR");
    if (app->fog > 0.0f && renderer->fog_steps > 0) append(text, sizeof(text), ", fog %u steps", renderer->fog_steps);
    else if (app->fog > 0.0f) append(text, sizeof(text), ", no fog on %s", app_quality_preset(app->quality)->name);
    if (renderer->probes.has_volume && renderer->probes.batch > 0) {
        if (renderer->probes.baking) {
            append(text, sizeof(text), ", baking probes %u/%u", renderer->probes.bounce * renderer->probes.count +
                   renderer->probes.next_probe, PROBE_BOUNCES * renderer->probes.count);
        } else {
            append(text, sizeof(text), ", %u probes", renderer->probes.count);
        }
    }
    append(text, sizeof(text), "\n");
    append(text, sizeof(text), "%u/%u drawn, %u lights", renderer->stats_drawn, renderer->stats_total,
           renderer->stats_lights);
    /* Of those, the ones the GPU found hidden behind others (a frame or two
     * ago: the CPU reads the counts once the frame is done). */
    if (renderer->use_occlusion) append(text, sizeof(text), ", %u occluded", renderer->stats_occluded);
    if (app->path_count > 0 || app->opts.model_hint) {
        const char* name = app->current ? file_name(app->paths[app->current - 1]) : "demo scene";
        append(text, sizeof(text), "\n%s (%u of %u)", name, app->current + 1, app->path_count + 1);
        if (app->pending_model) {
            uint32_t next = app->pending_model - 1;
            append(text, sizeof(text), "\nLoading %s...", next ? file_name(app->paths[next - 1]) : "the demo scene");
        }
        if (app->opts.model_hint) append(text, sizeof(text), "\n  %s", app->opts.model_hint);
    }
    if (app->posed && app->model.animation_count > 0) {
        const Model* model = &app->model;
        if (is_play(app, app->animation)) {
            int32_t animations[CHARACTER_MAX_SHARES];
            float times[CHARACTER_MAX_SHARES], shares[CHARACTER_MAX_SHARES];
            const Character* c = &app->character;
            uint32_t count = character_shares(c, &app->gaits, model, animations, times, shares);
            append(text, sizeof(text), "\nPlaying at %.2g units/s: idle %.0f%%, walk %.0f%%, run %.0f%%", c->speed,
                   100.0f * shares[0], 100.0f * shares[1], 100.0f * shares[2]);
            for (uint32_t i = 3; i < count; ++i) {
                append(text, sizeof(text), ", %s %.0f%%", model->animations[animations[i]].name, 100.0f * shares[i]);
            }
            if (!c->on_ground) append(text, sizeof(text), "\n  In the air");
            if (c->action != CHARACTER_ACTION_NONE) {
                append(text, sizeof(text), "\n  Action: %s", character_action_name(c->action));
            }
            if (app->opts.play_hint) append(text, sizeof(text), "\n  %s", app->opts.play_hint);
        } else if (is_blend(app, app->animation)) {
            append(text, sizeof(text), "\n%s %.0f%% + %s %.0f%%", model->animations[app->blend_a].name,
                   100.0f * (1.0f - app->blend_weight), model->animations[app->blend_b].name,
                   100.0f * app->blend_weight);
        } else {
            append(text, sizeof(text), "\nAnimation: %s", motion_name(app, app->animation));
        }
        if (app->additive >= 0) {
            append(text, sizeof(text), "\n  + %s (additive%s%s)", model->animations[app->additive].name,
                   app->additive_mask ? ", from " : "", app->additive_mask ? app->opts.additive_node : "");
        }
    }
    if (app->message[0] && window_time() < app->message_until) append(text, sizeof(text), "\n%s", app->message);
    renderer_set_overlay_text(renderer, text);
}

/* ---- The model menu ---- */

/* The rows after the models. */
enum { MENU_ROW_OPEN, MENU_ROW_GYRO, MENU_ROW_CLOSE };

/* Fills the menu: the demo scene and the models (the one shown lit), then
 * what the platform can do, then a way out. */
static void build_menu(App* app) {
    Menu* m = &app->menu;
    uint32_t first = m->first;
    menu_clear(m);
    menu_add(m, "Demo scene");
    for (uint32_t i = 0; i < app->path_count && m->count < MENU_ITEMS_MAX - 3; ++i) menu_add(m, file_name(app->paths[i]));
    if (app->opts.can_open_files) menu_add(m, "Open a file...");
    if (app->opts.has_gyroscope) menu_add(m, app->gyro_look ? "Gyroscope look: on" : "Gyroscope look: off");
    menu_add(m, "Close");
    m->highlight = (int32_t)app->current;
    m->first = first;
}

/* Which kind of row an item is. */
static int menu_row(const App* app, int32_t item, uint32_t* model) {
    uint32_t models = app->menu.count - 1 - (app->opts.can_open_files ? 1 : 0) - (app->opts.has_gyroscope ? 1 : 0);
    if ((uint32_t)item < models) {
        *model = (uint32_t)item;
        return -1;
    }
    uint32_t extra = (uint32_t)item - models;
    if (app->opts.can_open_files && extra-- == 0) return MENU_ROW_OPEN;
    if (app->opts.has_gyroscope && extra-- == 0) return MENU_ROW_GYRO;
    return MENU_ROW_CLOSE;
}

static void choose_menu_item(App* app, int32_t item) {
    uint32_t model = 0;
    switch (menu_row(app, item, &model)) {
        case MENU_ROW_OPEN:
            app->wants_file_picker = true;
            app->menu.open = false;
            break;
        case MENU_ROW_GYRO:
            app->gyro_look = !app->gyro_look;
            LOG_INFO("Gyroscope look: %s", app->gyro_look ? "on" : "off");
            build_menu(app); /* stays open, showing the new state */
            app->menu.highlight = item;
            break;
        case MENU_ROW_CLOSE: app->menu.open = false; break;
        default:
            /* Loaded next frame, after the overlay says so (as M does). */
            if (model != app->current) app->pending_model = model + 1;
            app->menu.open = false;
            break;
    }
}

/* Opens, closes and drives the menu. True while it takes the controls (the
 * frame it closes included, so the tap that closed it does nothing else). */
static bool update_menu(App* app, const Controls* controls) {
    Menu* m = &app->menu;
    bool was_open = m->open;
    if (controls->toggle_menu) {
        m->open = !m->open;
        if (m->open) {
            m->first = 0;
            build_menu(app);
        }
    }
    if (!m->open) return was_open;
    uint32_t w, h;
    window_framebuffer_size(app->renderer.window, &w, &h);
    MenuLayout layout = menu_layout(m, (float)w, (float)h);
    if (controls->toggle_menu) menu_show_highlight(m, &layout);
    if (controls->back || controls->quit) m->open = false;
    if (controls->menu_up) menu_move(m, &layout, -1);
    if (controls->menu_down) menu_move(m, &layout, 1);
    if (controls->menu_choose && m->highlight >= 0) choose_menu_item(app, m->highlight);
    if (controls->tapped && m->open) {
        int32_t hit = menu_hit(m, &layout, controls->tap_x, controls->tap_y);
        if (hit == MENU_OUTSIDE) m->open = false;
        else if (hit == MENU_MORE) menu_next_page(m, &layout);
        else choose_menu_item(app, hit);
    }
    return true;
}

/* The camera in play mode: it orbits a point above the character's
 * position, at follow_distance. */
#define FOLLOW_LOOK_HEIGHT 0.7f            /* times the model's height */
#define FOLLOW_HIGHEST_PITCH 0.35f         /* radians: looking up a little */
#define FOLLOW_LOWEST_PITCH (-1.2f)        /* and down steeply */
#define FOLLOW_START_PITCH (-0.3f)         /* at most, on entering play mode */
static Vec3 follow_target(const App* app) {
    float height = app->model_ground + FOLLOW_LOOK_HEIGHT * app->model_height;
    return vec3_add(app->character.position, vec3(0.0f, height, 0.0f));
}

static void place_follow_camera(App* app) {
    FlyCamera* cam = &app->camera;
    Vec3 target = follow_target(app);
    cam->position = vec3_sub(target, vec3_scale(fly_camera_forward(cam), app->follow_distance));
    if (app->has_level) {
        keep_camera_in_view(app, target); /* the level's floors keep it up too */
        return;
    }
    /* Not under the floor: slide up instead. */
    cam->position.y = fmaxf(cam->position.y, app->model_ground + 0.1f * app->model_height);
}

/* Entering play mode: the camera turns towards the character, staying
 * about as far away as it was. */
static void start_follow_camera(App* app) {
    FlyCamera* cam = &app->camera;
    Vec3 to_target = vec3_sub(follow_target(app), cam->position);
    float distance = vec3_length(to_target);
    if (distance > 1e-4f) {
        cam->yaw = atan2f(to_target.x, -to_target.z);
        cam->pitch = asinf(fmaxf(-1.0f, fminf(1.0f, to_target.y / distance)));
    }
    /* Looking down a little shows the ground ahead. */
    cam->pitch = fmaxf(FOLLOW_LOWEST_PITCH, fminf(FOLLOW_START_PITCH, cam->pitch));
    app->follow_distance = fmaxf(1.5f * app->model_size, fminf(2.5f * app->model_size, distance));
}

/* Foot IK: the animation was made on flat ground. In a level the ground
 * under the character isn't flat, so:
 * 1. A model longer than it is tall (on four legs) tilts to the slope of the
 *    ground between its front and its back, as an animal on stairs does. One
 *    on two legs stays upright.
 * 2. Each foot is moved up or down by how far the ground under it is from
 *    where the animation expects it (the tilted plane). The whole body goes
 *    down as far as the lowest foot needs, so every leg can still reach;
 *    then the legs whose ground is higher bend to lift their feet onto it
 *    (model_pose_two_bone_ik).
 * The tilt and the offsets ease towards the ground's, so a foot crossing a
 * step's edge doesn't snap up. */
#define FOOT_IK_RATE 15.0f /* per second: how fast the offsets follow the ground */
#define FOOT_IK_MAX_TILT 0.5f /* radians */

/* The height of the level's walkable ground below `top`, searching `reach`
 * down; false if there is none. */
static bool ground_below(App* app, Vec3 top, float reach, float* y) {
    float t;
    Vec3 normal;
    if (!collision_world_raycast(&app->world, top, vec3(0.0f, -1.0f, 0.0f), reach, &t, &normal, NULL)) return false;
    if (normal.y < app->shape.max_slope) return false;
    *y = top.y - t;
    return true;
}

static void place_feet(App* app, float dt) {
    Model* model = &app->model;
    ModelPose* pose = &app->pose;
    const Character* c = &app->character;
    float ground_y = c->position.y, step = app->shape.step_height;
    float scale = c->scale > 0.0f ? c->scale : 1.0f;
    float follow = 1.0f - expf(-FOOT_IK_RATE * dt);
    Vec3 forward = vec3(sinf(c->heading), 0.0f, cosf(c->heading));

    /* 1. The tilt, from the ground half a body length ahead and behind. */
    float tilt = 0.0f;
    if (app->body_length > 1.2f * app->model_height && c->on_ground) {
        float half = 0.5f * app->body_length, front = ground_y, back = ground_y;
        Vec3 up = vec3(0.0f, 2.0f * step, 0.0f);
        ground_below(app, vec3_add(vec3_add(c->position, vec3_scale(forward, half)), up), 4.0f * step, &front);
        ground_below(app, vec3_add(vec3_sub(c->position, vec3_scale(forward, half)), up), 4.0f * step, &back);
        tilt = fmaxf(-FOOT_IK_MAX_TILT, fminf(FOOT_IK_MAX_TILT, atanf((front - back) / app->body_length)));
    }
    app->body_tilt += (tilt - app->body_tilt) * follow;
    /* Turned nose up about the character's feet (model x is its right). */
    Mat4 base = mat4_mul(mat4_translate(c->position), mat4_rotate(vec3(0.0f, 1.0f, 0.0f), c->heading));
    /* Leaning into a turn (character_transform), about the feet too. */
    if (c->lean != 0.0f) base = mat4_mul(base, mat4_rotate(vec3(0.0f, 0.0f, 1.0f), -c->lean));
    base = mat4_mul(base, mat4_rotate(vec3(1.0f, 0.0f, 0.0f), -app->body_tilt));
    base = mat4_mul(base, mat4_mul(mat4_scale(vec3(scale, scale, scale)),
                                   mat4_translate(vec3(0.0f, app->feet_offset, 0.0f))));

    /* 2. Each foot's offset from the tilted plane to the ground under it. */
    float slope = tanf(app->body_tilt), body = FLT_MAX;
    Vec3 feet[ARRAY_COUNT(app->legs)];
    for (uint32_t i = 0; i < app->leg_count; ++i) {
        Mat4 m = pose->node_world[app->legs[i].foot];
        feet[i] = vec3(MAT4_AT(m, 0, 3), MAT4_AT(m, 1, 3), MAT4_AT(m, 2, 3));
        Vec4 w = mat4_mul_vec4(base, vec4_from_vec3(feet[i], 1.0f));
        Vec3 world = vec3(w.x, w.y, w.z);
        float plane = ground_y + slope * vec3_dot(vec3_sub(world, c->position), forward);
        /* Within a step up or down. Falling, the legs stay as animated. */
        float offset = 0.0f, ground;
        if (c->on_ground && ground_below(app, vec3(world.x, plane + step, world.z), 2.0f * step, &ground)) {
            offset = ground - plane;
        }
        app->leg_offsets[i] += (offset - app->leg_offsets[i]) * follow;
        body = fminf(body, app->leg_offsets[i]);
    }
    /* A landing's dip lowers the body further; the feet stay on the ground,
     * so the legs bend to take it. */
    float dip = c->on_ground ? c->dip : 0.0f;
    app->model_transform = mat4_mul(mat4_translate(vec3(0.0f, body + dip, 0.0f)), base);
    /* The targets, in model space: a world height is 1/scale model units, up
     * the tilted model's y (which is up, give or take the tilt's cosine). */
    for (uint32_t i = 0; i < app->leg_count; ++i) {
        float raise = (app->leg_offsets[i] - body - dip) / (scale * cosf(app->body_tilt));
        if (raise > 1e-6f * app->model_height / scale) {
            model_pose_two_bone_ik(model, pose, &app->legs[i], vec3_add(feet[i], vec3(0.0f, raise, 0.0f)));
        }
    }
    model_pose_refresh(model, pose);
}

#define JUMP_HEIGHT 0.35f /* times the model's height */

/* A frame of play mode: looking turns the camera around the character,
 * moving walks it, relative to where the camera looks. */
static void play_update(App* app, const Controls* controls, float dt) {
    FlyCamera* cam = &app->camera;
    if (app->follow_distance <= 0.0f) start_follow_camera(app);
    cam->yaw = fmodf(cam->yaw + controls->look_yaw, 2.0f * VM_PI);
    cam->pitch = fmaxf(FOLLOW_LOWEST_PITCH, fminf(FOLLOW_HIGHEST_PITCH, cam->pitch + controls->look_pitch));
    /* The wheel (a 20% step a notch) zooms. */
    app->follow_distance *= powf(1.2f, -controls->speed_steps);
    app->follow_distance = fmaxf(0.5f * app->model_size, fminf(20.0f * app->model_size, app->follow_distance));

    /* Keys walk, or run with Shift; a stick sets the pace by how far it's
     * pushed, up to a run. */
    Vec2 input = {controls->move_right, controls->move_forward};
    float length = sqrtf(input.x * input.x + input.y * input.y);
    if (length > 1.0f) input = (Vec2){input.x / length, input.y / length};
    const CharacterGaits* g = &app->gaits;
    float target_speed = controls->fast || controls->analog_move ? g->run_speed : g->walk_speed;
    /* Jumps lift the feet about a third of the model's height. Without a
     * level, gravity is scaled with the model as if it were 1.7 m tall, so
     * a jump takes as long whatever its units. */
    CharacterBounds bounds = {.lo = app->play_lo, .hi = app->play_hi, .jump_height = JUMP_HEIGHT * app->model_height};
    if (app->has_level) {
        bounds.world = &app->world;
        bounds.shape = app->shape;
    } else {
        bounds.shape = (CharacterShape){.height = app->model_height, .gravity = 9.8f * app->model_height / 1.7f};
    }
    if (controls->jump) character_jump(&app->character);
    character_update(&app->character, g, &app->model, input, target_speed, cam->yaw, dt, &bounds);
    app->model_transform = character_model_transform(app);
    place_follow_camera(app);
}

/* The clustered lighting's demo (--lights N): N small coloured point lights
 * low over the scene, each circling its own spot. The spots are spread
 * evenly by the Halton sequence; each light reaches about one and a half
 * times the distance between spots, so any point is lit by about seven of
 * them, out of hundreds: what clustered culling is for. They cast
 * no shadows (16 shadow layers would go nowhere among hundreds). */
static void draw_swarm(App* app, float t) {
    uint32_t n = app->opts.swarm;
    if (n == 0) return;
    Vec3 lo = app->swarm_min, size = vec3_sub(app->swarm_max, app->swarm_min);
    float spacing = sqrtf(fmaxf(size.x * size.z, 1e-6f) / (float)n);
    for (uint32_t i = 0; i < n; ++i) {
        float hx = vm_halton(i + 1, 2), hz = vm_halton(i + 1, 3), hy = vm_halton(i + 1, 5);
        float speed = 0.3f + 0.5f * vm_halton(i + 1, 7);
        float a = t * speed * (i % 2 ? 1.0f : -1.0f) + 6.2831853f * hy;
        Vec3 spot = vec3(lo.x + hx * size.x, lo.y + size.y * (0.04f + 0.2f * hy), lo.z + hz * size.z);
        /* A hue around the colour wheel per light (the golden ratio spreads
         * them), fully saturated. */
        float hue = fmodf((float)i * 0.618034f, 1.0f) * 6.0f;
        Vec3 color = vec3(fminf(fmaxf(fabsf(fmodf(hue, 6.0f) - 3.0f) - 1.0f, 0.0f), 1.0f),
                          fminf(fmaxf(2.0f - fabsf(fmodf(hue, 6.0f) - 2.0f), 0.0f), 1.0f),
                          fminf(fmaxf(2.0f - fabsf(fmodf(hue, 6.0f) - 4.0f), 0.0f), 1.0f));
        Light light = {
            .type = LIGHT_POINT,
            .position = vec3_add(spot, vec3(spacing * cosf(a), 0.0f, spacing * sinf(a))),
            .color = color,
            /* About 1 lux at one spacing away: pools of light, at night. */
            .intensity = 1.0f * spacing * spacing,
            .range = 1.5f * spacing,
            .no_shadow = true,
        };
        renderer_draw_light(&app->renderer, &light);
    }
}

/* ---- The scene editor ---- */

/* Where an entity is in the world. */
static Vec3 entity_world_position(const Entity* e) {
    return vec3(MAT4_AT(e->world, 0, 3), MAT4_AT(e->world, 1, 3), MAT4_AT(e->world, 2, 3));
}

/* How big the ball is that stands for an entity with no model (a light, an
 * effect, an empty parent), for clicking and for its box: small beside the
 * scene. */
static float editor_marker_radius(const App* app) {
    const World* w = &app->scene_world;
    float size = vec3_length(vec3_sub(w->bounds_max, w->bounds_min));
    return fmaxf(0.05f, 0.015f * size);
}

/* What the editor reaches of an entity: its model's box, in its own space,
 * or a cube round its position for one without. */
static void editor_entity_box(const App* app, uint32_t i, Mat4* world, Vec3* lo, Vec3* hi) {
    const World* w = &app->scene_world;
    const Entity* e = &w->desc.entities[i];
    int32_t m = w->entities[i].model;
    if (m >= 0) {
        *world = e->world;
        *lo = w->models[m].model.bounds_min;
        *hi = w->models[m].model.bounds_max;
    } else {
        float r = editor_marker_radius(app);
        *world = mat4_translate(entity_world_position(e));
        *lo = vec3(-r, -r, -r);
        *hi = vec3(r, r, r);
    }
}

/* The entity under pixel (x, y): the nearest box (or ball) the ray from the
 * camera enters. -1 for none. */
static int32_t editor_pick(const App* app, Vec3 o, Vec3 d, float* t_hit) {
    const World* w = &app->scene_world;
    int32_t best = -1;
    float best_t = INFINITY;
    for (uint32_t i = 0; i < w->desc.count; ++i) {
        float t;
        if (w->entities[i].model >= 0) {
            Mat4 world;
            Vec3 lo, hi;
            editor_entity_box(app, i, &world, &lo, &hi);
            t = scene_edit_ray_box(o, d, world, lo, hi);
            /* A box round the camera (a room it stands in) would take every
             * click: what's inside it is what's meant. */
            if (t == 0.0f) continue;
        } else {
            t = scene_edit_ray_sphere(o, d, entity_world_position(&w->desc.entities[i]), editor_marker_radius(app));
        }
        if (t >= 0.0f && t < best_t) {
            best_t = t;
            best = (int32_t)i;
        }
    }
    *t_hit = best_t;
    return best;
}

/* The selected entity's box, edge by edge, as segments for the overlay. */
static void editor_draw_selection(App* app, Vec3 forward, float width, float height) {
    Editor* ed = &app->editor;
    OverlayLine lines[12];
    uint32_t count = 0;
    if (ed->selected >= 0) {
        Mat4 world;
        Vec3 lo, hi;
        editor_entity_box(app, (uint32_t)ed->selected, &world, &lo, &hi);
        /* Corner k has the high x if bit 0 is set, high y for bit 1, high z
         * for bit 2; an edge joins two corners one bit apart. */
        float px[8], py[8];
        bool seen[8];
        for (int k = 0; k < 8; ++k) {
            Vec3 c = vec3(k & 1 ? hi.x : lo.x, k & 2 ? hi.y : lo.y, k & 4 ? hi.z : lo.z);
            Vec4 p = mat4_mul_vec4(world, vec4_from_vec3(c, 1.0f));
            seen[k] = scene_edit_project(app->camera.position, forward, app->camera.fov_y_radians, width, height,
                                         vec3(p.x, p.y, p.z), &px[k], &py[k]);
        }
        for (int k = 0; k < 8; ++k) {
            for (int bit = 1; bit < 8; bit <<= 1) {
                int other = k | bit;
                if (other == k || !seen[k] || !seen[other]) continue; /* each edge once, both ends in front */
                lines[count++] = (OverlayLine){px[k], py[k], px[other], py[other]};
            }
        }
    }
    renderer_set_overlay_lines(&app->renderer, lines, count);
}

static void editor_close(App* app) {
    Editor* ed = &app->editor;
    ed->open = false;
    ed->dragging = false;
    ed->picker.open = false;
    editor_forget_undo(ed);
    renderer_set_overlay_lines(&app->renderer, NULL, 0);
    renderer_set_overlay_text(&app->renderer, "");
}

/* The grid's sizes, G steps through them: off, then fine to coarse (in
 * the scene's units, metres). */
static const float k_editor_grid[] = {0.0f, 0.05f, 0.25f, 1.0f};

static float editor_grid(const Editor* ed) { return k_editor_grid[ed->grid % ARRAY_COUNT(k_editor_grid)]; }

/* Before a change: the list as it is, to go back to with Ctrl+Z. */
static void editor_push_undo(App* app) {
    Editor* ed = &app->editor;
    const World* w = &app->scene_world;
    Entity* copy = malloc(sizeof(Entity) * (w->desc.count ? w->desc.count : 1));
    if (!copy) return;
    memcpy(copy, w->desc.entities, sizeof(Entity) * w->desc.count);
    if (ed->undo_count == EDITOR_UNDO_MAX) {
        free(ed->undo[0].entities);
        memmove(ed->undo, ed->undo + 1, (EDITOR_UNDO_MAX - 1) * sizeof(EditorUndo));
        --ed->undo_count;
    }
    ed->undo[ed->undo_count++] = (EditorUndo){copy, w->desc.count, ed->selected};
}

/* Whether two lists have the same entities, whatever their transforms:
 * then going from one to the other needs no rebuild of the world. */
static bool same_entities(const Entity* a, const Entity* b, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        if (a[i].source != b[i].source || a[i].parent != b[i].parent || a[i].has_light != b[i].has_light ||
            strcmp(a[i].name, b[i].name) != 0 || strcmp(a[i].model, b[i].model) != 0 ||
            strcmp(a[i].effect, b[i].effect) != 0 || strcmp(a[i].animation, b[i].animation) != 0) {
            return false;
        }
    }
    return true;
}

/* Ctrl+Z: back to the list before the last change. A move puts the
 * transforms back; an add, copy or delete rebuilds the world from it. */
static void editor_undo(App* app) {
    Editor* ed = &app->editor;
    World* w = &app->scene_world;
    if (ed->undo_count == 0) {
        app_show_message(app, "Nothing to undo");
        return;
    }
    EditorUndo* u = &ed->undo[--ed->undo_count];
    if (u->count == w->desc.count && same_entities(u->entities, w->desc.entities, u->count)) {
        for (uint32_t i = 0; i < u->count; ++i) {
            Entity* e = &w->desc.entities[i];
            e->position = u->entities[i].position;
            e->rotation = u->entities[i].rotation;
            e->scale = u->entities[i].scale;
        }
    } else {
        world_set_entities(&app->renderer, w, u->entities, u->count);
    }
    ed->selected = u->selected < (int32_t)w->desc.count ? u->selected : -1;
    free(u->entities);
    ed->unsaved = true;
}

/* A copy of the world's list to change and hand back (world_set_entities). */
static bool editor_copy_list(const World* w, SceneDesc* out) {
    *out = w->desc;
    out->entities = malloc(sizeof(Entity) * ENTITIES_MAX);
    if (!out->entities) return false;
    memcpy(out->entities, w->desc.entities, sizeof(Entity) * w->desc.count);
    return true;
}

/* Where something new goes: on the floor (the lowest point of the scene)
 * where the middle of the view meets it, if that's not too far; otherwise
 * a little way in front of the camera. Snapped to the grid. */
static Vec3 editor_drop_point(const App* app, bool* on_floor) {
    const World* w = &app->scene_world;
    Vec3 o = app->camera.position, d = fly_camera_forward(&app->camera);
    float size = fmaxf(1.0f, vec3_length(vec3_sub(w->bounds_max, w->bounds_min)));
    float t = scene_edit_ray_plane(o, d, w->bounds_min, vec3(0.0f, 1.0f, 0.0f));
    *on_floor = t > 0.0f && t < 2.0f * size;
    Vec3 p = vec3_add(o, vec3_scale(d, *on_floor ? t : 0.2f * size));
    float grid = editor_grid(&app->editor);
    return vec3(scene_edit_snap(p.x, grid), p.y, scene_edit_snap(p.z, grid));
}

/* The picker's choice: a new entity showing that model, at the drop point,
 * standing on the floor if it's there. */
static void editor_add(App* app, const char* model) {
    Editor* ed = &app->editor;
    World* w = &app->scene_world;
    SceneDesc edit;
    if (w->desc.count == ENTITIES_MAX || !editor_copy_list(w, &edit)) {
        app_show_message(app, "The scene is full (%d entities)", ENTITIES_MAX);
        return;
    }
    bool on_floor;
    Entity e = entity_default();
    snprintf(e.model, sizeof(e.model), "%s", model);
    char stem[ENTITY_NAME_MAX];
    snprintf(stem, sizeof(stem), "%s", file_name(model));
    char* dot = strrchr(stem, '.');
    if (dot) *dot = '\0';
    scene_edit_unique_name(&edit, stem, e.name, sizeof(e.name));
    e.position = editor_drop_point(app, &on_floor);
    uint32_t index = edit.count;
    edit.entities[edit.count++] = e;
    editor_push_undo(app);
    world_set_entities(&app->renderer, w, edit.entities, edit.count);
    free(edit.entities);
    int32_t m = w->entities[index].model;
    if (m < 0) {
        /* It didn't load (the log says why): as if nothing happened. */
        editor_undo(app);
        app_show_message(app, "Couldn't load %s", model);
        return;
    }
    /* Its lowest point on the floor, rather than its origin. */
    if (on_floor) w->desc.entities[index].position.y = w->bounds_min.y - w->models[m].model.bounds_min.y;
    world_update(w, 0.0f);
    ed->selected = (int32_t)index;
    ed->unsaved = true;
    app_show_message(app, "Added %s", w->desc.entities[index].name);
}

/* Ctrl+D: the selected entity and what's placed in it, copied, the copy
 * beside the original (to the camera's right, its width away). */
static void editor_duplicate(App* app) {
    Editor* ed = &app->editor;
    World* w = &app->scene_world;
    SceneDesc edit;
    if (!editor_copy_list(w, &edit)) return;
    int32_t copy = scene_edit_duplicate(&edit, (uint32_t)ed->selected);
    if (copy < 0) {
        free(edit.entities);
        app_show_message(app, "The scene is full (%d entities)", ENTITIES_MAX);
        return;
    }
    /* How wide the original looks from here: its box's corners along the
     * camera's right. */
    Vec3 right = vec3_normalize(vec3_cross(fly_camera_forward(&app->camera), vec3(0.0f, 1.0f, 0.0f)));
    Mat4 world;
    Vec3 lo, hi;
    editor_entity_box(app, (uint32_t)ed->selected, &world, &lo, &hi);
    float least = INFINITY, most = -INFINITY;
    for (int k = 0; k < 8; ++k) {
        Vec4 c = mat4_mul_vec4(world, vec4(k & 1 ? hi.x : lo.x, k & 2 ? hi.y : lo.y, k & 4 ? hi.z : lo.z, 1.0f));
        float along = vec3_dot(vec3(c.x, c.y, c.z), right);
        least = fminf(least, along);
        most = fmaxf(most, along);
    }
    Vec3 p = vec3_add(entity_world_position(&w->desc.entities[ed->selected]), vec3_scale(right, 1.1f * (most - least)));
    float grid = editor_grid(ed);
    p = vec3(scene_edit_snap(p.x, grid), p.y, scene_edit_snap(p.z, grid));
    edit.entities[copy].position = scene_edit_to_parent(&edit, (uint32_t)copy, p);
    editor_push_undo(app);
    world_set_entities(&app->renderer, w, edit.entities, edit.count);
    free(edit.entities);
    uint32_t copies = w->desc.count - (uint32_t)copy;
    app_show_message(app, "Copied %s as %s%s", w->desc.entities[ed->selected].name, w->desc.entities[copy].name,
                     copies > 1 ? " (with what's in it)" : "");
    ed->selected = copy;
    ed->unsaved = true;
}

/* Delete: the selected entity and what's placed in it. */
static void editor_delete(App* app) {
    Editor* ed = &app->editor;
    World* w = &app->scene_world;
    SceneDesc edit;
    if (!editor_copy_list(w, &edit)) return;
    char name[ENTITY_NAME_MAX + 16];
    const Entity* e = &w->desc.entities[ed->selected];
    if (e->name[0]) snprintf(name, sizeof(name), "%s", e->name);
    else snprintf(name, sizeof(name), "entity %d", ed->selected + 1);
    uint32_t removed = scene_edit_delete(&edit, (uint32_t)ed->selected, NULL);
    editor_push_undo(app);
    world_set_entities(&app->renderer, w, edit.entities, edit.count);
    free(edit.entities);
    if (removed > 1) app_show_message(app, "Deleted %s and the %u in it", name, removed - 1);
    else app_show_message(app, "Deleted %s", name);
    ed->selected = -1;
    ed->unsaved = true;
}

static bool is_model_file(const char* name) {
    const char* dot = strrchr(name, '.');
    return dot && (strcmp(dot, ".glb") == 0 || strcmp(dot, ".gltf") == 0);
}

/* Adds `path` (as the scene names it) to the picker, unless a path there
 * already names the same file, or the file can't hold it. */
static void picker_offer(App* app, const char* path) {
    Editor* ed = &app->editor;
    const char* scene = app->scene_world.path;
    if (ed->picker.count == MENU_ITEMS_MAX || strlen(path) >= ENTITY_PATH_MAX || strchr(path, '#')) return;
    char resolved[WORLD_PATH_MAX], other[WORLD_PATH_MAX];
    scene_resolve_path(scene, path, resolved, sizeof(resolved));
    for (uint32_t i = 0; i < ed->picker.count; ++i) {
        scene_resolve_path(scene, ed->picker_paths[i], other, sizeof(other));
        if (strcmp(resolved, other) == 0) return;
    }
    snprintf(ed->picker_paths[ed->picker.count], ENTITY_PATH_MAX, "%s", path);
    menu_add(&ed->picker, path);
}

/* The model files in `folder` (as the scene names it, "" for its own
 * folder), and with `depth` > 0 in the folders inside it too. */
static void picker_scan(App* app, const char* folder, int depth) {
    char path[WORLD_PATH_MAX];
    scene_resolve_path(app->scene_world.path, folder[0] ? folder : ".", path, sizeof(path));
    char* names[256];
    bool folders[256];
    uint32_t count = file_list_folder(path, names, folders, ARRAY_COUNT(names));
    for (uint32_t i = 0; i < count; ++i) {
        char entry[ENTITY_PATH_MAX];
        int n = snprintf(entry, sizeof(entry), "%s%s%s", folder, folder[0] ? "/" : "", names[i]);
        if (n > 0 && (size_t)n < sizeof(entry)) {
            if (folders[i] && depth > 0 && names[i][0] != '.') picker_scan(app, entry, depth - 1);
            else if (!folders[i] && is_model_file(names[i])) picker_offer(app, entry);
        }
        free(names[i]);
    }
}

/* Insert: the list of models to add one from. The scene's own come first,
 * then those in its folder (and the folders in it), in the folders its
 * models are in (often a shared models folder), and those given on the
 * command line or opened since. */
static void editor_open_picker(App* app) {
    Editor* ed = &app->editor;
    const World* w = &app->scene_world;
    menu_clear(&ed->picker);
    for (uint32_t i = 0; i < w->desc.count; ++i) {
        if (w->desc.entities[i].model[0]) picker_offer(app, w->desc.entities[i].model);
    }
    picker_scan(app, "", 1);
    for (uint32_t i = 0; i < w->desc.count; ++i) {
        char folder[ENTITY_PATH_MAX];
        snprintf(folder, sizeof(folder), "%s", w->desc.entities[i].model);
        char* slash = strrchr(folder, '/');
        if (slash) {
            *slash = '\0';
            picker_scan(app, folder, 0);
        }
    }
    for (uint32_t i = 0; i < app->path_count; ++i) {
        char relative[ENTITY_PATH_MAX];
        if (is_model_file(app->paths[i]) &&
            scene_edit_relative_path(w->path, app->paths[i], relative, sizeof(relative))) {
            picker_offer(app, relative);
        }
    }
    if (ed->picker.count == 0) {
        app_show_message(app, "No models found to add");
        return;
    }
    ed->picker.open = true;
    ed->picker.first = 0;
    ed->picker.highlight = 0;
}

/* A frame of the picker, while it's open: the arrows and Enter, or a click,
 * choose; Esc or a click outside closes it. */
static void update_picker(App* app, const Controls* controls) {
    Editor* ed = &app->editor;
    Menu* m = &ed->picker;
    uint32_t w, h;
    window_framebuffer_size(app->renderer.window, &w, &h);
    MenuLayout layout = menu_layout(m, (float)w, (float)h);
    int32_t chosen = -1;
    if (controls->back || controls->add_entity) m->open = false;
    if (controls->menu_up) menu_move(m, &layout, -1);
    if (controls->menu_down) menu_move(m, &layout, 1);
    if (controls->menu_choose && m->highlight >= 0) chosen = m->highlight;
    if (controls->tapped && m->open) {
        int32_t hit = menu_hit(m, &layout, controls->tap_x, controls->tap_y);
        if (hit == MENU_OUTSIDE) m->open = false;
        else if (hit == MENU_MORE) menu_next_page(m, &layout);
        else chosen = hit;
    }
    if (chosen >= 0 && (uint32_t)chosen < m->count) {
        m->open = false;
        editor_add(app, ed->picker_paths[chosen]);
    }
    if (m->open) renderer_set_overlay_menu(&app->renderer, m);
}

/* Ctrl+S: the file's text brought in line with the list, through a
 * temporary file so a failed write can't leave half a scene. */
static void editor_save(App* app) {
    World* w = &app->scene_world;
    size_t size = 0;
    char* bytes = file_read_all(w->path, &size);
    char* text = bytes ? malloc(size + 1) : NULL; /* file_read_all's bytes end without a '\0' */
    if (!text) {
        free(bytes);
        app_show_message(app, "Couldn't read %s to save it", file_name(w->path));
        return;
    }
    memcpy(text, bytes, size);
    text[size] = '\0';
    free(bytes);
    uint32_t changed = 0;
    char* saved = scene_edit_text(text, &w->desc, &changed);
    free(text);
    if (!saved) {
        app_show_message(app, "%s changed on disk: not saved", file_name(w->path));
        return;
    }
    if (changed == 0) {
        app->editor.unsaved = false;
        app_show_message(app, "Nothing to save");
        free(saved);
        return;
    }
    char temp[WORLD_PATH_MAX + 8];
    snprintf(temp, sizeof(temp), "%s.tmp", w->path);
    FILE* f = fopen(temp, "wb");
    bool ok = f && fwrite(saved, 1, strlen(saved), f) == strlen(saved);
    if (f && fclose(f) != 0) ok = false;
    if (ok && rename(temp, w->path) != 0) ok = false;
    free(saved);
    if (!ok) {
        remove(temp);
        app_show_message(app, "Couldn't write %s", file_name(w->path));
        return;
    }
    /* The file's entities are now the list's, in its order. If that renumbers
     * them (some were added or deleted), the undo steps' copies of the list
     * no longer match the file: they go. */
    bool renumbered = w->desc.count != w->desc.file_count;
    for (uint32_t i = 0; i < w->desc.count; ++i) renumbered |= w->desc.entities[i].source != (int32_t)i;
    scene_edit_saved(&w->desc);
    if (renumbered) editor_forget_undo(&app->editor);
    world_saved(w); /* what's on disk is what's shown: no reload */
    app->editor.unsaved = false;
    app_show_message(app, "Saved %u entit%s to %s", changed, changed == 1 ? "y" : "ies", file_name(w->path));
    LOG_INFO("Scene editor: saved %u entit%s to %s", changed, changed == 1 ? "y" : "ies", w->path);
}

/* A frame of the editor. Returns true if it used the wheel (to turn or
 * scale what's selected), which then mustn't change the camera's speed too. */
static bool update_editor(App* app, const Controls* controls) {
    Editor* ed = &app->editor;
    bool playing = app->posed && is_play(app, app->animation);
    if (controls->toggle_editor) {
        if (ed->open) {
            editor_close(app);
        } else if (!app->has_scene) {
            app_show_message(app, "The editor changes a scene file's entities: open a .scene");
        } else if (playing) {
            app_show_message(app, "Leave play mode first (N)");
        } else {
            ed->open = true;
            ed->selected = -1;
            ed->dragging = false;
            ed->unsaved = false;
            ed->picker.open = false;
            LOG_INFO("Scene editor: open");
        }
    }
    if (!ed->open) return false;
    if (!app->has_scene || playing) { /* switched away, or into play mode */
        editor_close(app);
        return false;
    }
    World* w = &app->scene_world;
    if (ed->selected >= (int32_t)w->desc.count) ed->selected = -1; /* reloaded with fewer */
    if (ed->picker.open) {
        update_picker(app, controls);
        editor_draw_selection(app, fly_camera_forward(&app->camera), (float)app->renderer.swapchain.extent.width,
                              (float)app->renderer.swapchain.extent.height);
        return false;
    }
    if (controls->back) {
        if (ed->selected >= 0) ed->selected = -1;
        else {
            editor_close(app);
            return false;
        }
    }

    /* The ray under the cursor. */
    uint32_t width = app->renderer.swapchain.extent.width, height = app->renderer.swapchain.extent.height;
    if (width == 0 || height == 0) return false;
    Vec3 forward = fly_camera_forward(&app->camera);
    Vec3 o = app->camera.position;
    Vec3 d = scene_edit_pixel_ray(forward, app->camera.fov_y_radians, controls->pointer_x, controls->pointer_y,
                                  (float)width, (float)height);
    float grid = editor_grid(ed);

    if (controls->tapped) {
        float t;
        ed->selected = editor_pick(app, o, d, &t);
        if (ed->selected >= 0) {
            Entity* e = &w->desc.entities[ed->selected];
            editor_push_undo(app); /* undo goes back to how it was before this drag */
            ed->dragging = true;
            ed->vertical = controls->fast;
            ed->grab = vec3_add(o, vec3_scale(d, t));
            ed->start = entity_world_position(e);
            ed->grab_offset = vec3_sub(ed->start, ed->grab);
            /* Level, or upright and square to where the camera looks. */
            Vec3 flat = vec3(forward.x, 0.0f, forward.z);
            ed->plane_normal = ed->vertical && vec3_length(flat) > 1e-3f ? vec3_normalize(flat) : vec3(0, 1, 0);
        }
    }
    bool used_wheel = false;
    if (ed->dragging && controls->pointer_down && ed->selected >= 0) {
        Entity* e = &w->desc.entities[ed->selected];
        float t = scene_edit_ray_plane(o, d, ed->grab, ed->plane_normal);
        /* Not past the horizon: a ray nearly along the plane meets it far
         * away, and the entity would fly off. */
        if (t > 0.0f && t < 50.0f * vec3_length(vec3_sub(ed->grab, o)) + 1.0f) {
            Vec3 p = vec3_add(vec3_add(o, vec3_scale(d, t)), ed->grab_offset);
            /* On the grid, where it moves: the world's position, so things
             * line up whatever their parents. */
            if (ed->vertical) p = vec3(ed->start.x, scene_edit_snap(p.y, grid), ed->start.z);
            else p = vec3(scene_edit_snap(p.x, grid), p.y, scene_edit_snap(p.z, grid));
            e->position = scene_edit_to_parent(&w->desc, (uint32_t)ed->selected, p);
        }
        if (controls->speed_steps != 0.0f && !controls->command) {
            /* 15 degrees a notch, kept within -180..180; on the grid, the
             * turn itself lands on a multiple of 15. */
            float yaw = grid > 0.0f ? scene_edit_snap(e->rotation.x, 15.0f) : e->rotation.x;
            e->rotation.x = remainderf(yaw + 15.0f * controls->speed_steps, 360.0f);
            used_wheel = true;
        }
    }
    if (ed->dragging && !controls->pointer_down) {
        ed->dragging = false;
        /* A click that moved nothing leaves nothing to undo. */
        const EditorUndo* u = ed->undo_count > 0 ? &ed->undo[ed->undo_count - 1] : NULL;
        const Entity* e = &w->desc.entities[ed->selected];
        if (u && u->count == w->desc.count && memcmp(&u->entities[ed->selected].position, &e->position,
                                                       sizeof(Vec3)) == 0 &&
            memcmp(&u->entities[ed->selected].rotation, &e->rotation, sizeof(Vec3)) == 0) {
            free(ed->undo[--ed->undo_count].entities);
        } else {
            ed->unsaved = true;
        }
    }
    /* Ctrl+wheel: bigger or smaller by a tenth a notch. A run of notches
     * (less than a second apart) is one undo step. */
    if (controls->command && controls->speed_steps != 0.0f && ed->selected >= 0) {
        double now = window_time();
        if (now - ed->scaled_at > 1.0) editor_push_undo(app);
        ed->scaled_at = now;
        Entity* e = &w->desc.entities[ed->selected];
        e->scale = vec3_scale(e->scale, powf(1.1f, controls->speed_steps));
        ed->unsaved = true;
        used_wheel = true;
    }
    if (!ed->dragging) {
        if (controls->undo) editor_undo(app);
        if (controls->add_entity) editor_open_picker(app);
        if (controls->duplicate_entity && ed->selected >= 0) editor_duplicate(app);
        if (controls->delete_entity && ed->selected >= 0) editor_delete(app);
        if ((controls->duplicate_entity || controls->delete_entity) && ed->selected < 0 && !controls->undo) {
            app_show_message(app, "Click an entity first");
        }
    }
    if (controls->toggle_grid) {
        ed->grid = (ed->grid + 1) % ARRAY_COUNT(k_editor_grid);
        grid = editor_grid(ed);
        if (grid > 0.0f) app_show_message(app, "Grid: %g m, turns by 15 degrees", (double)grid);
        else app_show_message(app, "Grid off");
    }
    if (controls->save) editor_save(app);
    editor_draw_selection(app, forward, (float)width, (float)height);
    return used_wheel;
}

/* The editor's lines at the top left, every frame it's open (they replace
 * the stats overlay's). */
static void editor_overlay(App* app) {
    const Editor* ed = &app->editor;
    const World* w = &app->scene_world;
    char text[OVERLAY_TEXT_MAX];
    char grid[32] = "off";
    if (editor_grid(ed) > 0.0f) snprintf(grid, sizeof(grid), "%g m", (double)editor_grid(ed));
    snprintf(text, sizeof(text),
             "Scene editor: %.200s%s\n"
             "  click: select, drag: move (Shift: up and down), wheel while dragging: turn, Ctrl+wheel: scale\n"
             "  Insert or Ctrl+N: add, Ctrl+D: copy, Delete: delete, G: grid (%s)\n"
             "  Ctrl+Z: undo, Ctrl+S: save, right drag and WASD: look and fly, F2 or Esc: leave",
             file_name(w->path), ed->unsaved ? " (not saved)" : "", grid);
    if (ed->picker.open) append(text, sizeof(text), "\nAdd a model: arrows and Enter, or click (Esc: cancel)");
    if (ed->selected >= 0 && ed->selected < (int32_t)w->desc.count) {
        const Entity* e = &w->desc.entities[ed->selected];
        char name[ENTITY_NAME_MAX + 16];
        if (e->name[0]) snprintf(name, sizeof(name), "%s", e->name);
        else snprintf(name, sizeof(name), "entity %d", ed->selected + 1);
        append(text, sizeof(text), "\n%s: position %.3f %.3f %.3f, yaw %.1f", name, e->position.x, e->position.y,
               e->position.z, e->rotation.x);
        if (e->scale.x == e->scale.y && e->scale.x == e->scale.z) append(text, sizeof(text), ", scale %.3g", e->scale.x);
        else append(text, sizeof(text), ", scale %.3g %.3g %.3g", e->scale.x, e->scale.y, e->scale.z);
        if (e->parent >= 0) {
            const Entity* p = &w->desc.entities[e->parent];
            append(text, sizeof(text), " (in %s's space)", p->name[0] ? p->name : "its parent's");
        }
    }
    if (app->message[0] && window_time() < app->message_until) append(text, sizeof(text), "\n%s", app->message);
    renderer_set_overlay_text(&app->renderer, text);
}

bool app_frame(App* app, const Controls* controls) {
    Renderer* renderer = &app->renderer;
    Model* model = &app->model;
    double now = window_time();
    float dt = (float)(now - app->last_time);
    if (dt > 0.1f) dt = 0.1f; /* don't teleport after a hitch */
    /* The fog's patches drift their own size in 20 s (kept small: only the
     * fraction counts, as the noise repeats). */
    Vec3 wind = vec3_scale(vec3(0.9f, 0.15f, 0.4f), app->opts.fog_wind * dt / 20.0f);
    app->fog_drift = vec3_add(app->fog_drift, wind);
    app->fog_drift = vec3(app->fog_drift.x - floorf(app->fog_drift.x), app->fog_drift.y - floorf(app->fog_drift.y),
                          app->fog_drift.z - floorf(app->fog_drift.z));
    app->last_time = now;
    float t = (float)(now - app->start_time);

    reload_effect(app, now);
    if (app->has_scene && world_reload_if_changed(renderer, &app->scene_world, now)) {
        /* The file changed on disk: what the editor moved is gone, and its
         * undo steps may name other entities now. */
        editor_forget_undo(&app->editor);
        app->editor.unsaved = false;
        app->editor.dragging = false;
    }

    /* A switch asked for last frame, which said so on screen. */
    if (app->pending_model) {
        uint32_t index = app->pending_model - 1;
        app->pending_model = 0;
        app_show_model(app, index);
        now = app->last_time;
    }
    /* While the menu is open, it takes the taps and keys, and nothing moves.
     * A model it chose loads next frame, after the overlay says so. */
    uint32_t pending = app->pending_model;
    Controls quiet;
    if (update_menu(app, controls)) {
        quiet = (Controls){.open_path = controls->open_path};
        controls = &quiet;
    }
    renderer_set_overlay_menu(renderer, &app->menu);
    Controls edited;
    if (update_editor(app, controls)) {
        edited = *controls;
        edited.speed_steps = 0.0f; /* the wheel turned what's dragged, not the camera's speed */
        controls = &edited;
    }
    if (app->pending_model != pending && app->opts.stats) {
        update_overlay(app, app->overlay_fps, app->overlay_has_gpu_ms ? app->overlay_gpu_ms : NULL);
    }
    uint32_t requested = 0;
    if (controls->open_path) {
        requested = 1 + app_add_model_path(app, controls->open_path);
    } else if (controls->next_model && app->path_count > 0) {
        requested = 1 + (app->current + 1) % (app->path_count + 1);
    }
    if (requested) {
        app->pending_model = requested;
        if (app->opts.stats) update_overlay(app, app->overlay_fps, app->overlay_has_gpu_ms ? app->overlay_gpu_ms : NULL);
    }
    if (controls->next_quality) apply_quality(app, (Quality)((app->quality + 1) % QUALITY_COUNT));
    if (controls->toggle_fog) {
        app->fog = app->fog > 0.0f ? 0.0f : app->opts.fog > 0.0f ? app->opts.fog : 1.0f;
        LOG_INFO("Fog: %s", app->fog > 0.0f ? "on" : "off");
    }
    if (controls->toggle_taa) {
        renderer_set_taa(renderer, !renderer->use_taa);
        LOG_INFO("TAA: %s", renderer->use_taa ? "on" : "off");
    }
    if (controls->toggle_ssr) {
        renderer_set_ssr(renderer, !renderer->use_ssr);
        LOG_INFO("SSR: %s", renderer->use_ssr ? "on" : "off");
    }
    if (controls->toggle_probes) {
        app->probes = !app->probes;
        renderer->probes.batch = app->probes ? app_quality_preset(app->quality)->probe_batch : 0;
        LOG_INFO("Light probes: %s", app->probes ? "on" : "off");
    }
    if (app->posed && controls->next_animation && model->animation_count > 0) {
        /* Cross-fade from the current motion (which keeps playing
         * meanwhile) into the next one. */
        app->fade_from = app->animation;
        app->fade_from_time = app->anim_time;
        app->fade = 0.0f;
        int32_t motions = (int32_t)model->animation_count + (app->blend_a >= 0 ? 1 : 0) + (app->has_gaits ? 1 : 0);
        app->animation = (app->animation + 1) % motions;
        app->anim_time = 0.0f;
        if (is_play(app, app->animation)) {
            app->follow_distance = 0.0f; /* the camera comes round */
            LOG_INFO("Play mode: %s", app->opts.play_hint ? app->opts.play_hint : "");
        } else if (is_blend(app, app->animation)) {
            app->blend_clock = 0.0f; /* start the sweep from all a */
            LOG_INFO("Playing a blend of '%s' and '%s'", model->animations[app->blend_a].name,
                     model->animations[app->blend_b].name);
        } else {
            LOG_INFO("Playing animation %d: '%s'", app->animation, model->animations[app->animation].name);
        }
    }
    /* In play mode the controls move the character, and the camera follows;
     * otherwise they fly the camera (from wherever play mode left it). */
    if (level_shown(app)) animate_level(app, dt * app->opts.anim_speed);
    if (app->has_scene) world_update(&app->scene_world, dt * app->opts.anim_speed);
    if (app->posed && is_play(app, app->animation)) play_update(app, controls, dt);
    else fly_camera_update(&app->camera, controls, dt);
    if (level_shown(app)) update_npcs(app, dt);
    if (app->posed) {
        /* The blend weight sweeps from all a to all b and back over 10 s,
         * like a character speeding up to a run and slowing down again. */
        float step = dt * app->opts.anim_speed;
        if (app->blend_a >= 0 && app->opts.blend_weight < 0.0f) {
            app->blend_clock += step;
            app->blend_weight = 0.5f - 0.5f * cosf(2.0f * VM_PI * app->blend_clock / BLEND_SWEEP_SECONDS);
        }
        AnimationLayer layers[8]; /* fading from the blend (2) to play (5), and the additive layer */
        uint32_t n = 0;
        if (app->fade < 1.0f) {
            n += motion_layers(app, app->fade_from, app->fade_from_time, 1.0f, layers + n);
            n += motion_layers(app, app->animation, app->anim_time, app->fade, layers + n);
            motion_advance(app, app->fade_from, step, &app->fade_from_time);
            app->fade += dt / CROSS_FADE_SECONDS;
        } else {
            n += motion_layers(app, app->animation, app->anim_time, 1.0f, layers + n);
        }
        motion_advance(app, app->animation, step, &app->anim_time);
        if (app->additive >= 0) {
            layers[n++] = (AnimationLayer){.animation = app->additive,
                                           .time = app->additive_time,
                                           .weight = 1.0f,
                                           .mode = ANIMATION_LAYER_ADDITIVE,
                                           .node_mask = app->additive_mask};
            app->additive_time += step;
        }
        /* Cycles with root motion stay in place while the character moves. */
        bool pinned = app->gaits.root_node >= 0 &&
                      (is_play(app, app->animation) || (app->fade < 1.0f && is_play(app, app->fade_from)));
        app->pose.pin_node = pinned ? app->gaits.root_node : -1;
        app->pose.pin_x = app->pin_x;
        app->pose.pin_z = app->pin_z;
        model_pose_layers(model, &app->pose, layers, n);
        if (app->leg_count > 0) place_feet(app, dt);
    }
    Camera view = fly_camera_to_camera(&app->camera);

    /* Ambient occlusion and bloom are switched off through the lighting. */
    Lighting lighting = app->lighting;
    const QualityPreset* preset = app_quality_preset(app->quality);
    if (!preset->ssao && !renderer->show_ao) lighting.ao_radius = 0.0f;
    if (!preset->bloom) lighting.bloom_strength = 0.0f;
    /* The fog's amount is relative to the shadow distance, which fits the
     * scene: the same amount looks about as thick in a room as in a valley. */
    lighting.fog_density = lighting.shadow_distance > 0.0f ? app->fog / lighting.shadow_distance : 0.0f;
    lighting.fog_anisotropy = app->opts.fog_anisotropy;
    lighting.fog_base = app->fog_ground;
    lighting.fog_falloff = app->opts.fog_height * app->fog_scene_height;
    /* Patches a quarter of the fog's reach across, drifting mostly
     * sideways and a little upwards: moving through the 3D noise, not just
     * across it, makes the patches change shape as they go. */
    lighting.fog_noise = app->opts.fog_noise;
    lighting.fog_noise_size = 1.0f * (lighting.shadow_distance > 0.0f ? lighting.shadow_distance : 40.0f);
    lighting.fog_wind = vec3_scale(app->fog_drift, lighting.fog_noise_size);
    if (!renderer_begin_frame(renderer, &view, &lighting)) return false;
    if (app->posed) renderer_draw_model_posed(renderer, model, &app->pose, app->model_transform);
    else if (app->has_model) renderer_draw_model(renderer, model, mat4_identity());
    if (level_shown(app)) draw_npcs(app);
    if (app->has_floor) renderer_draw_model(renderer, &app->floor, app->floor_transform);
    else if (!app->has_model && !app->has_scene) demo_scene_draw(renderer, &app->demo, t);
    if (app->has_scene) world_draw(renderer, &app->scene_world);
    if (level_shown(app)) {
        if (app->level_animated) renderer_draw_model_posed(renderer, &app->level, &app->level_pose, mat4_identity());
        else renderer_draw_model(renderer, &app->level, mat4_identity());
    }
    if (app->has_smoke) renderer_draw_particles(renderer, &app->smoke);
    if (app->effect_placed) effect_instance_draw(renderer, &app->effect_instance);
    draw_swarm(app, t);
    if (app->editor.open) editor_overlay(app);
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
        app->overlay_fps = fps;
        app->overlay_has_gpu_ms = has_gpu_times;
        if (has_gpu_times) memcpy(app->overlay_gpu_ms, gpu_ms, sizeof(gpu_ms));
        if (app->opts.stats) update_overlay(app, fps, has_gpu_times ? gpu_ms : NULL);
        if (has_gpu_times && app->adaptive.target_ms > 0.0f) {
            /* Probe baking is left out: it only lasts a few seconds after a
             * load, and its cost doesn't depend on the render scale. */
            float measured = gpu_total - gpu_ms[GPU_TIMER_PROBES];
            uint32_t before = app->adaptive.percent;
            float scale = adaptive_resolution_update(&app->adaptive, measured);
            if (app->adaptive.percent != before) {
                LOG_INFO("Adaptive resolution: %.0f%% -> %.0f%% (GPU %.1f ms, target %.1f)",
                         renderer->render_scale * 100.0f,
                         scale * 100.0f, measured, app->adaptive.target_ms);
                renderer_set_render_scale(renderer, scale);
            }
        }
        app->status_timer = now;
        app->status_frames = 0;
    }
    return true;
}

void app_shutdown(App* app) {
    Renderer* renderer = &app->renderer;
    scene_unload(app);
    if (app->floor_created) model_destroy(renderer, &app->floor);
    unload_level(app);
    for (uint32_t i = 0; i < app->path_count; ++i) free(app->paths[i]);
    free(app->paths);
    renderer_shutdown(renderer);
    LOG_INFO("Rendered %ld frames", app->frame_count);
}
