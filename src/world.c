#include "world.h"

#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/file.h"
#include "core/log.h"
#include "render/gltf_loader.h"

static void resolve(const char* scene_path, const char* path, char* out, size_t size) {
    scene_resolve_path(scene_path, path, out, size);
}

/* The scene file's and its effect files' modification times, mixed into one
 * number that changes when any of them does. */
static int64_t files_stamp(const char* path, const SceneDesc* desc) {
    int64_t stamp = file_modified_time(path);
    for (uint32_t i = 0; i < desc->count; ++i) {
        if (!desc->entities[i].effect[0]) continue;
        char effect[WORLD_PATH_MAX];
        resolve(path, desc->entities[i].effect, effect, sizeof(effect));
        stamp = stamp * 31 + file_modified_time(effect);
    }
    return stamp;
}

/* Models loaded (slots can be empty after a reload). */
static uint32_t models_loaded(const World* world) {
    uint32_t n = 0;
    for (uint32_t m = 0; m < world->model_count; ++m) n += world->models[m].path[0] != '\0';
    return n;
}

static bool read_scene(const char* path, SceneDesc* out) {
    size_t size = 0;
    char* bytes = file_read_all(path, &size);
    if (!bytes) {
        LOG_WARN("Could not read the scene %s", path);
        return false;
    }
    char* text = malloc(size + 1);
    if (!text) {
        free(bytes);
        return false;
    }
    memcpy(text, bytes, size);
    text[size] = '\0';
    free(bytes);
    char error[256];
    bool ok = scene_desc_parse(text, out, error, sizeof(error));
    free(text);
    if (!ok) LOG_WARN("%s: %s", path, error);
    return ok;
}

/* Which animation an entity plays: "" the first, "none" none, a number, or
 * the first whose name contains the text. */
static int32_t pick_animation(const Model* model, const Entity* e) {
    const char* name = e->animation;
    if (model->animation_count == 0 || strcmp(name, "none") == 0) return -1;
    if (!name[0]) return 0;
    if (isdigit((unsigned char)name[0])) {
        long i = strtol(name, NULL, 10);
        return i < (long)model->animation_count ? (int32_t)i : -1;
    }
    int32_t found = model_find_animation(model, name);
    if (found < 0) LOG_WARN("Scene: '%s' has no animation called %s", e->name, name);
    return found;
}

/* The entity's models, poses and effects; the models from `world->models`,
 * loading those it doesn't have yet. */
static void set_up_entities(Renderer* r, World* world) {
    world->entities = calloc(world->desc.count ? world->desc.count : 1, sizeof(WorldEntity));
    if (!world->entities) FATAL("Out of memory");
    for (uint32_t i = 0; i < world->desc.count; ++i) {
        const Entity* e = &world->desc.entities[i];
        WorldEntity* we = &world->entities[i];
        we->model = -1;
        we->animation = -1;
        if (e->model[0]) {
            char path[WORLD_PATH_MAX];
            resolve(world->path, e->model, path, sizeof(path));
            uint32_t free_slot = world->model_count;
            for (uint32_t m = 0; m < world->model_count && we->model < 0; ++m) {
                if (strcmp(world->models[m].path, path) == 0) we->model = (int32_t)m;
                if (!world->models[m].path[0] && free_slot == world->model_count) free_slot = m;
            }
            if (we->model < 0) {
                WorldModel* wm = &world->models[free_slot];
                if (gltf_load(r, path, &wm->model)) {
                    snprintf(wm->path, sizeof(wm->path), "%s", path);
                    we->model = (int32_t)free_slot;
                    if (free_slot == world->model_count) ++world->model_count;
                } else {
                    LOG_WARN("Scene: '%s' left out, its model didn't load", e->name);
                }
            }
        }
        if (we->model >= 0) {
            const Model* model = &world->models[we->model].model;
            we->posed = model->skin_count > 0 || model->animation_count > 0 || model->weight_count > 0;
            if (we->posed) {
                model_pose_init(model, &we->pose);
                we->animation = pick_animation(model, e);
                model_pose_update(model, &we->pose, we->animation, 0.0f);
            }
        }
        if (e->effect[0]) {
            char path[WORLD_PATH_MAX];
            resolve(world->path, e->effect, path, sizeof(path));
            Effect effect;
            if (effect_read_file(path, &effect)) {
                we->effect = malloc(sizeof(EffectInstance));
                if (!we->effect) FATAL("Out of memory");
                /* Placed for real by world_update, once the transforms are known. */
                effect_instance_create(r, &effect, path, vec3(0.0f, 0.0f, 0.0f), 1.0f, we->effect);
            }
        }
    }
}

