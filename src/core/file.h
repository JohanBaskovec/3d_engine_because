#ifndef ENGINE_FILE_H
#define ENGINE_FILE_H

#include <stddef.h>

/* Reads a whole file into a malloc'd buffer. Returns NULL on failure.
 * The caller owns the returned memory and must free() it. On Android, paths
 * are inside the APK's assets folder (see file_set_asset_manager). */
void* file_read_all(const char* path, size_t* out_size);

#ifdef __ANDROID__
struct AAssetManager;
/* Android: files shipped with the app (shaders) live inside the APK, not on
 * the file system, and are read through the activity's asset manager. */
void file_set_asset_manager(struct AAssetManager* manager);
#endif

#endif
