#include "render/overlay.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "stb/stb_easy_font.h"

/* stb_easy_font writes quads of 4 vertices: x, y, z as floats, then 4 bytes
 * of colour. It uses about 270 bytes per character. */
#define FONT_VERTEX_SIZE (3 * sizeof(float) + 4)
#define FONT_QUAD_SIZE (4 * FONT_VERTEX_SIZE)
#define FONT_SCRATCH_SIZE (OVERLAY_TEXT_MAX * 300)
/* The text and its background, then the menu: its panel, its lit row, and
 * a page of items (each at most MENU_ITEM_LENGTH characters, so a page is
 * far less than a scratch buffer's worth). */
#define MAX_QUADS (2 * (FONT_SCRATCH_SIZE / FONT_QUAD_SIZE) + 2 + OVERLAY_LINES_MAX)

/* What we draw: two triangles per quad, as there are no quads in Vulkan. */
typedef struct OverlayVertex {
    float x, y;       /* in screen pixels, as the user sees the screen: origin top left */
    uint8_t rgba[4];
} OverlayVertex;

typedef struct OverlayPush {
    float to_ndc[2];   /* 2 / screen size: pixels to the -1..1 range */
    float rotation[2]; /* cos, sin of the pre-rotation */
} OverlayPush;

static uint8_t* g_scratch; /* stb_easy_font's output, shared by every overlay */

void overlay_create(GpuContext* ctx, Overlay* overlay) {
    memset(overlay, 0, sizeof(*overlay));
    if (!g_scratch) g_scratch = malloc(FONT_SCRATCH_SIZE);
    if (!g_scratch) FATAL("Out of memory for the overlay");
    for (uint32_t i = 0; i < OVERLAY_FRAMES; ++i) {
        gpu_buffer_create(ctx, MAX_QUADS * 6 * sizeof(OverlayVertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          &overlay->vertices[i]);
    }
}

void overlay_destroy(GpuContext* ctx, Overlay* overlay) {
    for (uint32_t i = 0; i < OVERLAY_FRAMES; ++i) gpu_buffer_destroy(ctx, &overlay->vertices[i]);
    free(g_scratch);
    g_scratch = NULL;
}

void overlay_create_pipeline(GpuContext* ctx, Overlay* overlay, VkRenderPass pass) {
    VkVertexInputBindingDescription binding = {0, sizeof(OverlayVertex), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attributes[2] = {
        {0, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(OverlayVertex, x)},
        /* UNORM: the bytes 0..255 reach the shader as 0..1. */
        {1, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(OverlayVertex, rgba)},
    };
    VkPushConstantRange push = {.stageFlags = VK_SHADER_STAGE_VERTEX_BIT, .size = sizeof(OverlayPush)};
    PipelineDesc desc = {
        .vertex_shader_path = SHADER_DIR "/overlay.vert.spv",
        .fragment_shader_path = SHADER_DIR "/overlay.frag.spv",
        .vertex_bindings = &binding,
        .vertex_binding_count = 1,
        .vertex_attributes = attributes,
        .vertex_attribute_count = 2,
        .push_constant_ranges = &push,
        .push_constant_range_count = 1,
        .render_pass = pass,
        .has_color = true,
        .alpha_blend = true, /* a see-through background behind the text */
    };
    pipeline_create(ctx, &desc, &overlay->pipeline);
}

void overlay_destroy_pipeline(GpuContext* ctx, Overlay* overlay) { pipeline_destroy(ctx, &overlay->pipeline); }

void overlay_set_text(Overlay* overlay, const char* text) {
    if (!text) text = "";
    size_t n = strlen(text);
    if (n >= OVERLAY_TEXT_MAX) n = OVERLAY_TEXT_MAX - 1;
    memcpy(overlay->text, text, n);
    overlay->text[n] = '\0';
}

void overlay_set_lines(Overlay* overlay, const OverlayLine* lines, uint32_t count) {
    if (count > OVERLAY_LINES_MAX) count = OVERLAY_LINES_MAX;
    if (count) memcpy(overlay->lines, lines, count * sizeof(OverlayLine));
    overlay->line_count = count;
}

void overlay_set_menu(Overlay* overlay, const Menu* menu) {
    if (menu && menu->open) overlay->menu = *menu;
    else overlay->menu.open = false;
}

/* Appends the two triangles of an axis-aligned rectangle. */
static OverlayVertex* push_rect(OverlayVertex* v, float x0, float y0, float x1, float y1, const uint8_t rgba[4]) {
    const float corners[6][2] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y0}, {x1, y1}, {x0, y1}};
    for (int i = 0; i < 6; ++i) {
        v[i].x = corners[i][0];
        v[i].y = corners[i][1];
        memcpy(v[i].rgba, rgba, 4);
    }
    return v + 6;
}

/* Appends a segment `width` pixels wide: a long thin rectangle along it,
 * its corners half the width either side. */