static void tear_down_entities(Renderer* r, World* world) {
    for (uint32_t i = 0; i < world->desc.count; ++i) {
        WorldEntity* we = &world->entities[i];
        if (we->posed) model_pose_free(&we->pose);
        if (we->effect) {
            effect_instance_destroy(r, we->effect);
            free(we->effect);
        }
    }
    free(world->entities);
    world->entities = NULL;
}

/* The box around every model as placed now (posed ones in their pose). */
static void measure(World* world) {
    Vec3 lo = vec3(FLT_MAX, FLT_MAX, FLT_MAX), hi = vec3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
    for (uint32_t i = 0; i < world->desc.count; ++i) {
        const Entity* e = &world->desc.entities[i];
        const WorldEntity* we = &world->entities[i];
        Vec3 a, b;
        if (we->model >= 0) {
            const Model* model = &world->models[we->model].model;
            a = we->posed ? we->pose.bounds_min : model->bounds_min;
            b = we->posed ? we->pose.bounds_max : model->bounds_max;
        } else {
            /* A light or an effect: a metre around it, so it's in view. */
            a = vec3(-0.5f, -0.5f, -0.5f);
            b = vec3(0.5f, 0.5f, 0.5f);
        }
        for (int c = 0; c < 8; ++c) {
            Vec4 p = vec4((c & 1) ? b.x : a.x, (c & 2) ? b.y : a.y, (c & 4) ? b.z : a.z, 1.0f);
            Vec4 w = mat4_mul_vec4(e->world, p);
            lo = vec3(fminf(lo.x, w.x), fminf(lo.y, w.y), fminf(lo.z, w.z));
            hi = vec3(fmaxf(hi.x, w.x), fmaxf(hi.y, w.y), fmaxf(hi.z, w.z));
        }
    }
    if (world->desc.count == 0) lo = hi = vec3(0.0f, 0.0f, 0.0f); /* only a level and a character */
    world->bounds_min = lo;
    world->bounds_max = hi;
}

bool world_load(Renderer* r, const char* path, World* out) {
    memset(out, 0, sizeof(*out));
    snprintf(out->path, sizeof(out->path), "%s", path);
    if (!read_scene(path, &out->desc)) return false;
    out->models = calloc(ENTITIES_MAX, sizeof(WorldModel));
    if (!out->models) FATAL("Out of memory");
    set_up_entities(r, out);
    world_update(out, 0.0f);
    measure(out);
    out->stamp = files_stamp(path, &out->desc);
    LOG_INFO("Scene %s: %u entities, %u models", path, out->desc.count, models_loaded(out));
    return true;
}

void world_destroy(Renderer* r, World* world) {
    tear_down_entities(r, world);
    for (uint32_t m = 0; m < world->model_count; ++m) {
        if (world->models[m].path[0]) model_destroy(r, &world->models[m].model);
    }
    free(world->models);
    scene_desc_free(&world->desc);
    memset(world, 0, sizeof(*world));
}

void world_update(World* world, float dt) {
    entity_update_transforms(&world->desc, dt);
    for (uint32_t i = 0; i < world->desc.count; ++i) {
        const Entity* e = &world->desc.entities[i];
        WorldEntity* we = &world->entities[i];
        if (we->posed && we->animation >= 0) {
            we->time += dt * e->anim_speed;
            model_pose_update(&world->models[we->model].model, &we->pose, we->animation, we->time);
        }
        if (we->effect) {
            Vec3 at = vec3(MAT4_AT(e->world, 0, 3), MAT4_AT(e->world, 1, 3), MAT4_AT(e->world, 2, 3));
            effect_instance_move(we->effect, at, entity_world_scale(e));
        }
    }
}

