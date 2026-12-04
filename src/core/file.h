#ifndef ENGINE_FILE_H
#define ENGINE_FILE_H

#include <stddef.h>

/* Reads a whole file into a malloc'd buffer. Returns NULL on failure.
 * The caller owns the returned memory and must free() it. */
void* file_read_all(const char* path, size_t* out_size);

#endif
