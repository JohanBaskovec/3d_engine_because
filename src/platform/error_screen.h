#ifndef ENGINE_ERROR_SCREEN_H
#define ENGINE_ERROR_SCREEN_H

#include <stdint.h>

/*
 * The screen shown when the engine can't go on, drawn by the CPU into a
 * plain pixel buffer, so it works when Vulkan is what failed. Pixels are
 * 32-bit RGBA (red in the lowest byte); `stride` is in pixels.
 *
 * `header` (the error) is drawn from the top; `body` (the recent log) fills
 * the rest, and when it doesn't fit its first lines are dropped so the most
 * recent ones stay visible. Lines are separated by '\n'; long ones wrap.
 */
void error_screen_draw(uint32_t* pixels, int width, int height, int stride, const char* header, const char* body);

#endif
