#ifndef ENGINE_COLLISION_H
#define ENGINE_COLLISION_H

#include <stdbool.h>
#include <stdint.h>

#include "math/vmath.h"

/*
 * Collision against a static triangle mesh (a level), on the CPU: for the
 * character in play mode, and for its camera.
 *
 * The mesh keeps its triangles in world space, sorted into a grid of square
 * columns over the ground plane (x and z): a query only looks at the
 * triangles of the few columns it touches, instead of all of them (Sponza
 * has 260 thousand). A triangle goes into every column its box overlaps, so
 * a query can meet the same one twice: a stamp per triangle (the query's
 * number) skips repeats.
 *
 * The character is a vertical capsule standing on its feet: it doesn't fall
 * through floors, it climbs steps up to `step_height`, it slides along walls
 * and down slopes too steep to walk, and it falls off ledges. A long body
 * (a four-legged one) is a row of such capsules along its heading, from its
 * nose to its tail. See collision_move_character.
 */

typedef struct CollisionTriangle {
    Vec3 a, b, c;
    Vec3 normal; /* unit, from the winding (a, b, c counter-clockwise seen from the front) */
} CollisionTriangle;

typedef struct CollisionMesh {
    CollisionTriangle* triangles;
    uint32_t triangle_count;
    Vec3 bounds_min, bounds_max;
    /* The grid: nx * nz columns of `cell` x `cell`, from bounds_min. Column
     * (x, z)'s triangles are cell_items[cell_start[i] .. cell_start[i + 1]),
     * with i = z * nx + x. */
    float cell;
    uint32_t nx, nz;
    uint32_t* cell_start;
    uint32_t* cell_items;
    uint32_t* stamps; /* per triangle: the last query that looked at it */
    uint32_t query;
} CollisionMesh;

/* Builds the mesh from world-space triangles: `index_count` indices into
 * `positions`, three per triangle. Degenerate triangles are left out.
 * Returns false (with an empty mesh) if there are none. */
bool collision_mesh_build(CollisionMesh* m, const Vec3* positions, const uint32_t* indices, uint32_t index_count);
void collision_mesh_free(CollisionMesh* m);

/* The nearest point of triangle abc to p (Ericson, Real-Time Collision
 * Detection, 5.1.5). */
Vec3 collision_closest_point_on_triangle(Vec3 p, Vec3 a, Vec3 b, Vec3 c);

/* Where the ray from `origin` along unit `dir` first meets triangle abc
 * (either side), as a distance in 0..max_t, or a negative number for none
 * (Moller and Trumbore). */
float collision_ray_triangle(Vec3 origin, Vec3 dir, float max_t, Vec3 a, Vec3 b, Vec3 c);

/* The first triangle the ray meets within max_t: true, with the distance
 * and the triangle's normal turned to face the ray's origin. */
bool collision_raycast(CollisionMesh* m, Vec3 origin, Vec3 dir, float max_t, float* t, Vec3* normal);

typedef struct CharacterShape {
    float radius;      /* of the capsule */
    float height;      /* from the feet to the top */
    /* How far the body reaches ahead of the feet and behind them, along the
     * heading. Up to the radius (or 0): one upright capsule; further, a row of
     * them, so a fox's head and tail meet walls too, not just its middle. */
    float front, back;
    float step_height; /* the highest step it walks up (and down) without falling */
    float max_slope;   /* cosine of the steepest slope it can walk on */
    float gravity;     /* units per second squared */
} CharacterShape;

/*
 * A moving body: a platform, a lift, a turntable. Its triangles are kept in
 * its own space and placed in the world each frame by its transform
 * (collision_body_move), which also keeps last frame's: what stands on it
 * is carried along by the difference (collision_body_carry).
 */
typedef struct CollisionBody {
    CollisionMesh mesh; /* in the world, where it is now */
    Vec3* local_positions;
    Vec3* world_positions; /* scratch, for the mesh */
    uint32_t* indices;
    uint32_t vertex_count, index_count;
    Mat4 transform, previous; /* its own space -> the world, now and last frame */
    uint32_t node;            /* free for the owner (the app: the level's node that moves it) */
} CollisionBody;

/* Copies the triangles (`index_count` indices into `positions`, in the
 * body's own space) and places them at `transform`. False if there are no
 * triangles with an area. */
bool collision_body_init(CollisionBody* b, const Vec3* positions, uint32_t vertex_count, const uint32_t* indices,
                         uint32_t index_count, Mat4 transform);
/* Moves the body to `transform`; the old one becomes `previous`. */
void collision_body_move(CollisionBody* b, Mat4 transform);
void collision_body_free(CollisionBody* b);
/* Where a point that was at rest on the body is now, after its last move;
 * a heading (radians about the vertical, as Character's) turns with it. */
Vec3 collision_body_carry(const CollisionBody* b, Vec3 point, float* heading);

/* Everything the character collides with: the level's static mesh (may be
 * NULL) and the moving bodies. A body index -1 means the level. */
typedef struct CollisionWorld {
    CollisionMesh* level;
    CollisionBody* bodies;
    uint32_t body_count;
} CollisionWorld;

/* collision_raycast over every mesh of the world; *body says whose
 * triangle was hit (body may be NULL). */
bool collision_world_raycast(CollisionWorld* w, Vec3 origin, Vec3 dir, float max_t, float* t, Vec3* normal,
                             int32_t* body);

/* Moves feet (the capsule's bottom point) by `move` (horizontal) over dt
 * seconds, through the world's meshes, the body facing `heading` (radians
 * about the vertical, 0 along +Z, as Character's):
 * 1. In steps of at most half the radius, so it can't pass through a thin
 *    wall in one frame, it moves, then is pushed out of whatever its body
 *    overlaps: spheres stacked from step_height up to its top, against
 *    walls, and against flat surfaces higher than step_height (a low
 *    ceiling); for a long body, a stack every radius from the back to the
 *    front. Only sideways: the floor holds it up, not these pushes.
 *    Something lower than step_height, the spheres don't touch, so it can
 *    be walked onto.
 * 2. The floor: a ray down from step_height above the feet finds the ground.
 *    Within step_height below (and up to step_height above, onto a step), it
 *    stands on it. Further down, or on a slope too steep, it falls:
 *    *vertical_speed grows with gravity until it lands.
 *    Going up (*vertical_speed > 0, a jump), there's no floor to find: it
 *    rises until gravity turns it round, or its head meets a ceiling.
 * Returns the new position; *on_ground says whether it stands, and
 * *ground_body (if not NULL) on what: a body's index, or -1 for the level
 * (or nothing). */
Vec3 collision_move_character(CollisionWorld* w, const CharacterShape* shape, Vec3 feet, Vec3 move, float heading,
                              float* vertical_speed, float dt, bool* on_ground, int32_t* ground_body);

#endif
