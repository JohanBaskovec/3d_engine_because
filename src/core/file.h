#ifndef ENGINE_FILE_H
#define ENGINE_FILE_H

#include <stddef.h>
#include <stdint.h>

/* Reads a whole file into a malloc'd buffer. Returns NULL on failure.
 * The caller owns the returned memory and must free() it. On Android,
 * relative paths are inside the APK's assets folder (see
 * file_set_asset_manager), absolute ones on the file system. */
void* file_read_all(const char* path, size_t* out_size);

/* When a file on the file system was last written, in nanoseconds (to the
 * second where the system keeps no finer time); 0 if it can't be found, as
 * for files inside the APK. Hot reload compares these. */
int64_t file_modified_time(const char* path);

#ifdef __ANDROID__
struct AAssetManager;
/* Android: files shipped with the app (shaders) live inside the APK, not on
 * the file system, and are read through the activity's asset manager. */
void file_set_asset_manager(struct AAssetManager* manager);
/* The files in one of the APK's asset folders, as malloc'd paths that
 * file_read_all takes ("assets/models/Fox.glb"), sorted by name. Returns how many
 * were put in `out` (at most `max`). */
uint32_t file_list_assets(const char* folder, char** out, uint32_t max);
#endif

#endif
