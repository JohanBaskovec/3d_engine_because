#ifndef ENGINE_GLTF_LOADER_H
#define ENGINE_GLTF_LOADER_H

#include <stdbool.h>

#include "render/model.h"

struct Renderer;

/*
 * Loads a glTF 2.0 file (.gltf with external/embedded resources, or .glb).
 *
 * Supported: the default scene's node hierarchy, triangle meshes with
 * POSITION / NORMAL / TEXCOORD_0 / COLOR_0, base colour textures and factors
 * (metallic-roughness or the older specular-glossiness workflow), alpha
 * modes, double-sided materials and texture wrap modes.
 *
 * Not yet: normal/metallic/roughness/emissive/occlusion maps, animation,
 * skinning, morph targets, cameras, lights, and compressed geometry/textures
 * (Draco, meshopt, KTX2/Basis).
 *
 * Returns false (and logs why) if the file cannot be loaded.
 */
bool gltf_load(struct Renderer* r, const char* path, Model* out);

#endif
