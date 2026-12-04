#include "platform/error_screen.h"

#include <stdlib.h>
#include <string.h>

/* stb_easy_font builds each character out of a few rectangles (it was made
 * for quick debug text in 3D apps). We don't need a GPU to draw rectangles:
 * each one just fills a block of pixels. */
#include "stb/stb_easy_font.h"

#define RGBA(r, g, b) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16 | 0xFF000000u)
#define BACKGROUND RGBA(48, 12, 16)
#define HEADER_COLOR RGBA(255, 236, 160)
#define BODY_COLOR RGBA(214, 214, 214)

#define FONT_LINE_HEIGHT 12   /* stb_easy_font's line spacing, in font units */
#define MAX_LINE_CHARS 400
#define VERTEX_BUFFER_SIZE (MAX_LINE_CHARS * 300) /* about 270 bytes per character */

typedef struct Canvas {
    uint32_t* pixels;
    int width, height, stride;
    int scale;  /* screen pixels per font unit */
    int margin; /* in screen pixels */
    char* vertices;
} Canvas;

typedef struct Lines {
    char (*text)[MAX_LINE_CHARS + 1];
    int count, capacity;
} Lines;

static void fill_rect(const Canvas* c, int x0, int y0, int x1, int y1, uint32_t color) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > c->width) x1 = c->width;
    if (y1 > c->height) y1 = c->height;
    for (int y = y0; y < y1; ++y) {
        uint32_t* row = c->pixels + (size_t)y * (size_t)c->stride;
        for (int x = x0; x < x1; ++x) row[x] = color;
    }
}

/* One line of text with its top-left corner at (x, y) in screen pixels. */
static void draw_text(const Canvas* c, int x, int y, char* text, uint32_t color) {
    int quads = stb_easy_font_print(0.0f, 0.0f, text, NULL, c->vertices, VERTEX_BUFFER_SIZE);
    /* Each vertex: x, y, z as floats, then 4 bytes of colour. */
    const int vertex_size = 3 * (int)sizeof(float) + 4;
    for (int q = 0; q < quads; ++q) {
        float min_x = 1e9f, min_y = 1e9f, max_x = -1e9f, max_y = -1e9f;
        for (int v = 0; v < 4; ++v) {
            float p[2];
            memcpy(p, c->vertices + (q * 4 + v) * vertex_size, sizeof(p));
            if (p[0] < min_x) min_x = p[0];
            if (p[0] > max_x) max_x = p[0];
            if (p[1] < min_y) min_y = p[1];
            if (p[1] > max_y) max_y = p[1];
        }
        fill_rect(c, x + (int)(min_x * (float)c->scale), y + (int)(min_y * (float)c->scale),
                  x + (int)(max_x * (float)c->scale), y + (int)(max_y * (float)c->scale), color);
    }
}

static void add_line(Lines* lines, const char* start, size_t length) {
    if (lines->count == lines->capacity) {
        int capacity = lines->capacity ? lines->capacity * 2 : 64;
        void* grown = realloc(lines->text, (size_t)capacity * sizeof(*lines->text));
        if (!grown) return;
        lines->text = grown;
        lines->capacity = capacity;
    }
    if (length > MAX_LINE_CHARS) length = MAX_LINE_CHARS;
    memcpy(lines->text[lines->count], start, length);
    lines->text[lines->count][length] = '\0';
    lines->count++;
}

/* Splits `text` at newlines, and wraps lines wider than `max_width` font
 * units (the font is proportional, so it measures rather than counts). */
static void split_lines(Lines* lines, const char* text, int max_width) {
    char buffer[MAX_LINE_CHARS + 1];
    while (*text) {
        size_t length = strcspn(text, "\n");
        const char* line = text;
        do {
            /* The longest prefix that fits, at least one character. */
            size_t fit = 0;
            while (fit < length && fit < MAX_LINE_CHARS) {
                memcpy(buffer, line, fit + 1);
                buffer[fit + 1] = '\0';
                if (fit > 0 && stb_easy_font_width(buffer) > max_width) break;
                ++fit;
            }
            add_line(lines, line, fit);
            line += fit;
            length -= fit;
        } while (length > 0);
        text = line;
        if (*text == '\n') ++text;
    }
}

void error_screen_draw(uint32_t* pixels, int width, int height, int stride, const char* header, const char* body) {
    Canvas c = {.pixels = pixels, .width = width, .height = height, .stride = stride};
    /* About 30 lines on screen, whatever its resolution. */
    int short_side = width < height ? width : height;
    c.scale = short_side / (30 * FONT_LINE_HEIGHT);
    if (c.scale < 1) c.scale = 1;
    c.margin = 2 * FONT_LINE_HEIGHT * c.scale / 3;
    fill_rect(&c, 0, 0, width, height, BACKGROUND);

    c.vertices = malloc(VERTEX_BUFFER_SIZE);
    if (!c.vertices) return;
    int max_width = (width - 2 * c.margin) / c.scale;
    Lines head = {0}, log = {0};
    split_lines(&head, header, max_width);
    split_lines(&log, body, max_width);

    int line_height = FONT_LINE_HEIGHT * c.scale;
    int rows = (height - 2 * c.margin) / line_height;
    int y = c.margin;
    for (int i = 0; i < head.count && rows > 0; ++i, --rows, y += line_height) {
        draw_text(&c, c.margin, y, head.text[i], HEADER_COLOR);
    }
    if (rows > 1) { /* a blank line, then as much of the end of the log as fits */
        --rows;
        y += line_height;
        int first = log.count > rows ? log.count - rows : 0;
        for (int i = first; i < log.count; ++i, y += line_height) draw_text(&c, c.margin, y, log.text[i], BODY_COLOR);
    }
    free(head.text);
    free(log.text);
    free(c.vertices);
}
