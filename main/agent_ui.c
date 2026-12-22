#include "agent_ui.h"
#include "agent.h"
#include "agent_choose.h"
#include "agent_look.h"
#include "settings.h"
#include "board.h"
#include "clock.h"
#include "dash_ui.h"
#include "icons.h"
#include "mascot_view.h"
#include "statusbar.h"
#include "ui.h"
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"

#define C_BG 0x10151b
#define C_BAR 0x1b222b
#define C_TEXT 0xeef2f6
#define C_DIM 0x9aa5b1
#define C_ACCENT 0x41bdf5
#define C_LIVE 0xff5252
#define C_BUTTON 0x2c3642
#define C_GO 0x1f6f9a
#define HEAD_H 56
#define FOOT_H 88
#define SETTLE_MS 1000   // a finger already on its way to something else must not land on Allow

#define MASCOT_W 190      // the mascot, beside the message or the question, never over it
#define MASCOT_H 230

static lv_obj_t *scr, *before, *left_label, *mascot;
static agent_view_t *view;
static agent_mode_t shown_mode;
static uint32_t shown_id, shown_at, ended_at;
#define ENDED_MS 3000

lv_obj_t *agent_ui_screen(void) { return shown_mode == AGENT_SHOW_NOTHING ? NULL : scr; }

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, text);
    return l;
}

static lv_obj_t *box(lv_obj_t *parent, int y, int h) {
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, BOARD_SCREEN_W, h);
    lv_obj_set_pos(o, 0, y);
    return o;
}

static lv_obj_t *button(lv_obj_t *parent, const char *text, uint32_t color, lv_event_cb_t cb) {
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, 220, 64);
    lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_center(label(b, &lv_font_montserrat_28, C_TEXT, text));
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

static void on_dismiss(lv_event_t *e) { agent_dismiss(shown_id); }
static void on_deny(lv_event_t *e) { agent_deny(shown_id); }
static void on_done(lv_event_t *e) { agent_done(shown_id); }
static void on_cancel(lv_event_t *e) { agent_cancel(shown_id); }
static void on_allow(lv_event_t *e) {
    if (ui_touch_is_remote()) { printf("AGENT a remote tap on Allow does not count\n"); return; }
    if (lv_tick_elaps(shown_at) < SETTLE_MS) return;
    agent_allow(shown_id);
}

static void centred(lv_obj_t *l, int y) {
    lv_obj_set_width(l, BOARD_SCREEN_W - 128);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, y);
}

static void left_text(int left) {
    char t[48];
    if (!left_label) return;
    if (left < 0) snprintf(t, sizeof(t), "It waits for your answer.");
    else snprintf(t, sizeof(t), shown_mode == AGENT_SHOW_ASK ? "Closes in %d s" : "Up to %d s more", left);
    if (strcmp(lv_label_get_text(left_label), t)) lv_label_set_text(left_label, t);
}

// It attends to a prompt, listens while it records, and is amber (or red) for a message that waits to be dismissed.
// One that goes by itself is no reason to worry.
static void mascot_add(int y) {
    mascot = mascot_view(scr, MASCOT_W, MASCOT_H, 0.9f, false, C_BG);
    if (mascot) lv_obj_set_pos(mascot, BOARD_SCREEN_W - MASCOT_W - 12, y);
    mascot_view_want(mascot, view->mode == AGENT_SHOW_ASK ? MASCOT_ATTEND : view->mode == AGENT_SHOW_RECORDING ? MASCOT_LISTEN
                             : view->req.urgent ? MASCOT_URGENT : view->req.expires > 0 ? MASCOT_AWAKE : MASCOT_MESSAGE);
}

