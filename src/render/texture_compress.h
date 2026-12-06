#ifndef ENGINE_TEXTURE_COMPRESS_H
#define ENGINE_TEXTURE_COMPRESS_H

#include <stdbool.h>
#include <stdint.h>

#include "render/gpu_context.h"
#include "render/texture.h"

/*
 * Block-compressed material textures, encoded on the GPU as they load.
 *
 * A model's textures are most of its memory, and reading them is much of
 * what drawing it costs on a phone, whose GPU shares slow memory with the
 * CPU. Block-compressed formats keep each 4x4 block of texels in 8 or 16
 * bytes (RGBA8 takes 64) and are decoded by the texture units as they
 * sample, for free: a quarter to an eighth of the memory, and of the reads.
 *
 * glTF files carry PNG and JPEG images, which the GPU can't sample, so the
 * engine compresses them itself: each image is decoded, uploaded as RGBA8
 * with its mip chain, and a compute shader (texture_encode.comp) encodes
 * every block of every mip into a buffer, which is then copied into the
 * compressed image. The RGBA8 copy goes away.
 *
 * Which formats depends on the GPU, as no family is required by Vulkan:
 * desktop GPUs decode BC ("S3TC"/"DXT"), phones ETC2, and most phones ASTC
 * too, which is preferred there (see astc.h). The device's features say
 * which.
 *
 *   texture use               BC     ETC2                      ASTC
 *   colour or data, opaque    BC1    ETC2 RGB8                 5x5 (--astc-block)
 *   colour or data, alpha     BC3    ETC2 RGBA8 (EAC alpha)    4x4
 *   normal map                BC5    EAC RG11                  EAC RG11
 *
 * ASTC keeps EAC RG11 for normal maps: two channels with their own
 * endpoints and fine steps, which one line through RG can't match at the
 * same size (ASTC's partitions split texels, not channels). A GPU with ASTC but no
 * ETC2 keeps its normal maps RGBA8.
 *
 * Normal maps keep only x and y: the third channel reads 0, and the shader
 * rebuilds z = sqrt(1 - x^2 - y^2) (see surface.glsl). Two channels with
 * their own endpoints keep much more of a normal map's detail than BC1 or
 * ETC2, which share one line or one offset between the three channels.
 */

typedef enum TextureCompression {
    TEXTURE_COMPRESSION_NONE,
    TEXTURE_COMPRESSION_BC,
    TEXTURE_COMPRESSION_ETC2,
    TEXTURE_COMPRESSION_ASTC,
} TextureCompression;

/* Matches the FORMAT_* constants of texture_encode.comp. */
typedef enum TextureBlockFormat {
    TEXTURE_BLOCK_BC1,
    TEXTURE_BLOCK_BC3,
    TEXTURE_BLOCK_BC5,
    TEXTURE_BLOCK_ETC2_RGB,
    TEXTURE_BLOCK_ETC2_RGBA,
    TEXTURE_BLOCK_EAC_RG,
    TEXTURE_BLOCK_ASTC_RGB_4X4, /* the ASTC ones are all 16 bytes a block */
    TEXTURE_BLOCK_ASTC_RGBA_4X4,
    TEXTURE_BLOCK_ASTC_RGB_5X5,
    TEXTURE_BLOCK_ASTC_RGB_6X6,
    TEXTURE_BLOCK_ASTC_RGB_8X8,
    TEXTURE_BLOCK_FORMAT_COUNT,
} TextureBlockFormat;

/* The best family the device supports (and whose features are enabled):
 * BC, else ASTC, else ETC2. */
TextureCompression texture_compression_supported(const VkPhysicalDeviceFeatures* features);
const char* texture_compression_name(TextureCompression c);

/* A material texture from RGBA8 pixels: compressed with ctx->texture_compression
 * when the device takes the format, else RGBA8. Either way with a full mip
 * chain, in SHADER_READ_ONLY_OPTIMAL. A compressed texture is also kept in
 * the texture cache under `cache_key`, unless it is 0 (see texture_cache.h).
 * Returns whether it was compressed. */
bool texture_create_for_use(GpuContext* ctx, const uint8_t* pixels, uint32_t width, uint32_t height, TextureUse use,
                            uint64_t cache_key, Texture* out);

/* The same, except that, with ctx->texture_background, a texture to be
 * compressed is made RGBA8 at once (and can be drawn as it is), with a job
 * (Texture.job) that texture_job_step carries out over the next frames. */
bool texture_create_for_use_later(GpuContext* ctx, const uint8_t* pixels, uint32_t width, uint32_t height,
                                  TextureUse use, uint64_t cache_key, Texture* out);

/* Moves a texture's background compression on; the renderer calls it once
 * a frame for each texture of the models drawn, before any pass is
 * recorded. `frame` counts the frames, and every frame up to `finished`
 * has finished on the GPU. It records into `cmd` the encoder's dispatches
 * for up to `*budget` texels (taking them off it), then the copy into the
 * compressed image; once that frame has finished, the compressed image
 * replaces the RGBA8 one in `tex` and it returns true: the caller must
 * then point every descriptor that showed the old image at tex->image (no
 * frame recorded later may use the old one; those in flight still can,
 * and the RGBA8 image is destroyed once they have finished). Seeing a
 * texture twice in a frame does nothing. */
bool texture_job_step(GpuContext* ctx, VkCommandBuffer cmd, Texture* tex, uint64_t frame, uint64_t finished,
                      uint64_t* budget);
/* Whether the texture is still drawn RGBA8, waiting for its compressed
 * image. */
bool texture_job_pending(const Texture* tex);
/* Stops a texture's background compression and frees what it holds (its
 * commands must have finished). texture_destroy calls it. */
void texture_job_free(GpuContext* ctx, Texture* tex);

/* A compressed texture from blocks as the encoder writes them, every mip's
 * one after the other. False (nothing made) if they don't fit the size, or
 * the device can't use the format. */
bool texture_create_from_blocks(GpuContext* ctx, TextureBlockFormat format, bool srgb, uint32_t width, uint32_t height,
                                uint32_t mips, const void* blocks, uint64_t size, Texture* out);

/* With ctx->astc_check: encodes the top mip of a texture made from these
 * pixels to the ASTC format it would get on a phone, decodes the blocks on
 * the CPU (astc.c) and logs how close they come, as PSNR. The GPU needn't be
 * able to sample ASTC: this is how the encoder is checked on one that
 * can't. */
void texture_astc_check(GpuContext* ctx, const uint8_t* pixels, uint32_t width, uint32_t height, TextureUse use);

/* Frees the encoder's pipelines (made the first time a texture is
 * compressed), and removes the guard's marker. Call before the pipeline
 * cache closes. */
void texture_encoder_destroy(GpuContext* ctx);

/*
 * The guard: a GPU whose driver can't run the encoder loses the device
 * (VK_ERROR_DEVICE_LOST), which ends the program, and would again on every
 * run that loads a model. So while compressed textures are unproven, a
 * marker file waits in `dir` (the pipeline cache's folder): it is written
 * before the first texture is encoded and removed once a few frames have
 * finished after the last one (or at a normal exit). If a run starts and
 * finds it, the last one died compressing: compression is turned off, with
 * a warning in the log. The marker names the driver version and the
 * encoder shader, so a new driver or a new encoder tries again.
 */
void texture_compression_guard_open(GpuContext* ctx, const char* dir);
/* Called once a frame has finished on the GPU. */
void texture_compression_frame_done(GpuContext* ctx);

#endif
