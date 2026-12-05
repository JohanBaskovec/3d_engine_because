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
 * and down slopes too steep to walk, and it falls off ledges. See
 * collision_move_character.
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
    float step_height; /* the highest step it walks up (and down) without falling */
    float max_slope;   /* cosine of the steepest slope it can walk on */
    float gravity;     /* units per second squared */
} CharacterShape;

/* Moves feet (the capsule's bottom point) by `move` (horizontal) over dt
 * seconds, through the mesh:
 * 1. In steps of at most half the radius, so it can't pass through a thin
 *    wall in one frame, it moves, then is pushed out of whatever its body
 *    overlaps: spheres stacked from step_height up to its top, against
 *    walls, and against flat surfaces higher than step_height (a low
 *    ceiling). Only sideways: the floor holds it up, not these pushes.
 *    Something lower than step_height, the spheres don't touch, so it can
 *    be walked onto.
 * 2. The floor: a ray down from step_height above the feet finds the ground.
 *    Within step_height below (and up to step_height above, onto a step), it
 *    stands on it. Further down, or on a slope too steep, it falls:
 *    *vertical_speed grows with gravity until it lands.
 * Returns the new position; *on_ground says whether it stands. */
Vec3 collision_move_character(CollisionMesh* m, const CharacterShape* shape, Vec3 feet, Vec3 move,
                              float* vertical_speed, float dt, bool* on_ground);

#endif
