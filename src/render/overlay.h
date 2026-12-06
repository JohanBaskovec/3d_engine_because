#ifndef ENGINE_OVERLAY_H
#define ENGINE_OVERLAY_H

#include "math/vmath.h"
#include "render/gpu_resources.h"
#include "render/menu.h"
#include "render/pipeline.h"

/*
 * A few lines of text drawn over the finished picture: frame rate, GPU time
 * per pass, the quality preset. A phone has no window title to put them in.
 *
 * The text is turned into triangles on the CPU each frame with
 * stb_easy_font, which builds every character out of a few rectangles, so
 * there is no font texture: one vertex buffer and one draw, in the final
 * pass, straight into the swapchain image.
 */

#define OVERLAY_FRAMES 2      /* = FRAMES_IN_FLIGHT: each frame fills its own vertex buffer */
#define OVERLAY_TEXT_MAX 1024 /* characters, newlines included */
#define OVERLAY_LINES_MAX 32  /* segments: the scene editor's box round what's selected */

/* A segment from (x0, y0) to (x1, y1), in pixels of the screen as the user
 * holds it, origin top left (as Controls' tap_x, tap_y). */
typedef struct OverlayLine {
    float x0, y0, x1, y1;
} OverlayLine;

typedef struct Overlay {
    Pipeline pipeline;
    GpuBuffer vertices[OVERLAY_FRAMES]; /* persistently mapped */
    char text[OVERLAY_TEXT_MAX];        /* "" = nothing drawn */
    Menu menu;                          /* drawn over everything while open */
    OverlayLine lines[OVERLAY_LINES_MAX];
    uint32_t line_count;
} Overlay;

void overlay_create(GpuContext* ctx, Overlay* overlay);
void overlay_destroy(GpuContext* ctx, Overlay* overlay);
/* The pipeline draws into `pass`, the final pass's (any pass with the same
 * colour format and no depth). Rebuilt when the swapchain format changes. */
void overlay_create_pipeline(GpuContext* ctx, Overlay* overlay, VkRenderPass pass);
void overlay_destroy_pipeline(GpuContext* ctx, Overlay* overlay);

void overlay_set_text(Overlay* overlay, const char* text);
/* Segments to draw under the text (copied; at most OVERLAY_LINES_MAX). */
void overlay_set_lines(Overlay* overlay, const OverlayLine* lines, uint32_t count);
/* The menu to draw (copied), or NULL for none. */
void overlay_set_menu(Overlay* overlay, const Menu* menu);

/* Draws the segments, the text at the top left of the screen, as the user
 * sees it, and the menu in the middle (laid out by menu_layout), inside
 * a render pass that's already begun on a swapchain image of `extent`.
 * `rotation` is the cos and sin of the pre-rotation drawn into the image
 * (see swapchain.h): the text is turned with the rest of the picture. */
void overlay_record(Overlay* overlay, VkCommandBuffer cmd, uint32_t frame, VkExtent2D extent, Vec2 rotation);

#endif
