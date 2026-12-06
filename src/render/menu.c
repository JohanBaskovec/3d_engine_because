#include "render/menu.h"

#include <math.h>
#include <string.h>

#include "stb/stb_easy_font.h"

void menu_clear(Menu* menu) {
    bool open = menu->open;
    memset(menu, 0, sizeof(*menu));
    menu->open = open;
    menu->highlight = -1;
}

void menu_add(Menu* menu, const char* text) {
    if (menu->count == MENU_ITEMS_MAX) return;
    char* item = menu->items[menu->count++];
    size_t n = strlen(text);
    if (n >= MENU_ITEM_LENGTH) n = MENU_ITEM_LENGTH - 1;
    memcpy(item, text, n);
    item[n] = '\0';
}

MenuLayout menu_layout(const Menu* menu, float width, float height) {
    MenuLayout l = {0};
    float short_side = fminf(width, height);
    /* Rows a finger can hit: an eighth of the short side (about 1 cm on a
     * phone held sideways), never less than 24 pixels. */
    l.row_height = fmaxf(floorf(short_side / 8.0f), 24.0f);
    /* stb_easy_font's capitals are 7 units tall: about a third of the row,
     * in whole pixels per unit to keep the strokes crisp. */
    l.scale = fmaxf(floorf(l.row_height * 0.33f / 7.0f), 1.0f);
    l.pad = 0.4f * l.row_height;
    float margin = 0.05f * short_side;
    uint32_t fit = (uint32_t)fmaxf(floorf((height - 2.0f * margin) / l.row_height), 2.0f);
    l.more = menu->count > fit;
    l.rows = l.more ? fit : menu->count;
    l.per_page = l.more ? fit - 1 : menu->count;
    /* As wide as the widest item, within reason. */
    float widest = 0.0f;
    for (uint32_t i = 0; i < menu->count; ++i) {
        float w = (float)stb_easy_font_width((char*)menu->items[i]) * l.scale;
        if (w > widest) widest = w;
    }
    l.width = fminf(fmaxf(widest + 2.0f * l.pad, 0.4f * width), width - 2.0f * margin);
    l.x = floorf(0.5f * (width - l.width));
    l.y = floorf(0.5f * (height - (float)l.rows * l.row_height));
    return l;
}

int32_t menu_hit(const Menu* menu, const MenuLayout* layout, float x, float y) {
    if (x < layout->x || x >= layout->x + layout->width || y < layout->y) return MENU_OUTSIDE;
    uint32_t row = (uint32_t)((y - layout->y) / layout->row_height);
    if (row >= layout->rows) return MENU_OUTSIDE;
    if (layout->more && row == layout->rows - 1) return MENU_MORE;
    uint32_t item = menu->first + row;
    return item < menu->count ? (int32_t)item : MENU_OUTSIDE;
}

void menu_next_page(Menu* menu, const MenuLayout* layout) {
    menu->first += layout->per_page;
    if (menu->first >= menu->count) menu->first = 0;
}

void menu_show_highlight(Menu* menu, const MenuLayout* layout) {
    if (menu->highlight < 0 || layout->per_page == 0) return;
    menu->first = (uint32_t)menu->highlight / layout->per_page * layout->per_page;
}

void menu_move(Menu* menu, const MenuLayout* layout, int step) {
    if (menu->count == 0) return;
    int32_t n = (int32_t)menu->count;
    int32_t h = menu->highlight < 0 ? (step > 0 ? -1 : 0) : menu->highlight;
    menu->highlight = ((h + step) % n + n) % n;
    menu_show_highlight(menu, layout);
}
