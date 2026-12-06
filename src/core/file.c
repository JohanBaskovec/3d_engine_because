#define _POSIX_C_SOURCE 200809L /* stat's nanoseconds */
#include "core/file.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <dirent.h>
#endif

/* From the file system: the only kind of file on desktops, and on Android
 * the ones outside the APK (absolute paths, such as a model the user picked,
 * copied to the app's cache folder). */
static void* read_from_file_system(const char* path, size_t* out_size) {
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

#ifdef __ANDROID__
#include <android/asset_manager.h>

static AAssetManager* g_assets;

void file_set_asset_manager(AAssetManager* manager) { g_assets = manager; }

void* file_read_all(const char* path, size_t* out_size) {
    if (path[0] == '/') return read_from_file_system(path, out_size);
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

static int compare_names(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }

uint32_t file_list_assets(const char* folder, char** out, uint32_t max) {
    if (!g_assets) return 0;
    AAssetDir* dir = AAssetManager_openDir(g_assets, folder);
    if (!dir) return 0;
    uint32_t count = 0;
    const char* name;
    while (count < max && (name = AAssetDir_getNextFileName(dir)) != NULL) {
        size_t size = strlen(folder) + 1 + strlen(name) + 1;
        char* path = malloc(size);
        if (!path) break;
        snprintf(path, size, "%s/%s", folder, name);
        out[count++] = path;
    }
    AAssetDir_close(dir);
    /* The APK keeps no particular order. */
    qsort(out, count, sizeof(char*), compare_names);
    return count;
}
#else
void* file_read_all(const char* path, size_t* out_size) { return read_from_file_system(path, out_size); }

#endif

int64_t file_modified_time(const char* path) {
    struct stat st;
    if (stat(path, &st) != 0) return 0;
#if defined(__linux__) || defined(__ANDROID__)
    return (int64_t)st.st_mtim.tv_sec * 1000000000 + st.st_mtim.tv_nsec;
#else
    return (int64_t)st.st_mtime * 1000000000;
#endif
}

#ifdef _WIN32
uint32_t file_list_folder(const char* folder, char** out, bool* folders, uint32_t max) {
    (void)folder, (void)out, (void)folders, (void)max;
    return 0;
}
#else
typedef struct FolderEntry {
    char* name;
    bool folder;
} FolderEntry;

static int compare_entries(const void* a, const void* b) {
    return strcmp(((const FolderEntry*)a)->name, ((const FolderEntry*)b)->name);
}

uint32_t file_list_folder(const char* folder, char** out, bool* folders, uint32_t max) {
    DIR* dir = opendir(folder);
    if (!dir) return 0;
    FolderEntry* entries = malloc(sizeof(FolderEntry) * (max ? max : 1));
    uint32_t count = 0;
    struct dirent* d;
    while (entries && count < max && (d = readdir(dir)) != NULL) {
        if (strcmp(d->d_name, ".") == 0 || strcmp(d->d_name, "..") == 0) continue;
        /* d_type isn't filled in by every file system: stat says for sure. */
        size_t size = strlen(folder) + 1 + strlen(d->d_name) + 1;
        char* path = malloc(size);
        char* name = malloc(strlen(d->d_name) + 1);
        if (!path || !name) {
            free(path), free(name);
            break;
        }
        snprintf(path, size, "%s/%s", folder, d->d_name);
        struct stat st;
        bool is_folder = stat(path, &st) == 0 && S_ISDIR(st.st_mode);
        free(path);
        memcpy(name, d->d_name, strlen(d->d_name) + 1);
        entries[count++] = (FolderEntry){name, is_folder};
    }
    closedir(dir);
    if (!entries) return 0;
    qsort(entries, count, sizeof(FolderEntry), compare_entries); /* readdir keeps no particular order */
    for (uint32_t i = 0; i < count; ++i) {
        out[i] = entries[i].name;
        if (folders) folders[i] = entries[i].folder;
    }
    free(entries);
    return count;
}
#endif
