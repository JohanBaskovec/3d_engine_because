#ifndef ENGINE_NPC_H
#define ENGINE_NPC_H

#include <stdbool.h>
#include <stdint.h>

#include "math/vmath.h"
#include "scene/character.h"
#include "scene/navigation.h"

/*
 * Characters that walk by themselves (non-player characters): each wanders
 * the level, walking to a random place on the floors it can reach, waiting
 * there a moment, then picking another. They are Characters like the
 * player's, so they walk, turn, collide and animate the same way: only the
 * stick is replaced, by these two steps each frame:
 *
 * 1. Following the path (npc_follow): the direction to the path's next
 *    corner (navigation.h finds the path and straightens it), and how fast.
 *    Near a corner, the next one takes over; at the last, it stops. If it
 *    gets no nearer a corner for a few seconds (pushed off by the others, or
 *    a corner it keeps circling), it plans again from where it is.
 * 2. Avoiding the others (npc_avoid), in the spirit of Craig Reynolds'
 *    steering behaviours: for each other character it works out when the two
 *    would be closest if both kept their velocities, and how close. If that
 *    is soon and closer than their two bodies' widths, it steers away from
 *    that point, more the sooner and closer it is; head on, where that point
 *    is no help, it turns to its right (both do, so they pass). Closer than
 *    touching, it's pushed straight away (separation). Others on another
 *    floor are ignored.
 *
 * The steering only turns the stick: the collisions with the level stay
 * the character's own.
 */

#define NPC_PATH_MAX 64

typedef struct Npc {
    Character character;
    Vec3 path[NPC_PATH_MAX]; /* the corners, from where it started */
    uint32_t path_count;     /* 0: it needs a new destination */
    uint32_t next;           /* the corner it's walking to */
    float wait;              /* seconds to stand before walking on */
    float stuck;             /* seconds without getting nearer the corner */
    float best;              /* the nearest it has been to the corner */
    float pace;              /* its walking speed, as a fraction of the gaits' walk (each walks its own) */
    uint32_t rng;            /* its own random numbers (never 0) */
    uint32_t component;      /* the island of the grid it walks on */
} Npc;

/* What an NPC is: its body's size, and what it walks on. */
typedef struct NpcWorld {
    const NavGrid* grid;
    float radius, height, step_height;
} NpcWorld;

/* Starts an NPC on node `start` of the grid, facing `heading`. */
void npc_init(Npc* npc, const NavGrid* grid, int32_t start, float heading, float scale, uint32_t seed);

/* Plans a walk from where it is to a random place on its island, at least
 * a few metres away if there's room. False if no path was found (it waits a
 * moment and tries again). */
bool npc_plan(Npc* npc, const NpcWorld* w);

/* Step 1: the way to walk this frame, a unit vector in the world (x, z), and
 * how fast (0..1, of its pace): (0, 0) while it waits. Moves along the path
 * and plans new ones as needed. */
Vec2 npc_follow(Npc* npc, const NpcWorld* w, float dt, float* speed);

/* Step 2: the stick `desired` (direction and how far it's pushed, length
 * 0..1) turned away from the others: at `positions`, moving at
 * `velocities` (`count` of them, bodies as wide as this one's `radius`).
 * `velocity` is this one's now (units per second, for the prediction).
 * Returns the stick to push (length 0..1). */
Vec2 npc_avoid(Vec3 position, Vec3 velocity, Vec2 desired, const Vec3* positions, const Vec3* velocities,
               uint32_t count, float radius, float height);

#endif
