#ifndef ENGINE_GEOMETRY_H
#define ENGINE_GEOMETRY_H

#include "render/model.h"

/* Procedural shapes, added to a ModelBuilder as primitives. */

/* Axis-aligned cube of the given edge length centred on the origin. Each face
 * gets the full 0..1 UV range. Returns the primitive index. */
uint32_t geometry_add_cube(ModelBuilder* b, float size, uint32_t material);

/* Flat square on the XZ plane, facing +Y, with UVs repeating `uv_repeat` times. */
uint32_t geometry_add_plane(ModelBuilder* b, float size, float uv_repeat, uint32_t material);

#endif
