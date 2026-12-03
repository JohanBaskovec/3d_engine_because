/* Implementation translation unit for the single-header libraries. */

#define CGLTF_IMPLEMENTATION
#include "cgltf/cgltf.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_TGA
#define STBI_ONLY_BMP
#define STBI_ONLY_HDR
#include "stb/stb_image.h"