static OverlayVertex* push_line(OverlayVertex* v, const OverlayLine* l, float width, const uint8_t rgba[4]) {
    float dx = l->x1 - l->x0, dy = l->y1 - l->y0;
    float length = sqrtf(dx * dx + dy * dy);
    if (length < 1e-3f) return v;
    float nx = -dy / length * 0.5f * width, ny = dx / length * 0.5f * width; /* across it */
    const float corners[6][2] = {{l->x0 + nx, l->y0 + ny}, {l->x1 + nx, l->y1 + ny}, {l->x1 - nx, l->y1 - ny},
                                 {l->x0 + nx, l->y0 + ny}, {l->x1 - nx, l->y1 - ny}, {l->x0 - nx, l->y0 - ny}};
    for (int i = 0; i < 6; ++i) {
        v[i].x = corners[i][0];
        v[i].y = corners[i][1];
        memcpy(v[i].rgba, rgba, 4);
    }
    return v + 6;
}

/* Appends `text`'s strokes with their top left at (x, y), `scale` pixels per
 * font unit, without going past `end`. */
static OverlayVertex* push_text(OverlayVertex* v, const OverlayVertex* end, const char* text, float x, float y,
                                float scale, const uint8_t rgba[4]) {
    int quads = stb_easy_font_print(0.0f, 0.0f, (char*)text, NULL, g_scratch, FONT_SCRATCH_SIZE);
    for (int q = 0; q < quads && v + 6 <= end; ++q) {
        /* Each of stb's quads is a rectangle: its first and third corners
         * are opposite. */
        float a[2], c[2];
        memcpy(a, g_scratch + (size_t)q * FONT_QUAD_SIZE, sizeof(a));
        memcpy(c, g_scratch + (size_t)q * FONT_QUAD_SIZE + 2 * FONT_VERTEX_SIZE, sizeof(c));
        v = push_rect(v, x + a[0] * scale, y + a[1] * scale, x + c[0] * scale, y + c[1] * scale, rgba);
    }
    return v;
}

void overlay_record(Overlay* overlay, VkCommandBuffer cmd, uint32_t frame, VkExtent2D extent, Vec2 rotation) {
    const Menu* menu = &overlay->menu;
    if (!overlay->text[0] && !menu->open && overlay->line_count == 0) return;
    /* Lay the text out on the screen as the user holds it: turned a quarter,
     * the image's width is the screen's height. */
    bool quarter = rotation.y != 0.0f;
    float width = (float)(quarter ? extent.height : extent.width);
    float height = (float)(quarter ? extent.width : extent.height);
    float short_side = width < height ? width : height;
    OverlayVertex* begin = overlay->vertices[frame].mapped;
    const OverlayVertex* end = begin + MAX_QUADS * 6;
    OverlayVertex* v = begin;
    static const uint8_t background[4] = {0, 0, 0, 150};
    static const uint8_t ink[4] = {235, 235, 235, 255};
    static const uint8_t line_ink[4] = {255, 170, 40, 255};
    float line_width = fmaxf(1.0f, floorf(short_side / 500.0f));
    for (uint32_t i = 0; i < overlay->line_count; ++i) v = push_line(v, &overlay->lines[i], line_width, line_ink);
    if (overlay->text[0]) {
        /* About 30 lines fit on the short side, whatever the screen's density;
         * whole pixels per font unit keep the strokes crisp. */
        float scale = (float)(int)(short_side / 360.0f);
        if (scale < 1.0f) scale = 1.0f;
        /* Away from the rounded corners of phone screens. */
        float margin = short_side * 0.04f;
        float pad = 3.0f * scale;
        float text_w = (float)stb_easy_font_width(overlay->text) * scale;
        float text_h = (float)stb_easy_font_height(overlay->text) * scale;
        v = push_rect(v, margin, margin, margin + text_w + 2.0f * pad, margin + text_h + 2.0f * pad, background);
        v = push_text(v, end, overlay->text, margin + pad, margin + pad, scale, ink);
    }
    if (menu->open) {
        static const uint8_t panel[4] = {20, 22, 26, 225};
        static const uint8_t lit[4] = {70, 110, 170, 235};
        static const uint8_t dim[4] = {170, 175, 185, 255};
        MenuLayout l = menu_layout(menu, width, height);
        v = push_rect(v, l.x, l.y, l.x + l.width, l.y + (float)l.rows * l.row_height, panel);
        for (uint32_t row = 0; row < l.rows; ++row) {
            float y = l.y + (float)row * l.row_height;
            bool more = l.more && row == l.rows - 1;
            uint32_t item = menu->first + row;
            if (!more && item >= menu->count) break;
            if (!more && (int32_t)item == menu->highlight) {
                v = push_rect(v, l.x, y, l.x + l.width, y + l.row_height, lit);
            }
            /* Capitals are 7 units tall: centred in the row. */
            float text_y = floorf(y + 0.5f * (l.row_height - 7.0f * l.scale));
            v = push_text(v, end, more ? "more..." : menu->items[item], l.x + l.pad, text_y, l.scale, more ? dim : ink);
        }
    }
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, overlay->pipeline.handle);
    VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &overlay->vertices[frame].handle, &offset);
    OverlayPush push = {{2.0f / width, 2.0f / height}, {rotation.x, rotation.y}};
    vkCmdPushConstants(cmd, overlay->pipeline.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(push), &push);
    vkCmdDraw(cmd, (uint32_t)(v - begin), 1, 0, 0);
}
