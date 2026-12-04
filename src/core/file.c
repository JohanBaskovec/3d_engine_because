#include "core/file.h"

#include <stdio.h>
#include <stdlib.h>

#ifdef __ANDROID__
#include <android/asset_manager.h>

static AAssetManager* g_assets;

void file_set_asset_manager(AAssetManager* manager) { g_assets = manager; }

void* file_read_all(const char* path, size_t* out_size) {
    if (!g_assets) return NULL;
    AAsset* asset = AAssetManager_open(g_assets, path, AASSET_MODE_BUFFER);
    if (!asset) return NULL;
    off_t size = AAsset_getLength(asset);
    void* data = malloc(size > 0 ? (size_t)size : 1);
    if (!data || AAsset_read(asset, data, (size_t)size) != size) {
        free(data);
        AAsset_close(asset);
        return NULL;
    }
    AAsset_close(asset);
    *out_size = (size_t)size;
    return data;
}
#else
void* file_read_all(const char* path, size_t* out_size) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;

    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long size = ftell(f);
    if (size < 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }

    void* data = malloc(size > 0 ? (size_t)size : 1);
    if (!data) { fclose(f); return NULL; }

    if (fread(data, 1, (size_t)size, f) != (size_t)size) {
        free(data);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_size = (size_t)size;
    return data;
}
#endif
