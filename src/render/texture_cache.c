#include "render/texture_cache.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "platform/window.h"

/*
 * The cache's files sit in the cache folder, next to the pipeline cache:
 * texture_<key>.bin for each texture (a header, then every mip's blocks, as
 * the encoder wrote them) and texture_index.bin, which lists them with their
 * size and when each was last used. The index is what keeps the folder under
 * its size limit: adding a texture past it removes the least recently used
 * ones. It is rewritten whenever it changes, as a phone may stop the app at
 * any time without warning. A texture file the index doesn't list (if the
 * index was lost) still loads, and goes back on the list.
 */

#ifdef __ANDROID__
#define CACHE_LIMIT (256ull << 20) /* phones have less room */
#else
#define CACHE_LIMIT (1024ull << 20)
#endif
#define CACHE_MAX_ENTRIES 4096

static const char k_file_magic[8] = "ENGTEX1";
static const char k_index_magic[8] = "ENGIDX1";

typedef struct CacheEntry {
    uint64_t key, bytes, last_used;
} CacheEntry;

typedef struct TextureCache {
    char dir[WINDOW_PATH_MAX];
    CacheEntry* entries;
    uint32_t count;
    uint64_t total; /* bytes */
    uint64_t limit; /* bytes, CACHE_LIMIT but for tests */
    uint64_t clock; /* the next use's time stamp */
} TextureCache;

typedef struct FileHeader {
    char magic[8];
    uint64_t key;
    uint32_t format, srgb, width, height, mips, pad;
    uint64_t size; /* bytes of blocks after the header */
} FileHeader;

uint64_t texture_hash(const void* data, size_t size, uint64_t seed) {
    /* 8 bytes at a time, each multiplied, rotated and folded in (the core of
     * MurmurHash), then a final mix. Not cryptographic: it only has to tell
     * different images apart, and run faster than the files can be read. */
    const uint64_t k1 = 0x87c37b91114253d5ull, k2 = 0x4cf5ad432745937full;
    const uint8_t* p = data;
    uint64_t h = seed ^ (size * k1);
    size_t words = size / 8;
    for (size_t i = 0; i < words; ++i) {
        uint64_t w;
        memcpy(&w, p + i * 8, 8);
        w *= k1;
        w = (w << 31) | (w >> 33);
        w *= k2;
        h ^= w;
        h = ((h << 27) | (h >> 37)) * 5 + 0x52dce729;
    }
    uint64_t tail = 0;
    memcpy(&tail, p + words * 8, size - words * 8);
    h ^= tail * k2;
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 33;
    return h;
}

static void entry_path(const TextureCache* c, uint64_t key, char* out, size_t size) {
    snprintf(out, size, "%s/texture_%016llx.bin", c->dir, (unsigned long long)key);
}

static void index_path(const TextureCache* c, char* out, size_t size) {
    snprintf(out, size, "%s/texture_index.bin", c->dir);
}

static void save_index(const TextureCache* c) {
    char path[WINDOW_PATH_MAX + 32];
    index_path(c, path, sizeof(path));
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fwrite(k_index_magic, 1, sizeof(k_index_magic), f);
    fwrite(&c->count, sizeof(c->count), 1, f);
    fwrite(c->entries, sizeof(CacheEntry), c->count, f);
    fclose(f);
}

static CacheEntry* find(TextureCache* c, uint64_t key) {
    for (uint32_t i = 0; i < c->count; ++i) {
        if (c->entries[i].key == key) return &c->entries[i];
    }
    return NULL;
}

static void remove_entry(TextureCache* c, uint32_t i) {
    char path[WINDOW_PATH_MAX + 32];
    entry_path(c, c->entries[i].key, path, sizeof(path));
    remove(path);
    c->total -= c->entries[i].bytes;
    c->entries[i] = c->entries[--c->count];
}

void texture_cache_open(GpuContext* ctx, const char* dir) {
    if (!dir || !dir[0] || ctx->texture_compression == TEXTURE_COMPRESSION_NONE) return;
    TextureCache* c = calloc(1, sizeof(*c));
    if (!c) FATAL("Out of memory");
    snprintf(c->dir, sizeof(c->dir), "%s", dir);
    c->limit = CACHE_LIMIT;
    c->entries = malloc(sizeof(CacheEntry) * CACHE_MAX_ENTRIES);
    if (!c->entries) FATAL("Out of memory");

    char path[WINDOW_PATH_MAX + 32];
    index_path(c, path, sizeof(path));
    FILE* f = fopen(path, "rb");
    if (f) {
        char magic[8];
        uint32_t count = 0;
        if (fread(magic, 1, sizeof(magic), f) == sizeof(magic) && memcmp(magic, k_index_magic, 8) == 0 &&
            fread(&count, sizeof(count), 1, f) == 1 && count <= CACHE_MAX_ENTRIES &&
            fread(c->entries, sizeof(CacheEntry), count, f) == count) {
            c->count = count;
        }
        fclose(f);
    }
    for (uint32_t i = 0; i < c->count; ++i) {
        c->total += c->entries[i].bytes;
        if (c->entries[i].last_used >= c->clock) c->clock = c->entries[i].last_used + 1;
    }
    ctx->texture_cache = c;
    LOG_INFO("Texture cache: %u textures, %.1f MiB of %.0f", c->count, (double)c->total / (1024.0 * 1024.0),
             (double)CACHE_LIMIT / (1024.0 * 1024.0));
}

