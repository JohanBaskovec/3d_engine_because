/* Platform code shared by every window_*.c. */
#include <string.h>

#include "platform/window.h"

void window_file_opened(Window* window, const char* path) {
    size_t n = strlen(path);
    if (n >= sizeof(window->opened_path)) return; /* a path this long wouldn't open anyway */
    memcpy(window->opened_path, path, n + 1);
}
