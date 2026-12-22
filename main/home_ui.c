#include "home_ui.h"
#include "app.h"
#include "board.h"
#include "icons.h"
#include "statusbar.h"
#include <string.h>

#define C_BG 0x10151b
#define C_TEXT 0xeef2f6
#define C_DIM 0x8b97a4
#define TILE 184
#define TILE_GAP (APP_COUNT > 3 ? 56 : 96)   // room for five
#define MAX_TILES 5

static lv_obj_t *home, *note[MAX_TILES];

lv_obj_t *home_ui_screen(void) { return home; }

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, text);
    return l;
}

static void on_app(lv_event_t *e) { ui_open((ui_app_t)(intptr_t)lv_event_get_user_data(e)); }

static void tick(lv_timer_t *timer) {
    (void)timer;
    if (lv_screen_active() != home) return;
    char t[96];
    for (int i = 0; i < APP_COUNT && i < MAX_TILES; i++) {
        t[0] = 0;
        if (APPS[i]->state) APPS[i]->state(t, sizeof(t));
        if (strcmp(lv_label_get_text(note[i]), t)) lv_label_set_text(note[i], t);
    }
}

void home_ui_start(void) {
    home = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(home, lv_color_hex(C_BG), 0);
    lv_obj_set_scrollable(home, false);
    lv_obj_t *b = lv_obj_create(home);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, BOARD_SCREEN_W, STATUSBAR_H);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    statusbar_add(b, STATUSBAR_FULL);
    int n = APP_COUNT < MAX_TILES ? APP_COUNT : MAX_TILES;
    for (int at = 0; at < n; at++) {
        const app_t *a = APPS[at];
        int x = (BOARD_SCREEN_W - n * TILE - (n - 1) * TILE_GAP) / 2 + at * (TILE + TILE_GAP), y = 170;
        lv_obj_t *t = lv_button_create(home);
        lv_obj_set_size(t, TILE, TILE);
        lv_obj_set_pos(t, x, y);
        lv_obj_set_style_radius(t, 40, 0);
        lv_obj_set_style_bg_color(t, lv_color_hex(a->color), 0);
        lv_obj_set_style_shadow_width(t, 0, 0);
        lv_obj_add_event_cb(t, on_app, LV_EVENT_CLICKED, (void *)(intptr_t)a->id);
        lv_obj_center(label(t, &mdi_96, 0xffffff, a->glyph));
        lv_obj_t *name = label(home, &lv_font_montserrat_28, C_TEXT, a->name);
        lv_obj_align_to(name, t, LV_ALIGN_OUT_BOTTOM_MID, 0, 18);
        note[at] = label(home, &lv_font_montserrat_20, C_DIM, "");
        lv_label_set_long_mode(note[at], LV_LABEL_LONG_DOT);
        lv_obj_set_size(note[at], TILE + TILE_GAP - 16, 24);
        lv_obj_set_style_text_align(note[at], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(note[at], x + TILE / 2 - (TILE + TILE_GAP - 16) / 2, y + TILE + 60);
    }
    lv_timer_create(tick, 250, NULL);
}
