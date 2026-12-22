// The screens of the camera for assistants (agent_look.c), on the agents' screen (agent_ui.c).
#include "agent_look.h"
#include "board.h"
#include "camera_dev.h"
#include "clock.h"
#include "icons.h"
#include "mascot_view.h"
#include <stdio.h>
#include <string.h>

#define C_BG 0x10151b
#define C_BAR 0x1b222b
#define C_TEXT 0xeef2f6
#define C_DIM 0x9aa5b1
#define C_ACCENT 0x41bdf5
#define C_LIVE 0xff5252
#define C_BUTTON 0x2c3642
#define C_GO 0x1f6f9a
#define C_STOP 0xa33232
#define SIDE 16
#define MASCOT_W 190
#define MASCOT_H 230
#define BAND_H 290
LV_FONT_DECLARE(clock_mid);       // digits

static look_t l;                  // as it was when the screen was drawn
static lv_obj_t *pic, *count, *left_label, *sent_label;
static lv_image_dsc_t dsc[2];     // two, so that LVGL sees a new source with every picture
static int turn;
static bool have;                 // dsc[turn] is a picture that still exists

static void gone(lv_event_t *e) {
    lv_obj_t **o = lv_event_get_user_data(e);
    if (*o == lv_event_get_target_obj(e)) *o = NULL;
}
static lv_obj_t *watched(lv_obj_t *o, lv_obj_t **var) { *var = o; lv_obj_add_event_cb(o, gone, LV_EVENT_DELETE, var); return o; }

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color, int radius) {
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text) {
    lv_obj_t *o = lv_label_create(parent);
    lv_obj_set_style_text_font(o, font, 0);
    lv_obj_set_style_text_color(o, lv_color_hex(color), 0);
    lv_label_set_text(o, text);
    return o;
}

// Text in a place of its own: cut with dots where it does not fit.
static lv_obj_t *text(lv_obj_t *parent, int x, int y, int w, int h, const lv_font_t *font, uint32_t color, const char *t) {
    lv_obj_t *o = label(parent, font, color, t);
    lv_label_set_long_mode(o, LV_LABEL_LONG_DOT);
    lv_obj_set_size(o, w, h);
    lv_obj_set_pos(o, x, y);
    return o;
}

static void set_text(lv_obj_t *o, const char *t) { if (o && strcmp(lv_label_get_text(o), t)) lv_label_set_text(o, t); }

static void on_button(lv_event_t *e) { agent_look_act(l.id, (look_act_t)(intptr_t)lv_event_get_user_data(e)); }
static void button(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color, const char *t, look_act_t act) {
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_t *o = label(b, &lv_font_montserrat_28, C_TEXT, t);
    lv_obj_set_style_text_align(o, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(o);
    lv_obj_add_event_cb(b, on_button, LV_EVENT_CLICKED, (void *)(intptr_t)act);
}

static void clock_words(char *out, size_t size, int s) { snprintf(out, size, "%d:%02d", s / 60, s % 60); }

// ---------------------------------------------------------------- the picture
void agent_look_picture(const uint16_t *px, int w, int h) {
    if (px) {
        turn = !turn;
        dsc[turn] = (lv_image_dsc_t){.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = w, .h = h, .stride = w * 2},
                                     .data_size = (uint32_t)w * h * 2, .data = (const uint8_t *)px};
    }
    have = px != NULL;
    if (pic) lv_image_set_src(pic, px ? &dsc[turn] : NULL);
}

static void picture(lv_obj_t *scr, int x, int y, int s16, bool keep) {
    int w = CAMERA_W * s16 / 16, h = CAMERA_H * s16 / 16;
    lv_obj_t *b = box(scr, x, y, w, h, 0x000000, 0);
    if (!keep) lv_obj_center(label(b, &lv_font_montserrat_20, C_DIM, "Starting the camera"));
    watched(lv_image_create(b), &pic);
    if (keep && have) lv_image_set_src(pic, &dsc[turn]);
}

