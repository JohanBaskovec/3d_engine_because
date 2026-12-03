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
 * texture maps and their factors, KHR_materials_emissive_strength, alpha
 * modes, double-sided materials and texture wrap modes. The older
 * specular-glossiness workflow is approximated.
 *
 * Not yet: animation, skinning, morph targets, cameras, lights, a second UV
 * set, KHR_texture_transform, other material extensions, and compressed
 * geometry/textures (Draco, meshopt, KTX2/Basis).
 *
 * Returns false (and logs why) if the file cannot be loaded.
 */
bool gltf_load(struct Renderer* r, const char* path, Model* out);

#endif
