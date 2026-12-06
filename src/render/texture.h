#ifndef ENGINE_TEXTURE_H
#define ENGINE_TEXTURE_H

#include <stddef.h>

#include "render/gpu_resources.h"

/* What a material texture is for: picks sRGB or not, and the compressed
 * format (see texture_compress.h). */
typedef enum TextureUse {
    TEXTURE_USE_COLOR,  /* sRGB: base colour, emissive, sheen colour */
    TEXTURE_USE_DATA,   /* linear: metallic-roughness, occlusion, the packed layers */
    TEXTURE_USE_NORMAL, /* linear, two channels are enough */
    TEXTURE_USE_COUNT,
} TextureUse;

typedef struct Texture {
    GpuImage image; /* in SHADER_READ_ONLY_OPTIMAL layout, with a full mip chain */
    /* While it is still RGBA8 and being compressed in the background (see
     * texture_compress.h), the encode's state; NULL otherwise. Owned: a
     * Texture moves, it isn't copied. */
    struct TextureJob* job;
} Texture;

/* Uploads pixels of any format and, if `mipmaps` is set and the format
 * supports it, generates a full mip chain on the GPU. */
void texture_create(GpuContext* ctx, const void* pixels, uint32_t width, uint32_t height, VkFormat format,
                    uint32_t bytes_per_pixel, bool mipmaps, Texture* out);
/* Records blits that fill mips 1..n from mip 0, for all layers. Expects every
 * mip in TRANSFER_DST_OPTIMAL; leaves them all SHADER_READ_ONLY_OPTIMAL. */
void texture_record_mip_chain(VkCommandBuffer cmd, const GpuImage* image);
/* The same for an image that stays in VK_IMAGE_LAYOUT_GENERAL: level 0 and
 * the others in GENERAL before, all of them in GENERAL after. */
void texture_record_mip_chain_general(VkCommandBuffer cmd, const GpuImage* image);
bool texture_format_can_mipmap(GpuContext* ctx, VkFormat format);

/* Colour textures (albedo, base colour) should be sRGB; data textures
 * (normal maps, roughness, ...) must not be, or the GPU will "decode" them. */
void texture_create_rgba8(GpuContext* ctx, const void* pixels, uint32_t width, uint32_t height, bool srgb,
                          Texture* out);
/* Decodes PNG / JPEG / TGA / BMP data into a material texture, compressed
 * if it's on (texture_create_for_use). Returns false (and logs) on failure. */
bool texture_load_from_memory(GpuContext* ctx, const void* data, size_t size, TextureUse use, Texture* out);
bool texture_load_from_file(GpuContext* ctx, const char* path, TextureUse use, Texture* out);
/* Also stops and frees a background encode it still has. */
void texture_destroy(GpuContext* ctx, Texture* tex);

/* Procedural textures. Colours are 0xAABBGGRR (little-endian RGBA8). */
void texture_create_solid(GpuContext* ctx, uint32_t rgba, Texture* out);
void texture_create_checker(GpuContext* ctx, uint32_t size, uint32_t cells, uint32_t rgba_a, uint32_t rgba_b,
                            Texture* out);
/* 1x1 normal map pointing straight out of the surface (linear, not sRGB). */
void texture_create_flat_normal(GpuContext* ctx, Texture* out);
/* Normal map of a grid of `cells` x `cells` tiles with bevelled edges.
 * `bevel` is the bevel width as a fraction of a tile. */
void texture_create_tile_normals(GpuContext* ctx, uint32_t size, uint32_t cells, float bevel, Texture* out);

#endif