void texture_cache_set_limit(GpuContext* ctx, uint64_t bytes) {
    if (ctx->texture_cache) ctx->texture_cache->limit = bytes;
}

void texture_cache_close(GpuContext* ctx) {
    TextureCache* c = ctx->texture_cache;
    if (!c) return;
    free(c->entries);
    free(c);
    ctx->texture_cache = NULL;
}

/* The key a texture is stored under: its source's, mixed with what changes
 * the blocks (the format family, ASTC's footprint and the encoder). */
static uint64_t full_key(const GpuContext* ctx, uint64_t source_key) {
    uint64_t astc = ctx->texture_compression == TEXTURE_COMPRESSION_ASTC ? ctx->astc_block : 0;
    uint64_t parts[4] = {source_key, ctx->texture_compression, ctx->texture_encoder_hash, astc};
    return texture_hash(parts, sizeof(parts), 0x7e57u);
}

bool texture_cache_has(GpuContext* ctx, uint64_t source_key) {
    TextureCache* c = ctx->texture_cache;
    if (!c || !source_key || ctx->texture_compression == TEXTURE_COMPRESSION_NONE) return false;
    uint64_t key = full_key(ctx, source_key);
    if (find(c, key)) return true;
    char path[WINDOW_PATH_MAX + 32];
    entry_path(c, key, path, sizeof(path));
    FILE* f = fopen(path, "rb");
    if (f) fclose(f);
    return f != NULL;
}

bool texture_cache_load(GpuContext* ctx, uint64_t source_key, Texture* out) {
    TextureCache* c = ctx->texture_cache;
    if (!c || !source_key || ctx->texture_compression == TEXTURE_COMPRESSION_NONE) return false;
    double start = window_time();
    uint64_t key = full_key(ctx, source_key);
    char path[WINDOW_PATH_MAX + 32];
    entry_path(c, key, path, sizeof(path));
    FILE* f = fopen(path, "rb");
    if (!f) {
        /* Listed but gone (deleted by hand): forget it. */
        CacheEntry* e = find(c, key);
        if (e) {
            c->total -= e->bytes;
            *e = c->entries[--c->count];
            save_index(c);
        }
        return false;
    }
    FileHeader h;
    bool ok = fread(&h, sizeof(h), 1, f) == 1 && memcmp(h.magic, k_file_magic, 8) == 0 && h.key == key &&
              h.format < TEXTURE_BLOCK_FORMAT_COUNT && h.size > 0 && h.size < (1ull << 31);
    uint8_t* blocks = ok ? malloc((size_t)h.size) : NULL;
    ok = ok && blocks && fread(blocks, 1, (size_t)h.size, f) == h.size;
    fclose(f);
    ok = ok && texture_create_from_blocks(ctx, (TextureBlockFormat)h.format, h.srgb != 0, h.width, h.height, h.mips,
                                          blocks, h.size, out);
    free(blocks);
    if (!ok) {
        LOG_WARN("Texture cache: %s is damaged; encoding again", path);
        return false;
    }
    CacheEntry* e = find(c, key);
    if (!e && c->count < CACHE_MAX_ENTRIES) {
        e = &c->entries[c->count++];
        *e = (CacheEntry){.key = key, .bytes = sizeof(h) + h.size};
        c->total += e->bytes;
    }
    if (e) e->last_used = c->clock++;
    save_index(c);
    ++ctx->texture_cache_hits;
    ctx->texture_create_seconds += window_time() - start;
    return true;
}

void texture_cache_store(GpuContext* ctx, uint64_t source_key, TextureBlockFormat format, bool srgb, uint32_t width,
                         uint32_t height, uint32_t mips, const void* blocks, uint64_t size) {
    TextureCache* c = ctx->texture_cache;
    if (!c || !source_key) return;
    uint64_t key = full_key(ctx, source_key);
    FileHeader h = {.key = key, .format = format, .srgb = srgb, .width = width, .height = height, .mips = mips,
                    .size = size};
    memcpy(h.magic, k_file_magic, sizeof(h.magic));
    char path[WINDOW_PATH_MAX + 32];
    entry_path(c, key, path, sizeof(path));
    FILE* f = fopen(path, "wb");
    if (!f) return;
    bool ok = fwrite(&h, sizeof(h), 1, f) == 1 && fwrite(blocks, 1, (size_t)size, f) == size;
    ok = fclose(f) == 0 && ok;
    if (!ok) { /* the disk is full, say: don't leave half a file */
        remove(path);
        return;
    }
    CacheEntry* e = find(c, key);
    if (e) {
        c->total -= e->bytes;
    } else {
        if (c->count == CACHE_MAX_ENTRIES) {
            uint32_t oldest = 0;
            for (uint32_t i = 1; i < c->count; ++i) {
                if (c->entries[i].last_used < c->entries[oldest].last_used) oldest = i;
            }
            remove_entry(c, oldest);
        }
        e = &c->entries[c->count++];
    }
    *e = (CacheEntry){.key = key, .bytes = sizeof(h) + size, .last_used = c->clock++};
    c->total += e->bytes;
    /* Over the limit: the least recently used go, never the one just added. */
    while (c->total > c->limit && c->count > 1) {
        uint32_t oldest = c->count;
        for (uint32_t i = 0; i < c->count; ++i) {
            if (c->entries[i].key == key) continue;
            if (oldest == c->count || c->entries[i].last_used < c->entries[oldest].last_used) oldest = i;
        }
        remove_entry(c, oldest);
    }
    save_index(c);
}
