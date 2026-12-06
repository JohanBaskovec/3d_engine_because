#ifndef ENGINE_ENTITY_H
#define ENGINE_ENTITY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "math/vmath.h"
#include "render/light.h"

/*
 * Entities: a scene as a list of things placed in the world, each with a
 * transform and some optional parts (a model, a light, an effect), read from
 * a text file so a scene is composed without code:
 *
 *   [scene]
 *   camera = 0 1.6 6 0 -5         # x y z yaw pitch (degrees, as --camera)
 *   sun = 0.4 1 0.6               # direction towards the sun
 *   sun_intensity = 3.5
 *   floor = true
 *   night = false
 *   level = level.glb             # a level to walk through (as --level), with
 *   character = ../assets/models/Fox.glb  # the model play mode walks in it,
 *   spawn = 0 0 0 90              # standing there (x y z, heading in degrees),
 *   character_height = 0.6        # scaled to this height (default: --character-height)
 *   play = true                   # starting in play mode
 *   npcs = 4                      # and copies of it walking around by themselves
 *
 *   [entity]
 *   name = table                  # for children to name as their parent
 *   model = ../assets/models/Box.glb  # relative to the scene file
 *   position = 0 0 0
 *   rotation = 30 0 0             # yaw, pitch, roll in degrees
 *   scale = 1                     # one number, or x y z
 *   spin = 20                     # degrees a second about its own up axis
 *
 *   [entity]
 *   name = lamp
 *   parent = table                # placed in the table's space, moved with it
 *   position = 0 1 0
 *   light = point                 # or spot (shining along its -Z)
 *   color = 1 0.8 0.6
 *   intensity = 10
 *   range = 0                     # 0: as far as it matters
 *   cone = 20 30                  # spot: inner and outer angle, degrees
 *   shadow = true
 *   effect = ../effects/campfire.effect   # scaled by the entity's scale
 *   animation = Walk              # a model's animation: index or part of its name
 *   anim_speed = 1
 *
 * A parent must come before its children in the file, so going through the
 * list in order always finds a parent's world matrix already worked out.
 */

#define ENTITY_NAME_MAX 64
#define ENTITY_PATH_MAX 256
#define ENTITIES_MAX 256

typedef struct Entity {
    char name[ENTITY_NAME_MAX];
    int32_t parent; /* index of an earlier entity, -1 = the world */
    /* Where it is in its parent's space: translated, then turned (yaw about
     * Y, then pitch about X, then roll about Z), then scaled. */
    Vec3 position;
    Vec3 rotation; /* degrees: yaw, pitch, roll */
    Vec3 scale;
    float spin;    /* degrees a second added to yaw */

    char model[ENTITY_PATH_MAX];      /* "" = none; as written in the file */
    char animation[ENTITY_NAME_MAX];  /* "" = the first one, "none" = none, a number, or part of a name */
    float anim_speed;

    bool has_light;
    Light light; /* its position and direction are the entity's (see entity_light) */

    char effect[ENTITY_PATH_MAX]; /* "" = none */

    /* Which [entity] of the file it was read from (0 for the first), or -1
     * for one the scene editor added since: what saving matches it with. */
    int32_t source;

    /* While the scene runs. */
    float spun;  /* degrees turned by spin so far */
    Mat4 world;  /* entity_update_transforms */
} Entity;

typedef struct SceneDesc {
    Entity* entities; /* malloc'd, room for ENTITIES_MAX */
    uint32_t count;
    uint32_t file_count; /* [entity] sections in the file when it was read (see Entity.source) */
    bool has_camera;
    float camera[5]; /* x y z yaw pitch (degrees) */
    bool has_sun;
    Vec3 sun;
    float sun_intensity; /* < 0: the usual */
    bool floor;
    bool night;
    /* Play mode in the scene: a level and a character (paths as written, ""
     * = none), where the character starts, how tall it is (0 = the
     * command line's) and whether play mode starts at once. */
    char level[ENTITY_PATH_MAX];
    char character[ENTITY_PATH_MAX];
    bool has_spawn;
    Vec3 spawn;
    float spawn_heading; /* degrees */
    float character_height;
    bool play;
    uint32_t npcs; /* copies of the character that wander the level by themselves (npc.h) */
} SceneDesc;

/* An entity as an [entity] section with nothing in it reads: at its
 * parent's origin, unturned, scale 1, no parts (source -1). */
Entity entity_default(void);
/* Reads a scene from its text. False, with what's wrong and on which line in
 * `error`, if it can't (nothing to free then). */
bool scene_desc_parse(const char* text, SceneDesc* out, char* error, size_t error_size);
void scene_desc_free(SceneDesc* desc);

/* A path written in the scene file, as the program opens it: relative ones
 * are relative to the scene file's folder, not to where the program
 * started, with "folder/.." folded away. */
void scene_resolve_path(const char* scene_path, const char* path, char* out, size_t size);

/* The entity's matrix in its parent's space. */
Mat4 entity_local_matrix(const Entity* e);
/* Moves spinning entities on by `dt` seconds, then works out every world
 * matrix, parents first: world = parent's world x local. */
void entity_update_transforms(SceneDesc* desc, float dt);
/* The entity's light, where the entity is: at its world position, a spot
 * shining along its world -Z. */
Light entity_light(const Entity* e);
/* How big the entity is in the world, along its X axis: an effect's scale. */
float entity_world_scale(const Entity* e);

#endif
