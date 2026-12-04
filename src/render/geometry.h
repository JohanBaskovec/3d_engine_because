#ifndef ENGINE_GEOMETRY_H
#define ENGINE_GEOMETRY_H

#include "render/model.h"

/* Procedural shapes, added to a ModelBuilder as primitives. All of them have
 * normals, UVs and tangents, so normal maps work on them. */

/* Axis-aligned cube of the given edge length centred on the origin. Each face
 * gets the full 0..1 UV range. Returns the primitive index. */
uint32_t geometry_add_cube(ModelBuilder* b, float size, uint32_t material);

/* Flat square on the XZ plane, facing +Y, with UVs repeating `uv_repeat` times. */
uint32_t geometry_add_plane(ModelBuilder* b, float size, float uv_repeat, uint32_t material);

/* UV sphere centred on the origin. u wraps around the equator, v runs from
 * the north pole (0) to the south pole (1). */
uint32_t geometry_add_sphere(ModelBuilder* b, float radius, uint32_t segments, uint32_t rings, uint32_t material);

/* Smooth normals: each vertex gets the area-weighted average of the normals
 * of the triangles that use it. */
void geometry_compute_normals(Vertex* vertices, uint32_t vertex_count, const uint32_t* indices,
                              uint32_t index_count);

/* Per-vertex tangents from positions, normals and UVs (Lengyel's method):
 * each triangle's tangent is the surface direction in which u increases.
 * Close to, but not identical to, the MikkTSpace tangents that glTF
 * exporters bake normal maps against. Needs normals to be set first. */
void geometry_compute_tangents(Vertex* vertices, uint32_t vertex_count, const uint32_t* indices,
                               uint32_t index_count);

#endif
