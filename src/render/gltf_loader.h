#ifndef ENGINE_GLTF_LOADER_H
#define ENGINE_GLTF_LOADER_H

#include <stdbool.h>

#include "render/model.h"

struct Renderer;

/*
 * Loads a glTF 2.0 file (.gltf with external/embedded resources, or .glb).
 *
 * Supported: the default scene's node hierarchy, triangle meshes with
 * POSITION / NORMAL / TANGENT / TEXCOORD_0 / COLOR_0 (normals and tangents
 * are generated when missing), metallic-roughness materials with all five
 * texture maps and their factors, alpha modes, double-sided materials and
 * texture wrap modes; the material extensions KHR_materials_emissive_strength,
 * _ior, _clearcoat (without a normal map of its own), _sheen, _transmission
 * and _volume, and KHR_texture_transform. The older
 * specular-glossiness workflow is approximated. Node animations
 * (translation, rotation, scale; step, linear and cubic spline
 * interpolation) and skinning (JOINTS_0 / WEIGHTS_0, up to 4 joints per
 * vertex) are loaded into the model; see animation.h to play them.
 *
 * Morph targets (position, normal and tangent deltas) and their weights,
 * also animatable, are loaded too.
 *
 * Not yet: texture coordinate and colour morph targets, cameras, a second UV
 * set or joint set, other material extensions (specular, dispersion,
 * diffuse transmission), and compressed geometry/textures (Draco, meshopt, KTX2/Basis).
 *
 * Returns false (and logs why) if the file cannot be loaded.
 */
bool gltf_load(struct Renderer* r, const char* path, Model* out);
/* The same, keeping a copy of the geometry on the CPU (Model.cpu_positions),
 * for a level to collide with. */
bool gltf_load_with_geometry(struct Renderer* r, const char* path, Model* out);

#endif
