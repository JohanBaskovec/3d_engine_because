#ifndef ENGINE_TEXTURE_CACHE_H
#define ENGINE_TEXTURE_CACHE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "render/gpu_context.h"
#include "render/texture.h"
#include "render/texture_compress.h"

/*
 * Compressed textures kept on disk, so a model is only compressed the first
 * time it loads: on a phone, encoding is most of a load's time (seconds for
 * a few 2048x2048 textures), and reading the blocks back is a fraction of
 * that, as they are already the size they take on the GPU. The images
 * aren't even decoded: a texture is found by a hash of its source, the
 * image file's bytes as they are in the glTF (see gltf_loader.c), so a
 * cached load skips PNG and JPEG decoding too.
 */

/* A 64-bit hash of `size` bytes, for cache keys. */
uint64_t texture_hash(const void* data, size_t size, uint64_t seed);

/* Opens the cache in `dir` (the pipeline cache's folder). Nothing to do with
 * compression off. */
void texture_cache_open(GpuContext* ctx, const char* dir);
void texture_cache_close(GpuContext* ctx);
/* Changes the size it keeps itself under (for tests). */
void texture_cache_set_limit(GpuContext* ctx, uint64_t bytes);

/* Whether the cache has a copy of the texture `source_key` names. */
bool texture_cache_has(GpuContext* ctx, uint64_t source_key);

/* Makes `out` from the cache's copy of the texture `source_key` names, if it
 * has one (0 never matches). Returns whether it did. */
bool texture_cache_load(GpuContext* ctx, uint64_t source_key, Texture* out);

/* Keeps a texture's blocks (every mip's, one after the other) under
 * `source_key`. */
void texture_cache_store(GpuContext* ctx, uint64_t source_key, TextureBlockFormat format, bool srgb, uint32_t width,
                         uint32_t height, uint32_t mips, const void* blocks, uint64_t size);

#endif