static void band(int kind);
static void draw(void) {
    char t[AGENT_FROM_MAX + 160];
    lv_obj_clean(scr);
    left_label = mascot = NULL;
    lv_obj_t *head = box(scr, 0, HEAD_H);
    lv_obj_set_style_bg_color(head, lv_color_hex(C_BAR), 0);
    lv_obj_set_style_bg_opa(head, LV_OPA_COVER, 0);
    lv_obj_align(label(head, &mdi_36, C_ACCENT, MDI_ROBOT), LV_ALIGN_LEFT_MID, 24, 0);
    lv_obj_t *from = label(head, &lv_font_montserrat_20, C_TEXT, view->req.from);
    lv_label_set_long_mode(from, LV_LABEL_LONG_DOT);
    lv_obj_set_width(from, 700);
    lv_obj_align(from, LV_ALIGN_LEFT_MID, 76, 0);
    statusbar_add(head, STATUSBAR_PRIVACY_ONLY);   // no way to Settings from here: the prompt stays in view

    if (view->mode == AGENT_SHOW_CHOICES) { agent_choose_draw(scr, HEAD_H, view->id, view->left); return; }
    if (view->mode == AGENT_SHOW_LOOK) { agent_look_draw(scr, HEAD_H); return; }
    lv_obj_t *body = box(scr, HEAD_H, BOARD_SCREEN_H - HEAD_H - (view->mode == AGENT_SHOW_MESSAGE ? FOOT_H : 0));

    if (view->mode == AGENT_SHOW_MESSAGE) {
        lv_obj_t *foot = box(scr, BOARD_SCREEN_H - FOOT_H, FOOT_H);
        lv_obj_set_flex_flow(foot, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(foot, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_width(body, BOARD_SCREEN_W - MASCOT_W - 12);
        lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_all(body, 24, 0);
        lv_obj_set_style_pad_row(body, 12, 0);
        lv_obj_set_scroll_dir(body, LV_DIR_VER);
        if (view->req.title[0]) {
            lv_obj_t *l = label(body, &lv_font_montserrat_40, C_TEXT, view->req.title);
            lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
            lv_obj_set_width(l, BOARD_SCREEN_W - 60 - MASCOT_W);
        }
        lv_obj_t *sg = lv_spangroup_create(body);
        lv_obj_set_size(sg, BOARD_SCREEN_W - 60 - MASCOT_W, LV_SIZE_CONTENT);
        lv_obj_set_style_text_line_space(sg, 6, 0);
        dash_ui_markdown(sg, view->req.text);
        button(foot, "Dismiss", C_BUTTON, on_dismiss);
        mascot_add(BOARD_SCREEN_H - FOOT_H - MASCOT_H - 8);
        return;
    }
    // A request to listen: what the assistant asks, in a card of its own, and below it the panel's own permission, in
    // the panel's colours with a lock: the two must never be mistaken for each other.
    bool ask = view->mode == AGENT_SHOW_ASK;
    lv_obj_t *card = box(body, 16, 230);
    lv_obj_set_width(card, BOARD_SCREEN_W - 48 - MASCOT_W);
    lv_obj_set_x(card, 24);
    lv_obj_set_style_bg_color(card, lv_color_hex(C_BAR), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 20, 0);
    snprintf(t, sizeof(t), "%s asks", view->req.from);
    lv_obj_t *who = label(card, &lv_font_montserrat_20, C_ACCENT, t);
    lv_label_set_long_mode(who, LV_LABEL_LONG_DOT);
    lv_obj_set_width(who, BOARD_SCREEN_W - 96 - MASCOT_W);
    lv_obj_set_pos(who, 24, 18);
    lv_obj_t *q = label(card, &lv_font_montserrat_28, C_TEXT, view->req.text);   // the question, in the assistant's words
    lv_label_set_long_mode(q, LV_LABEL_LONG_DOT);
    lv_obj_set_size(q, BOARD_SCREEN_W - 96 - MASCOT_W, 160);
    lv_obj_set_pos(q, 24, 52);
    mascot_add(HEAD_H + 16);
    band(ask ? 0 : 1);   // BAND_ASK, BAND_RECORDING
}

// The panel's own part, at the bottom: asking for the microphone, recording, or how it ended.
static lv_obj_t *level_bar, *level_note;
typedef enum { BAND_ASK, BAND_RECORDING, BAND_ENDED } band_t;
static void band_draw(band_t kind, const char *result) {
    char t[AGENT_FROM_MAX + 160];
    lv_obj_t *b = box(scr, BOARD_SCREEN_H - 290, 290);
    lv_obj_set_style_bg_color(b, lv_color_hex(kind == BAND_RECORDING ? 0x3a1518 : 0x0f2a3a), 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(b, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(b, 3, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(kind == BAND_RECORDING ? C_LIVE : C_ACCENT), 0);
    const char *glyph = MDI_LOCK, *head = "hapanel: allow the microphone for one answer?";
    uint32_t color = C_ACCENT;
    if (kind == BAND_ASK)
        snprintf(t, sizeof(t), "Allow records your answer, up to %d s, until you pause, and sends it to %s.", view->seconds, view->req.from);
    else if (kind == BAND_RECORDING) {
        glyph = MDI_MICROPHONE; color = C_LIVE; head = "Recording: speak your answer now";
        snprintf(t, sizeof(t), "It stops when you pause. Done sends it, Cancel keeps nothing.");
    } else {
        bool sent = !strcmp(result, "ready");
        glyph = sent ? MDI_CHECK : MDI_CLOSE; color = sent ? C_ACCENT : C_DIM;
        head = sent ? "Sent" : !strcmp(result, "silent") ? "Nothing heard" : !strcmp(result, "denied") ? "Denied"
             : !strcmp(result, "expired") ? "No answer in time" : !strcmp(result, "cancelled") ? "Cancelled" : "Could not record";
        snprintf(t, sizeof(t), sent ? "Your answer went to %s." : "Nothing was kept or sent to %s.", view->req.from);
    }
    lv_obj_align(label(b, &mdi_36, color, glyph), LV_ALIGN_TOP_LEFT, 32, 22);
    lv_obj_t *h = label(b, &lv_font_montserrat_28, C_TEXT, head);
    lv_label_set_long_mode(h, LV_LABEL_LONG_DOT);
    lv_obj_set_width(h, BOARD_SCREEN_W - 120);
    lv_obj_set_pos(h, 84, 24);
    lv_obj_t *d = label(b, &lv_font_montserrat_20, C_DIM, t);
    lv_label_set_long_mode(d, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(d, BOARD_SCREEN_W - 120);
    lv_obj_set_pos(d, 84, 66);
    if (kind != BAND_ENDED) {
        left_label = label(b, &lv_font_montserrat_20, C_DIM, "");
        lv_obj_set_pos(left_label, 84, 124);
        left_text(view->left);
        if (kind == BAND_RECORDING) {   // the level, so they can see it hears them; green while it counts as speech
            level_bar = lv_bar_create(b);
            lv_obj_set_size(level_bar, BOARD_SCREEN_W - 400, 18);
            lv_obj_set_pos(level_bar, 84, 160);
            lv_bar_set_range(level_bar, 0, 100);
            lv_obj_set_style_bg_color(level_bar, lv_color_hex(0x55303a), 0);
            lv_obj_set_style_bg_color(level_bar, lv_color_hex(C_LIVE), LV_PART_INDICATOR);
            level_note = label(b, &lv_font_montserrat_20, C_DIM, "Listening for your voice");
            lv_obj_set_pos(level_note, BOARD_SCREEN_W - 300, 156);
        }
        lv_obj_t *foot = box(b, 290 - FOOT_H, FOOT_H);
        lv_obj_set_flex_flow(foot, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(foot, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(foot, 48, 0);
        if (kind == BAND_ASK) { button(foot, "Deny", C_BUTTON, on_deny); button(foot, "Allow", C_GO, on_allow); }
        else { button(foot, "Cancel", C_BUTTON, on_cancel); button(foot, "Done", C_GO, on_done); }
    }
}
static void band(int kind) { band_draw((band_t)kind, NULL); }

static void tick(lv_timer_t *timer) {
    uint32_t id; int left;
    agent_mode_t mode = agent_view(&id, &left);
    if (mode == shown_mode && id == shown_id) {
        left_text(left);
        if (mode == AGENT_SHOW_CHOICES) agent_choose_left(left);
        if (mode == AGENT_SHOW_LOOK) agent_look_draw_tick(left);
        agent_look_seen(mode == AGENT_SHOW_LOOK && lv_screen_active() == scr);   // drawn, and nothing in front of it
        if (mode == AGENT_SHOW_RECORDING && level_bar) {
            bool speech;
            lv_bar_set_value(level_bar, agent_level(&speech), LV_ANIM_OFF);
            lv_obj_set_style_bg_color(level_bar, lv_color_hex(speech ? 0x3fbf6f : C_LIVE), LV_PART_INDICATOR);
            settings_set_text(level_note, speech ? "Hearing you" : "Listening for your voice");
        }
        return;
    }
    level_bar = level_note = NULL;
    if (mode != AGENT_SHOW_LOOK) agent_look_seen(false);
    lv_obj_t *active = lv_screen_active();
    if (mode == AGENT_SHOW_NOTHING && (shown_mode == AGENT_SHOW_ASK || shown_mode == AGENT_SHOW_RECORDING) && !ended_at) {
        // How it ended stays a moment, in the panel's band, instead of the screen just going away.
        ended_at = lv_tick_get();
        mascot_view_want(mascot, MASCOT_AWAKE);
        band_draw(BAND_ENDED, agent_listen_result(shown_id));
        printf("UI agent ended %s\n", agent_listen_result(shown_id));
        return;
    }
    if (mode == AGENT_SHOW_NOTHING && ended_at && lv_tick_elaps(ended_at) < ENDED_MS) return;
    ended_at = 0;
    if (mode == AGENT_SHOW_NOTHING) {
        shown_mode = mode; shown_id = 0;
        if (active == scr) lv_screen_load(before && lv_obj_is_valid(before) ? before : ui_main_screen());
        lv_obj_clean(scr);
        left_label = mascot = NULL;
        memset(view, 0, sizeof(*view));
        printf("UI agent closed\n");
        return;
    }
    ended_at = 0;
    agent_view_full(view);
    if (view->mode == AGENT_SHOW_NOTHING) return;   // it ended in between: the next tick
    if (active != scr && shown_mode == AGENT_SHOW_NOTHING) before = active == ui_status_screen() ? NULL : clock_behind(active);
    shown_mode = view->mode; shown_id = view->id; shown_at = lv_tick_get();
    draw();
    if (active != scr) lv_screen_load(scr);
    static const char *const names[] = {"nothing", "message", "ask", "recording", "choices", "look"};
    printf("UI agent %s\n", names[shown_mode]);
}

void agent_ui_start(void) {
    view = heap_caps_calloc(1, sizeof(*view), MALLOC_CAP_SPIRAM);
    if (!view) return;
    scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_timer_create(tick, 150, NULL);
}
