#ifndef ENGINE_SCENE_EDIT_H
#define ENGINE_SCENE_EDIT_H

#include <stdbool.h>
#include <stdint.h>

#include "math/vmath.h"
#include "scene/entity.h"

/*
 * The scene editor's arithmetic, on the CPU (the app does the clicking and
 * drawing, `update_editor` in app.c):
 *
 * - Picking: a ray from the camera through the pixel under the cursor, and
 *   where it first meets an entity's box or, for an entity with no model, a
 *   small ball round its position.
 * - Dragging: the ray meets a plane through the grabbed point (level, or
 *   upright and facing the camera to move up and down); the entity follows
 *   the point, and its new world position is turned back into its parent's
 *   space, which is what the file stores.
 * - Saving: the scene file's text with the moved entities' `position` and
 *   `rotation` lines rewritten, and everything else (comments, order,
 *   spacing) left as it was written.
 */

/* The direction (unit) of the ray from a camera at `forward` (unit, with
 * the world's up as up) through pixel (x, y) of a `width` x `height`
 * picture, origin top left, as the renderer's perspective projects it. */
Vec3 scene_edit_pixel_ray(Vec3 forward, float fov_y_radians, float x, float y, float width, float height);

/* Where a point in the world lands in that picture, in pixels; false if it's
 * behind the camera. */
bool scene_edit_project(Vec3 camera, Vec3 forward, float fov_y_radians, float width, float height, Vec3 point,
                        float* x, float* y);

/* How far along the ray (origin o, unit direction d) it first enters the box
 * lo..hi placed in the world by `world`, or a negative number if it misses.
 * Starting inside counts as 0. */
float scene_edit_ray_box(Vec3 o, Vec3 d, Mat4 world, Vec3 lo, Vec3 hi);
/* The same for a ball. */
float scene_edit_ray_sphere(Vec3 o, Vec3 d, Vec3 centre, float radius);
/* The same for the plane through `point` square to `normal` (either side). */
float scene_edit_ray_plane(Vec3 o, Vec3 d, Vec3 point, Vec3 normal);

/* The world position `p` in entity `index`'s parent's space: what its
 * `position` must be to put it there. */
Vec3 scene_edit_to_parent(const SceneDesc* desc, uint32_t index, Vec3 p);

/* The scene file's `text` with the `position` and `rotation` of every entity
 * whose values in `desc` read differently from the file's rewritten (a line
 * that's there gets the new numbers, its comment kept; a missing one is added
 * after the entity's name, parent and model). Malloc'd; NULL if the text no
 * longer reads as a scene with as many entities (it changed on disk).
 * `*changed` (may be NULL) says how many entities were rewritten. */
char* scene_edit_text(const char* text, const SceneDesc* desc, uint32_t* changed);

#endif
