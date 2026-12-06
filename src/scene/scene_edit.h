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
 * - Adding, copying and deleting entities: in the list (SceneDesc), which
 *   the world is then rebuilt from; names kept unique, as children name
 *   their parent.
 * - Saving: the scene file's text with the moved, turned and scaled
 *   entities' `position`, `rotation` and `scale` lines rewritten, deleted
 *   entities' sections taken out, added ones written at the end, and
 *   everything else (comments, order, spacing) left as it was written.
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

/* `v` to the nearest multiple of `step` (as it is if `step` <= 0): the
 * editor's grid. */
float scene_edit_snap(float v, float step);

/* A name for a new entity from `base` (a copy's original, a model's file
 * name) that no entity in `desc` has: what the file can hold of it (letters,
 * digits, '-', the rest as '_'), then "_2", "_3"... until it's free. A
 * trailing "_N" of `base` is dropped first: a copy of "rook_2" is "rook_3". */
void scene_edit_unique_name(const SceneDesc* desc, const char* base, char* out, size_t size);

/* Copies entity `index` and everything placed in it (at any depth) to the
 * end of the list, in their order, the copies of children placed in the
 * copy of their parent; each copy gets a unique name and no source (it's
 * new to the file). Returns the copy of `index`, or -1 if the list can't
 * hold them all (ENTITIES_MAX). */
int32_t scene_edit_duplicate(SceneDesc* desc, uint32_t index);

/* Takes entity `index` and everything placed in it out of the list, the
 * others keeping their order. `remap` (may be NULL), as many as the list had,
 * gets each old index's new one, -1 for those taken out. Returns how many
 * went. */
uint32_t scene_edit_delete(SceneDesc* desc, uint32_t index, int32_t* remap);

/* `path`, as the program opens it, as the scene file at `scene_path` names
 * it: relative to the scene's folder ("../assets/models/Fox.glb") when both
 * are relative to the working folder or both absolute; an absolute `path`
 * as it is otherwise. False if it can't be said: a relative `path` from an
 * absolute scene, or one that would climb out of a ".." (it would need the
 * names of folders it doesn't know). */
bool scene_edit_relative_path(const char* scene_path, const char* path, char* out, size_t size);

/* The scene file's `text` brought in line with `desc`:
 * - an entity read from the file (Entity.source) whose position, rotation
 *   or scale reads differently from the file's gets that line rewritten
 *   (its comment kept), or added after its name, parent and model;
 * - one of the file's entities that `desc` no longer has loses its section
 *   and the comment lines just above it;
 * - entities with no source (added) are written at the end, every part that
 *   isn't the default.
 * Malloc'd; NULL if the text no longer reads as a scene with the entities
 * it had (desc->file_count; it changed on disk) or `desc` isn't in the
 * file's order (its added entities after the others). `*changed` (may be
 * NULL) says how many entities were rewritten, added or deleted. */
char* scene_edit_text(const char* text, const SceneDesc* desc, uint32_t* changed);
/* After the text was written: the file's entities are now `desc`'s, in its
 * order. */
void scene_edit_saved(SceneDesc* desc);

#endif
