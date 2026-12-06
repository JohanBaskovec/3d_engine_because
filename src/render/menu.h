#ifndef ENGINE_MENU_H
#define ENGINE_MENU_H

#include <stdbool.h>
#include <stdint.h>

/*
 * A list to choose from, drawn over the picture by the overlay: the model
 * menu (the demo scene, the models, a file to open, the gyroscope). It's laid
 * out for fingers: rows about an eighth of the screen's short side, in the
 * middle of the screen, as many as fit; when there are more, the last row
 * turns the page. This file is the layout and the hit test, plain CPU code
 * the app (to know what a tap chose) and the overlay (to draw it) share.
 */

#define MENU_ITEMS_MAX 80
#define MENU_ITEM_LENGTH 64
#define MENU_OUTSIDE (-1) /* a tap outside the panel */
#define MENU_MORE (-2)    /* the page-turning row */

typedef struct Menu {
    bool open;
    char items[MENU_ITEMS_MAX][MENU_ITEM_LENGTH];
    uint32_t count;
    int32_t highlight; /* drawn lit (the current model, or the keyboard's row); -1 = none */
    uint32_t first;    /* the first item on the page shown */
} Menu;

/* Where everything goes on a screen of width x height pixels (as the user
 * holds it, origin top left). */
typedef struct MenuLayout {
    float x, y, width;  /* the panel's top left corner and width */
    float row_height;
    float scale;        /* font units to pixels (stb_easy_font) */
    float pad;          /* text's distance from a row's left edge */
    uint32_t rows;      /* rows on screen, the page-turning one included */
    uint32_t per_page;  /* items on a page */
    bool more;          /* the last row turns the page */
} MenuLayout;

void menu_clear(Menu* menu);
void menu_add(Menu* menu, const char* text); /* cut to fit; ignored once full */
MenuLayout menu_layout(const Menu* menu, float width, float height);
/* What a tap at (x, y) hits: an item's index, MENU_MORE or MENU_OUTSIDE. */
int32_t menu_hit(const Menu* menu, const MenuLayout* layout, float x, float y);
/* The next page, round to the first after the last. */
void menu_next_page(Menu* menu, const MenuLayout* layout);
/* Moves the highlight by `step` rows (keyboard), wrapping, and turns to its page. */
void menu_move(Menu* menu, const MenuLayout* layout, int step);
/* Turns to the page the highlight is on. */
void menu_show_highlight(Menu* menu, const MenuLayout* layout);

#endif