// ---------------------------------------------------------------- the panel's own words, at the bottom or alone
static lv_obj_t *band(lv_obj_t *scr, int y, const char *glyph, uint32_t color, const char *head, const char *words) {
    lv_obj_t *b = box(scr, 0, y, BOARD_SCREEN_W, BAND_H, 0x0f2a3a, 0);
    lv_obj_set_style_border_side(b, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(b, 3, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(C_ACCENT), 0);
    lv_obj_set_pos(label(b, &mdi_36, color, glyph), 32, 22);
    text(b, 84, 24, BOARD_SCREEN_W - 120, 36, &lv_font_montserrat_28, C_TEXT, head);
    lv_obj_t *d = text(b, 84, 66, BOARD_SCREEN_W - 120, 52, &lv_font_montserrat_20, C_DIM, words);
    lv_label_set_long_mode(d, LV_LABEL_LONG_WRAP);
    return b;
}

// What the assistant asks, in a card with its name, and below it the panel's own question with a lock: as when it asks to
// listen (agent_ui.c), so that the two are never mistaken for each other.
static void ask(lv_obj_t *scr, int top) {
    char t[AGENT_FROM_MAX + 160], head[80];
    int w = BOARD_SCREEN_W - 48 - MASCOT_W;
    lv_obj_t *card = box(scr, 24, top + 16, w, 226, C_BAR, 20);
    snprintf(t, sizeof(t), "%s asks", l.req.from);
    text(card, 24, 18, w - 48, 24, &lv_font_montserrat_20, C_ACCENT, t);
    text(card, 24, 52, w - 48, 156, &lv_font_montserrat_28, C_TEXT, l.req.text);
    lv_obj_t *m = mascot_view(scr, MASCOT_W, MASCOT_H, 0.9f, false, C_BG);
    if (m) { lv_obj_set_pos(m, BOARD_SCREEN_W - MASCOT_W - 12, top + 16); mascot_view_want(m, MASCOT_ATTEND); }
    if (l.kind == LOOK_WATCH) {
        snprintf(head, sizeof(head), "hapanel: allow the camera for up to %d minute%s?", l.req.minutes, l.req.minutes == 1 ? "" : "s");
        snprintf(t, sizeof(t), "%s gets a picture every %d s, only while the live picture is on this screen. Stop ends it at once.",
                 l.req.from, l.req.every);
    } else {
        snprintf(head, sizeof(head), "hapanel: allow the camera for one picture?");
        snprintf(t, sizeof(t), "Allow shows the live picture here. You take the picture, see it, and press Send. Nothing goes to %s before.", l.req.from);
    }
    lv_obj_t *b = band(scr, BOARD_SCREEN_H - BAND_H, MDI_LOCK, C_ACCENT, head, t);
    watched(label(b, &lv_font_montserrat_20, C_DIM, ""), &left_label);
    lv_obj_set_pos(left_label, 84, 130);
    button(b, 268, 214, 220, 64, C_BUTTON, "Not now", LOOK_REFUSE);
    button(b, 536, 214, 220, 64, C_GO, "Allow", LOOK_ALLOW);
}

static void large(lv_obj_t *scr, int top) {
    char t[AGENT_FROM_MAX + AGENT_ASK_MAX + 80];
    const int x = 832, w = BOARD_SCREEN_W - 832 - SIDE, y = top + 8;
    bool review = l.state == LOOK_REVIEW;
    picture(scr, SIDE, y, LOOK_LARGE, l.state != LOOK_LIVE);
    if (l.state == LOOK_COUNTDOWN) {
        lv_obj_t *disc = box(lv_obj_get_parent(pic), 310, 135, 180, 180, 0x000000, 90);
        lv_obj_set_style_bg_opa(disc, LV_OPA_50, 0);
        watched(label(disc, &clock_mid, C_TEXT, "3"), &count);
        lv_obj_center(count);
    }
    if (review) snprintf(t, sizeof(t), "Exactly this picture goes to %s.", l.kind == LOOK_SHOW ? "the assistant" : l.req.from);
    else snprintf(t, sizeof(t), "%s", l.kind == LOOK_SHOW ? "Hold up what you want to show." : l.req.text);
    text(scr, SIDE, y + 456, BOARD_SCREEN_W - 2 * SIDE, 48, &lv_font_montserrat_20, C_TEXT, t);
    text(scr, SIDE, y + 506, BOARD_SCREEN_W - 2 * SIDE, 26, &lv_font_montserrat_20, C_DIM,
         review ? "Not sent yet." : "The live picture is mirrored, the one you send is not. Nothing is sent until you press Send.");
    if (review) {
        button(scr, x, y, w, 130, C_BUTTON, "Again", LOOK_AGAIN);
        button(scr, x, y + 146, w, 170, C_GO, "Send", LOOK_SEND);
    } else if (l.state == LOOK_LIVE) {
        button(scr, x, y, w, 170, C_GO, "Take\npicture", LOOK_TAKE);
        button(scr, x, y + 186, w, 130, C_BUTTON, "In 3 s", LOOK_COUNT3);
    } else if (l.state == LOOK_COUNTDOWN) button(scr, x, y, w, 170, C_BUTTON, "Wait", LOOK_AGAIN);
    button(scr, x, y + 370, w, 80, C_BUTTON, "Cancel", LOOK_END);
}

static void watch(lv_obj_t *scr, int top) {
    char t[AGENT_FROM_MAX + AGENT_ASK_MAX + 16];
    const int x = 688, w = BOARD_SCREEN_W - 688 - 24, y = top + 16;
    picture(scr, 24, y, LOOK_SMALL, false);
    snprintf(t, sizeof(t), "%s: %s", l.req.from, l.req.text);
    text(scr, 24, y + 376, 640, 80, &lv_font_montserrat_20, C_TEXT, t);
    snprintf(t, sizeof(t), "A picture every %d s, only while this is on the screen.", l.req.every);
    text(scr, 24, y + 470, 640, 26, &lv_font_montserrat_20, C_DIM, t);
    text(scr, x, y, w, 26, &lv_font_montserrat_20, C_DIM, "Time left");
    watched(text(scr, x, y + 30, w, 48, &lv_font_montserrat_40, C_TEXT, ""), &left_label);
    text(scr, x, y + 96, w, 26, &lv_font_montserrat_20, C_DIM, "Pictures sent");
    watched(text(scr, x, y + 126, w, 48, &lv_font_montserrat_40, C_TEXT, "0"), &sent_label);
    button(scr, x, y + 196, w, 200, C_STOP, "Stop", LOOK_END);
    button(scr, x, y + 412, w, 84, C_BUTTON, "Pause", LOOK_HIDE);
}

static void sent(lv_obj_t *scr, int top) {
    char t[AGENT_FROM_MAX + 80];
    bool shown = l.kind == LOOK_SHOW;
    snprintf(t, sizeof(t), "%s is getting the picture.", l.req.from);
    lv_obj_t *b = band(scr, top + 90, shown ? MDI_CLOCK : MDI_LINK, C_ACCENT, shown ? "Your picture waits for the assistant" : "Sending",
                       shown ? "Tell the assistant to look at it. It is in the panel's memory only." : t);
    if (shown) { watched(label(b, &lv_font_montserrat_20, C_DIM, ""), &left_label); lv_obj_set_pos(left_label, 84, 130); }
    button(b, shown ? 188 : 402, 200, shown ? 300 : 220, 70, C_BUTTON, shown ? "Throw it away" : "Cancel", LOOK_END);
    if (shown) button(b, 536, 200, 300, 70, C_GO, "Leave it here", LOOK_HIDE);
}

static void ended(lv_obj_t *scr, int top) {
    char t[AGENT_FROM_MAX + 100], at[16];
    const char *from = l.req.from[0] ? l.req.from : "the assistant", *head = "", *glyph = MDI_CLOSE;
    snprintf(t, sizeof(t), "Nothing was sent, and nothing was kept.");
    switch (l.state) {
    case LOOK_FETCHED:
        head = "Sent"; glyph = MDI_CHECK;
        if (clock_text(at, sizeof(at))) snprintf(t, sizeof(t), "%s got the picture at %s. The panel did not keep it.", from, at);
        else snprintf(t, sizeof(t), "%s got the picture. The panel did not keep it.", from);
        break;
    case LOOK_STOPPED:
        head = "The camera is off"; glyph = MDI_CHECK;
        snprintf(t, sizeof(t), "%s got %d picture%s. The panel kept none.", from, l.pictures, l.pictures == 1 ? "" : "s");
        break;
    case LOOK_REFUSED: head = "Not now"; break;
    case LOOK_CANCELLED: head = "Cancelled"; break;
    case LOOK_EXPIRED: head = "Time is up"; break;
    case LOOK_GONE: head = "The assistant has gone"; snprintf(t, sizeof(t), "The camera is off, and nothing was kept."); break;
    default: head = "The camera does not work"; break;
    }
    lv_obj_t *b = band(scr, top + 160, glyph, l.state == LOOK_FETCHED || l.state == LOOK_STOPPED ? C_ACCENT : C_DIM, head, t);
    lv_obj_set_height(b, 140);
}

void agent_look_draw(lv_obj_t *scr, int top) {
    int left;
    agent_look_get_rules(&l, &left);
    switch (l.state) {
    case LOOK_ASKING: ask(scr, top); break;
    case LOOK_LIVE: case LOOK_COUNTDOWN: case LOOK_TAKING: case LOOK_REVIEW: large(scr, top); break;
    case LOOK_WATCHING: watch(scr, top); break;
    case LOOK_SENT: sent(scr, top); break;
    default: ended(scr, top); break;
    }
    agent_look_draw_tick(left);
}

void agent_look_draw_tick(int left) {
    char t[64], m[12];
    if (count) { snprintf(t, sizeof(t), "%d", left < 1 ? 1 : left); set_text(count, t); }
    clock_words(m, sizeof(m), left < 0 ? 0 : left);
    if (l.state == LOOK_ASKING) {
        if (left < 0) snprintf(t, sizeof(t), "It waits for your answer.");
        else if (left < 120) snprintf(t, sizeof(t), "Closes in %d s", left);
        else snprintf(t, sizeof(t), "Closes in %s", m);
    } else if (l.state == LOOK_SENT) snprintf(t, sizeof(t), "Thrown away in %s", m);
    else snprintf(t, sizeof(t), "%s", m);
    set_text(left_label, t);
    if (sent_label) {
        look_t now;
        agent_look_get_rules(&now, &left);
        snprintf(t, sizeof(t), "%d", now.pictures);
        set_text(sent_label, t);
        memset(&now, 0, sizeof(now));
    }
}
