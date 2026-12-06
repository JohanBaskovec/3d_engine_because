#ifndef ENGINE_WORLD_H
#define ENGINE_WORLD_H

#include <stdbool.h>
#include <stdint.h>

#include "render/animation.h"
#include "render/model.h"
#include "render/renderer.h"
#include "scene/effect_instance.h"
#include "scene/entity.h"

/*
 * A scene file (entity.h) brought to life: its models loaded once each,
 * however many entities show them, a pose per animated entity, its lights
 * and effects, moved and drawn every frame. The file is reloaded when it, or
 * an effect file it names, is saved: models already loaded are kept, so
 * moving a lamp or adding a second copy of a chair takes a moment.
 */

#define WORLD_PATH_MAX 1024

typedef struct WorldModel {
    char path[WORLD_PATH_MAX]; /* resolved: relative to the working folder, or absolute */
    Model model;
} WorldModel;

/* What an entity has while the scene runs. */
typedef struct WorldEntity {
    int32_t model;    /* index in World.models, -1 = none */
    bool posed;       /* the model is skinned, morphed or animated: drawn in `pose` */
    ModelPose pose;
    int32_t animation; /* -1 = rest pose */
    float time;        /* seconds into the animation */
    EffectInstance* effect; /* malloc'd (an instance mustn't move); NULL = none */
} WorldEntity;

typedef struct World {
    char path[WORLD_PATH_MAX];
    SceneDesc desc;
    WorldEntity* entities;        /* desc.count of them */
    WorldModel* models;           /* ENTITIES_MAX slots, so a Model never moves */
    uint32_t model_count;
    Vec3 bounds_min, bounds_max;  /* around every model, as placed at load */
    int64_t stamp;                /* the files' modification times, combined */
    double checked;               /* when hot reload last looked */
} World;

/* Loads a scene file and everything it names. False (and logs why) if the
 * file can't be read; a model or effect that can't be is left out. */
bool world_load(Renderer* r, const char* path, World* out);
/* Only once the GPU is done with it. */
void world_destroy(Renderer* r, World* world);

/* Spins, animates and moves everything on by `dt` seconds. */
void world_update(World* world, float dt);
/* Queues the models, lights and effects. */
void world_draw(Renderer* r, World* world);

/* Hot reload: once a second, looks whether the files changed, and if the
 * scene still reads well, waits for the GPU and swaps it in, keeping the
 * camera and the models already loaded. True if it did. */
bool world_reload_if_changed(Renderer* r, World* world, double now);
/* The scene editor's add, copy, delete and undo: these entities (copied)
 * in place of the world's, the file's [scene] settings kept. Waits for the
 * GPU, then works as a reload does: models still used stay loaded, new ones
 * load, and entities keep their animation's time by name. */
void world_set_entities(Renderer* r, World* world, const Entity* entities, uint32_t count);
/* After the app wrote the scene file itself (the editor's save): what it
 * wrote is what the world already shows, so hot reload needn't load it. */
void world_saved(World* world);

#endif
