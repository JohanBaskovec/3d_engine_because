#ifndef ENGINE_NAVIGATION_H
#define ENGINE_NAVIGATION_H

#include <stdbool.h>
#include <stdint.h>

#include "math/vmath.h"
#include "scene/collision.h"

/*
 * Where characters can walk in a level, and the way from one place to
 * another: what NPCs find their way with.
 *
 * The level's collision mesh is turned into a *navigation grid*: square
 * columns over the ground (a few centimetres for a fox), and in each column
 * the floors a body can stand on, found by casting a ray straight down
 * through every surface (a bridge and the ground below it are two floors
 * of one column). A floor counts if it's flat enough (max_slope), if
 * there's room above it for the body's height, and if no wall is closer
 * than the body's radius (rays sideways at knee and head height): the
 * walkable area shrunk by the radius, so a path through the middle of a
 * cell keeps the body off the walls. Neighbouring floors (eight
 * directions) are linked if one is within a step of the other and nothing
 * stands between them at knee height; a diagonal also needs both straight
 * neighbours, so paths don't cut corners.
 *
 * That's the simplest kind of navigation mesh: engines more often merge the
 * walkable cells into big convex polygons (Recast's navmeshes), which makes
 * the search shorter, but the grid is the same idea with no geometry to
 * get wrong, and it handles stacked floors.
 *
 * A path is found by A* over the linked floors, then straightened by
 * "string pulling": from each point, the farthest point of the path that a
 * straight walk over linked floors reaches is the next corner.
 */

#define NAV_LAYERS 4    /* floors one column keeps, the highest first */
#define NAV_DIRECTIONS 8

typedef struct NavGrid {
    Vec3 origin;      /* column (0, 0)'s lowest corner */
    float cell;       /* a column's width */
    uint32_t nx, nz;
    /* Column (x, z), i = z * nx + x, has column_count[i] floors: nodes
     * column_first[i] .. + count, highest first. */
    uint32_t* column_first;
    uint8_t* column_count;
    uint32_t node_count;
    Vec3* positions;                  /* per node: its floor under the column's middle */
    int32_t (*links)[NAV_DIRECTIONS]; /* per node and direction: the node it's linked to, or -1 */
    uint32_t* component;              /* per node: which island of linked floors it's on */
    uint32_t component_count;
} NavGrid;

/* The eight directions, in this order: +X, +X+Z, +Z, -X+Z, -X, -X-Z, -Z,
 * +X-Z (as NavGrid.links). */
extern const int8_t nav_direction_x[NAV_DIRECTIONS], nav_direction_z[NAV_DIRECTIONS];

/* Builds the grid over the mesh for a body of this shape (radius, height,
 * step_height, max_slope), with columns `cell` wide (made wider if the
 * level would need more than about a million). False (an empty grid) if
 * there's nowhere to stand. */
bool nav_grid_build(NavGrid* g, CollisionMesh* mesh, const CharacterShape* shape, float cell);
void nav_grid_free(NavGrid* g);

/* The floor under (or around) p: in p's column, the highest floor no more
 * than `reach` above p, else the lowest; -1 if the column has none. */
int32_t nav_node_at(const NavGrid* g, Vec3 p, float reach);
/* The same, looking in the columns around p too (up to `rings` columns
 * away) if p's own has none: the nearest. */
int32_t nav_nearest_node(const NavGrid* g, Vec3 p, float reach, uint32_t rings);

/* A* from node `start` to node `goal`: the nodes of the shortest path over
 * links, start and goal included, into `out` (at most `max`). Returns how
 * many, or 0 if the goal can't be reached (or the path is longer than max). */
uint32_t nav_find_path(const NavGrid* g, int32_t start, int32_t goal, int32_t* out, uint32_t max);

/* Whether a straight walk from node a to node b stays on linked floors:
 * each column the line crosses has a floor within a step of the last, linked
 * to it. */
bool nav_line_clear(const NavGrid* g, int32_t a, int32_t b, float step_height);

/* The path's corners after string pulling: its first point, then each
 * farthest point a straight walk reaches. Returns how many (at most max). */
uint32_t nav_smooth_path(const NavGrid* g, const int32_t* path, uint32_t count, float step_height, Vec3* out,
                         uint32_t max);

/* A small random number generator (xorshift32): the same seed gives the
 * same NPCs' wanderings. *state must not be 0. */
uint32_t nav_random(uint32_t* state);
/* A random node on island `component`, or -1 if it has none. */
int32_t nav_random_node(const NavGrid* g, uint32_t component, uint32_t* rng);

#endif
