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
 * In a level (a CollisionWorld), it walks on the level's floors and is
 * stopped by its walls (collision_move_character), and rides its moving
 * platforms; without one, it stays inside a box.
 *
 * It jumps (character_jump), with two forgiving touches games use: a press
 * a moment before landing still counts when it lands (the jump buffer), and
 * so does one a moment after running off a ledge ("coyote time", after the
 * cartoon coyote who only falls once he notices). In the air it keeps its
 * momentum and steers only a little.
 *
 * Actions: clips the model may have besides its cycles, played once over
 * them when the character's state changes: starting off, stopping, turning
 * on the spot, jumping, falling and landing (found by name, see
 * character_find_gaits). Each fades in and out, and a model without them
 * plays its cycles as before. Whatever the clips, the body leans into turns
 * as a runner does, and a landing gives a dip (a spring) that the legs
 * absorb in a level (foot IK).
 */
typedef enum CharacterAction {
    CHARACTER_ACTION_NONE, /* just the cycles */
    CHARACTER_ACTION_START,
    CHARACTER_ACTION_STOP,
    CHARACTER_ACTION_TURN_LEFT,
    CHARACTER_ACTION_TURN_RIGHT,
    CHARACTER_ACTION_JUMP,
    CHARACTER_ACTION_FALL,
    CHARACTER_ACTION_LAND,
    CHARACTER_ACTION_COUNT,
} CharacterAction;

typedef struct CharacterGaits {
    int32_t idle, walk, run; /* animations; idle may be -1 (the rest pose) */
    float walk_speed, run_speed;
    int32_t root_node;       /* pinned when the cycles move themselves forward (root motion), else -1 */
    /* Each action's clip, or -1 (none: the action changes nothing on screen
     * but the procedural lean and dip). Index CHARACTER_ACTION_NONE is unused. */
    int32_t actions[CHARACTER_ACTION_COUNT];
} CharacterGaits;

/* An action's clip as it plays: fading in, held, then fading out. */
typedef struct CharacterClip {
    int32_t animation; /* -1: none */
    float time;        /* seconds into it */
    float weight;      /* how much of the pose it has, 0..1 */
    bool loop;         /* falling loops; the others play once */
    bool hold;         /* played once, then held on its last frame until it ends (a jump, in the air) */
    bool active;       /* false: fading out */
} CharacterClip;

#define CHARACTER_MAX_SHARES 5 /* idle, walk, run, and two clips (one fading in, one out) */

typedef struct Character {
    Vec3 position;     /* on the floor, where the model's origin goes */
    float heading;     /* radians; the model faces (sin, 0, cos): 0 = +Z, its glTF forward */
    float speed;       /* units per second, along the heading */
    float phase;       /* through the walk and run cycles, 0..1 (they play in step) */
    float idle_time;   /* seconds into the idle animation */
    float scale;       /* the model's size in the world (0 is taken as 1) */
    float vertical_speed; /* units per second: negative falling, positive jumping */
    bool on_ground;
    int32_t ground_body;  /* in a level, the moving body it stands on, or -1 */
    Vec3 carry_velocity;  /* how fast what it stands on moves it; kept through a jump off it */
    float jump_buffer;    /* seconds a jump press still waits for the ground */
    float coyote;         /* seconds it can still jump after leaving the ground */
    float air_time;       /* seconds since it left the ground (0 on it) */
    CharacterAction action;
    CharacterClip clips[2]; /* the action's clip, and the one before it fading out */
    float lean;            /* radians, into the turn (+ = towards the model's +X) */
    float dip, dip_speed;  /* the landing's dip: units below the ground, and how fast it springs back */
} Character;

/* Finds idle, walk and run animations by name ("walk", "run", and "idle",
 * "survey" or "stand") and measures the walk and run. False if there is no
 * walk and run pair. The actions' clips are found by name too: "start",
 * "stop", "turn" with "left" or "right", "jump", "fall", "land". */
bool character_find_gaits(const Model* model, CharacterGaits* out);

/* Where the character can go: through a level, or inside a box. */
typedef struct CharacterBounds {
    CollisionWorld* world; /* the level; NULL: the box */
    CharacterShape shape;  /* its body (the box only uses gravity and height) */
    Vec3 lo, hi;           /* the box (x and z; lo.y is its floor) */
    float jump_height;     /* how high a jump lifts the feet (0: it can't jump) */
} CharacterBounds;

/* The name of an action, for the overlay ("none", "start", ...). */
const char* character_action_name(CharacterAction action);

/* The animation named for this action, by the names above; -1 if none. */
int32_t character_find_action(const Model* model, CharacterAction action);

/* The player pressed jump: it jumps at the next character_update that finds
 * it on the ground (or just off it), if that comes soon enough. */
void character_jump(Character* c);

/* Steps the character by dt seconds. `input` is the stick or keys: x to
 * the right, y forward, relative to a camera looking along camera_yaw
 * (0 = down -Z), length up to 1. `target_speed` is the speed asked for at
 * full push. */
void character_update(Character* c, const CharacterGaits* gaits, const Model* model, Vec2 input, float target_speed,
                      float camera_yaw, float dt, CharacterBounds* bounds);

/* The character's animation now: up to CHARACTER_MAX_SHARES MIX shares
 * (idle, walk, run, then the action clips playing), which sum to 1, for
 * animation_mix_weights. Returns how many. */
uint32_t character_shares(const Character* c, const CharacterGaits* gaits, const Model* model, int32_t* animations,
                          float* times, float* shares);

/* Where the model is drawn: at the position, turned to the heading, leaning
 * into the turn, scaled. (The landing's dip isn't in it: in a level, foot IK
 * bends the legs for it, see app.c.) */
Mat4 character_transform(const Character* c);

#endif
