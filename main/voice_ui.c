#include "voice_ui.h"
#include "board.h"
#include "clock.h"
#include "icons.h"
#include "status.h"
#include "agent.h"
#include <stdio.h>
#include <string.h>
#include "lvgl.h"

#define C_CARD 0x1b222b
#define C_TEXT 0xeef2f6
#define C_DIM 0x8b97a4
#define C_LIVE 0xff5252
#define C_ACCENT 0x41bdf5
#define C_BAD 0xffb74d
#define KEEP_MS 7000   // the answer or the reason stays this long after the turn

static lv_obj_t *card, *icon, *title, *line;

static void set_text(lv_obj_t *l, const char *t) { if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t); }
static void on_tap(lv_event_t *e) { (void)e; lv_obj_add_flag(card, LV_OBJ_FLAG_HIDDEN); }

static void tick(lv_timer_t *t) {
    (void)t;
    static voice_state_t was = VOICE_IDLE;
    static uint32_t idle_at;
    static bool dismissed;
    status_t s;
    status_get(&s);
    if (agent_owns_voice() || s.voice == VOICE_OFF) s.voice = VOICE_IDLE;   // an assistant's turn, or voice not started yet (boot)   // an assistant's recording or sound: its own prompt says so
    if (s.voice != was) {
        if (was == VOICE_IDLE) dismissed = false;   // a new turn shows again, even after a tap closed the last one
        if (s.voice == VOICE_IDLE) idle_at = lv_tick_get();
        was = s.voice;
    }
    bool show = !dismissed && (s.voice != VOICE_IDLE || (lv_tick_elaps(idle_at) < KEEP_MS && (s.answer[0] || s.voice_error[0])));
    if (!show) { if (!lv_obj_has_flag(card, LV_OBJ_FLAG_HIDDEN)) { lv_obj_add_flag(card, LV_OBJ_FLAG_HIDDEN); dismissed = false; } return; }
    const char *g = MDI_ACCOUNT_VOICE, *h = "", *l = "";
    uint32_t c = C_ACCENT;
    switch (s.voice) {
    case VOICE_RECORDING: g = MDI_MICROPHONE; c = C_LIVE; h = "Listening..."; l = "Say what you need."; break;
    case VOICE_THINKING: h = "Thinking..."; l = s.heard[0] ? s.heard : ""; break;
    case VOICE_SPEAKING: h = s.heard[0] ? s.heard : "Answer"; l = s.answer; break;
    case VOICE_ERROR: g = MDI_ALERT; c = C_BAD; h = "Heard \"Jarvis\""; l = s.voice_error; break;
    default:
        if (s.voice_error[0]) { g = MDI_ALERT; c = C_BAD; h = "Heard \"Jarvis\""; l = s.voice_error; }
        else { h = s.heard[0] ? s.heard : "Answer"; l = s.answer; }
    }
    set_text(icon, g);
    lv_obj_set_style_text_color(icon, lv_color_hex(c), 0);
    set_text(title, h);
    set_text(line, l);
    if (lv_obj_has_flag(card, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_remove_flag(card, LV_OBJ_FLAG_HIDDEN); lv_obj_move_foreground(card);
        printf("UI voice card %s\n", h);
    }
    if (s.voice == VOICE_IDLE || s.voice == VOICE_ERROR) {
        // A tap closes it once the turn is over.
        lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    } else lv_obj_remove_flag(card, LV_OBJ_FLAG_CLICKABLE);
}

void voice_ui_start(void) {
    card = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 760, 150);
    lv_obj_align(card, LV_ALIGN_BOTTOM_MID, 0, -24);
    lv_obj_set_style_bg_color(card, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 24, 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0x2a333d), 0);
    lv_obj_set_style_shadow_width(card, 40, 0);
    lv_obj_set_style_shadow_opa(card, LV_OPA_50, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(card, on_tap, LV_EVENT_CLICKED, NULL);
    icon = lv_label_create(card);
    lv_obj_set_style_text_font(icon, &mdi_96, 0);
    lv_label_set_text(icon, "");
    lv_obj_align(icon, LV_ALIGN_LEFT_MID, 24, 0);
    title = lv_label_create(card);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(C_TEXT), 0);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_set_size(title, 760 - 160 - 24, 36);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 150, 26);
    line = lv_label_create(card);
    lv_obj_set_style_text_font(line, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(line, lv_color_hex(C_DIM), 0);
    lv_label_set_long_mode(line, LV_LABEL_LONG_DOT);
    lv_obj_set_size(line, 760 - 160 - 24, 56);
    lv_obj_align(line, LV_ALIGN_TOP_LEFT, 150, 72);
    lv_label_set_text(title, "");
    lv_label_set_text(line, "");
    lv_obj_add_flag(card, LV_OBJ_FLAG_HIDDEN);
    lv_timer_create(tick, 100, NULL);
}
