#ifndef ENGINE_CHARACTER_H
#define ENGINE_CHARACTER_H

#include <stdbool.h>

#include "math/vmath.h"
#include "render/animation.h"
#include "scene/collision.h"

/*
 * A character the player walks around: it speeds up and slows down
 * smoothly, turns towards where it's pushed, and blends idle, walk and run
 * by its speed so its feet keep up with the ground.
 *
 * Its gaits are measured from the animations (animation_measure_gait): a
 * walk cycle that covers 1.2 m/s should play at normal speed when the
 * character moves at 1.2 m/s. Between the walk's and the run's speeds, the
 * two blend in step (animation_sync_advance), and the blend covers the
 * ground at about the mix of their speeds. Below the walk's speed, the walk
 * fades into the idle animation; above the run's, the run plays faster.
 *
 * World units: the model is drawn at `character_transform`, scaled by
 * `scale`, so speeds are in model units times scale per second (the gaits'
 * speeds are scaled to match).
 *
 * In a level (a CollisionMesh), it walks on the level's floors and is
 * stopped by its walls (collision_move_character); without one, it stays
 * inside a box.
 */
typedef struct CharacterGaits {
    int32_t idle, walk, run; /* animations; idle may be -1 (the rest pose) */
    float walk_speed, run_speed;
    int32_t root_node;       /* pinned when the cycles move themselves forward (root motion), else -1 */
} CharacterGaits;

typedef struct Character {
    Vec3 position;     /* on the floor, where the model's origin goes */
    float heading;     /* radians; the model faces (sin, 0, cos): 0 = +Z, its glTF forward */
    float speed;       /* units per second, along the heading */
    float phase;       /* through the walk and run cycles, 0..1 (they play in step) */
    float idle_time;   /* seconds into the idle animation */
    float scale;       /* the model's size in the world (0 is taken as 1) */
    float vertical_speed; /* falling, in a level: units per second, negative downwards */
    bool on_ground;
} Character;

/* Finds idle, walk and run animations by name ("walk", "run", and "idle",
 * "survey" or "stand") and measures the walk and run. False if there is no
 * walk and run pair. */
bool character_find_gaits(const Model* model, CharacterGaits* out);

/* Where the character can go: through a level, or inside a box. */
typedef struct CharacterBounds {
    CollisionMesh* level; /* NULL: the box */
    CharacterShape shape; /* its body, in the level */
    Vec3 lo, hi;          /* the box (x and z) */
} CharacterBounds;

/* Steps the character by dt seconds. `input` is the stick or keys: x to
 * the right, y forward, relative to a camera looking along camera_yaw
 * (0 = down -Z), length up to 1. `target_speed` is the speed asked for at
 * full push. */
void character_update(Character* c, const CharacterGaits* gaits, const Model* model, Vec2 input, float target_speed,
                      float camera_yaw, float dt, CharacterBounds* bounds);

/* The character's animation now: up to three MIX shares (idle, walk, run),
 * which sum to 1, for animation_mix_weights. Returns how many. */
uint32_t character_shares(const Character* c, const CharacterGaits* gaits, const Model* model, int32_t* animations,
                          float* times, float* shares);

/* Where the model is drawn: at the position, turned to the heading, scaled. */
Mat4 character_transform(const Character* c);

#endif
