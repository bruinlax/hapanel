#include "agent_choose.h"
#include "board.h"
#include "icons.h"
#include "mascot_view.h"
#include "ui.h"
#include <stdio.h>
#include <string.h>

#define C_BG 0x10151b
#define C_BAR 0x1b222b
#define C_TEXT 0xeef2f6
#define C_DIM 0x9aa5b1
#define C_ACCENT 0x41bdf5
#define C_BUTTON 0x2c3642
#define C_GO 0x1f6f9a
#define SETTLE_MS 1000   // a finger already on its way to something else must not answer
#define SIDE 24
#define GAP 12
#define FOOT_H 68
#define CHOICES_H 270    // one column for up to 3, two columns for more: never more than 3 rows
#define MASCOT_W 150

static uint32_t shown_id, shown_at;
static lv_obj_t *left_label, *grid, *mascot;

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h) {
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_pos(o, x, y);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, text);
    return l;
}

// Wrapped text no larger than w x h: in the large font, or in the small one when it needs the room.
static lv_obj_t *fitted(lv_obj_t *parent, const char *text, int w, int h) {
    lv_point_t size;
    lv_text_get_size(&size, text, &lv_font_montserrat_28, 0, 0, w, LV_TEXT_FLAG_NONE);
    const lv_font_t *font = size.y <= h ? &lv_font_montserrat_28 : &lv_font_montserrat_20;
    lv_text_get_size(&size, text, font, 0, 0, w, LV_TEXT_FLAG_NONE);
    lv_obj_t *l = label(parent, font, C_TEXT, text);
    lv_label_set_long_mode(l, size.y <= h ? LV_LABEL_LONG_WRAP : LV_LABEL_LONG_DOT);
    lv_obj_set_size(l, w, size.y <= h ? size.y : h);
    return l;
}

static lv_obj_t *button(lv_obj_t *parent, int x, int y, int w, int h) {
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_pad_all(b, 0, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_BUTTON), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    return b;
}

static void on_choice(lv_event_t *e) {
    if (ui_touch_is_remote()) { printf("AGENT a remote tap on a choice does not count\n"); return; }
    if (lv_tick_elaps(shown_at) < SETTLE_MS) return;
    lv_obj_t *picked = lv_event_get_current_target_obj(e);
    if (!agent_choose_pick(shown_id, (int)lv_obj_get_index(picked) + 1)) return;
    lv_obj_set_style_bg_color(picked, lv_color_hex(C_GO), 0);
    lv_obj_set_style_border_width(picked, 3, 0);
    lv_obj_set_style_border_color(picked, lv_color_hex(C_ACCENT), 0);
    for (uint32_t i = 0; i < lv_obj_get_child_count(grid); i++) {
        lv_obj_t *b = lv_obj_get_child(grid, i);
        if (b != picked) lv_obj_set_style_opa(b, LV_OPA_40, 0);
    }
    lv_label_set_text(left_label, "");
    mascot_view_want(mascot, MASCOT_AWAKE);
    mascot_view_please();
}

static void on_dismiss(lv_event_t *e) {
    (void)e;
    if (lv_tick_elaps(shown_at) >= SETTLE_MS) agent_choose_dismiss(shown_id);
}

void agent_choose_left(int left) {
    char t[48];
    if (!agent_choose_waiting()) return;   // picked: nothing left to wait for
    if (left < 0) snprintf(t, sizeof(t), "It waits for your answer.");
    else snprintf(t, sizeof(t), "Closes in %d s", left);
    if (strcmp(lv_label_get_text(left_label), t)) lv_label_set_text(left_label, t);
}

void agent_choose_draw(lv_obj_t *scr, int top, uint32_t id, int left) {
    agent_question_t q;
    char t[AGENT_FROM_MAX + 16];
    agent_choose_get(&q);
    shown_id = id; shown_at = lv_tick_get();
    int foot_y = BOARD_SCREEN_H - FOOT_H, grid_y = foot_y - CHOICES_H, wide = BOARD_SCREEN_W - 2 * SIDE;

    // The question, in the assistant's words, in a card headed with its name, as when it asks to listen.
    int card_h = grid_y - top - 2 * GAP, card_w = wide - MASCOT_W - GAP;
    lv_obj_t *card = box(scr, SIDE, top + GAP, card_w, card_h);
    lv_obj_set_style_bg_color(card, lv_color_hex(C_BAR), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 20, 0);
    snprintf(t, sizeof(t), "%s asks", q.from);
    lv_obj_t *who = label(card, &lv_font_montserrat_20, C_ACCENT, t);
    lv_label_set_long_mode(who, LV_LABEL_LONG_DOT);
    lv_obj_set_size(who, card_w - 48, 24);
    lv_obj_set_pos(who, 24, 10);
    lv_obj_set_pos(fitted(card, q.text, card_w - 48, card_h - 44), 24, 38);
    mascot = mascot_view(scr, MASCOT_W, card_h, 0.7f, false, C_BG);
    if (mascot) { lv_obj_set_pos(mascot, BOARD_SCREEN_W - SIDE - MASCOT_W, top + GAP); mascot_view_want(mascot, MASCOT_ATTEND); }

    grid = box(scr, SIDE, grid_y, wide, CHOICES_H);
    int cols = q.count > 3 ? 2 : 1, rows = (q.count + cols - 1) / cols;
    for (int i = 0; i < q.count; i++) {
        int w = (wide - GAP * (cols - 1)) / cols, h = (CHOICES_H - GAP * (rows - 1)) / rows;
        lv_obj_t *b = button(grid, i % cols * (w + GAP), i / cols * (h + GAP), w, h);
        lv_obj_t *l = fitted(b, q.choices[i], w - 32, h - 8);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(l);
        lv_obj_add_event_cb(b, on_choice, LV_EVENT_CLICKED, NULL);
    }
    memset(&q, 0, sizeof(q));

    left_label = label(scr, &lv_font_montserrat_20, C_DIM, "");
    lv_obj_set_pos(left_label, SIDE + 4, foot_y + 24);
    agent_choose_left(left);
    lv_obj_t *no = button(scr, BOARD_SCREEN_W - SIDE - 150, foot_y + 11, 150, 46);
    lv_obj_center(label(no, &lv_font_montserrat_20, C_TEXT, "Dismiss"));
    lv_obj_add_event_cb(no, on_dismiss, LV_EVENT_CLICKED, NULL);
}