void world_draw(Renderer* r, World* world) {
    for (uint32_t i = 0; i < world->desc.count; ++i) {
        const Entity* e = &world->desc.entities[i];
        WorldEntity* we = &world->entities[i];
        if (we->model >= 0) {
            const Model* model = &world->models[we->model].model;
            if (we->posed) renderer_draw_model_posed(r, model, &we->pose, e->world);
            else renderer_draw_model(r, model, e->world);
        }
        if (e->has_light) {
            Light light = entity_light(e);
            renderer_draw_light(r, &light);
        }
        if (we->effect) effect_instance_draw(r, we->effect);
    }
}

/* Swaps in a new list of entities (taking `desc`), waiting for the GPU
 * first: models it still shows stay loaded, and entities that keep their
 * name keep where their spin and animation were, so the scene doesn't jump
 * back to its start. */
static void replace_entities(Renderer* r, World* world, SceneDesc desc) {
    vkDeviceWaitIdle(r->ctx.device); /* frames in flight may still draw the old one */
    float* times = calloc(desc.count ? desc.count : 1, sizeof(float));
    for (uint32_t i = 0; i < desc.count; ++i) {
        for (uint32_t j = 0; j < world->desc.count; ++j) {
            if (desc.entities[i].name[0] && strcmp(desc.entities[i].name, world->desc.entities[j].name) == 0) {
                desc.entities[i].spun = world->desc.entities[j].spun;
                if (times) times[i] = world->entities[j].time;
            }
        }
    }
    tear_down_entities(r, world);

    /* Models the new scene still shows stay loaded; the others go, leaving
     * their slot empty for the next new one (a Model never moves: the
     * renderer matches draws with last frame's by its address, for TAA). */
    for (uint32_t m = 0; m < world->model_count; ++m) {
        if (!world->models[m].path[0]) continue;
        bool used = false;
        for (uint32_t i = 0; i < desc.count && !used; ++i) {
            char path[WORLD_PATH_MAX];
            resolve(world->path, desc.entities[i].model, path, sizeof(path));
            used = desc.entities[i].model[0] && strcmp(path, world->models[m].path) == 0;
        }
        if (!used) {
            model_destroy(r, &world->models[m].model);
            world->models[m].path[0] = '\0';
        }
    }
    scene_desc_free(&world->desc);
    world->desc = desc;
    set_up_entities(r, world);
    for (uint32_t i = 0; times && i < desc.count; ++i) world->entities[i].time = times[i];
    free(times);
    world_update(world, 0.0f);
}

bool world_reload_if_changed(Renderer* r, World* world, double now) {
    if (now - world->checked < 1.0) return false;
    world->checked = now;
    int64_t stamp = files_stamp(world->path, &world->desc);
    if (stamp == world->stamp) return false;
    world->stamp = stamp;
    SceneDesc desc;
    if (!read_scene(world->path, &desc)) return false; /* the old scene stays */
    replace_entities(r, world, desc);
    world->stamp = files_stamp(world->path, &world->desc);
    LOG_INFO("Scene reloaded: %u entities, %u models", world->desc.count, models_loaded(world));
    return true;
}

void world_set_entities(Renderer* r, World* world, const Entity* entities, uint32_t count) {
    SceneDesc desc = world->desc; /* the [scene] settings, and what the file had */
    desc.entities = malloc(sizeof(Entity) * ENTITIES_MAX);
    if (!desc.entities) FATAL("Out of memory");
    desc.count = count < ENTITIES_MAX ? count : ENTITIES_MAX;
    memcpy(desc.entities, entities, sizeof(Entity) * desc.count);
    replace_entities(r, world, desc);
    /* An effect added or taken away changes the files watched, not the
     * files: that's no reason to reload. */
    world->stamp = files_stamp(world->path, &world->desc);
}

void world_saved(World* world) { world->stamp = files_stamp(world->path, &world->desc); }
