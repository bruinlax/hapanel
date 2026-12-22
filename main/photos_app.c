// The Photos app: opens with the slideshow (photo_show.c); this file has the list, one photo's page with Delete, and the
// section in Settings. docs/PHOTOS.md.
#include "photos_app.h"
#include "app.h"
#include "board.h"
#include "icons.h"
#include "photo_decode.h"
#include "photo_show.h"
#include "photo_store.h"
#include "settings.h"
#include "statusbar.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "display.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"

#define C_BG 0x10151b
#define C_CARD 0x1b222b
#define C_LINE 0x2a333d
#define C_TEXT 0xeef2f6
#define C_DIM 0x8b97a4
#define C_ACCENT 0x1f6f9a
#define C_RED 0x8a3434
#define HEAD_H 72
#define COLS 4
#define PAGE 8                           // photos on one page of the list: 4 x 2
#define TW 204                           // a small picture: a fifth of the photo
#define TH 120

static lv_obj_t *scr, *room, *grid, *foot, *page_text, *empty, *play, *sheet, *sheet_note;
static lv_obj_t *small[PAGE];
static lv_image_dsc_t dsc[PAGE + 1];     // the last one: the sheet's own copy
static bool sheet_has_pic;
static uint16_t *thumbs;                 // their pixels, while the list is open
static int page;
static unsigned shown_gen, thumb_run;    // the list that is drawn; which drawing the small pictures are for
static bool listing;                     // the app shows the list rather than the slideshow
static photo_t picked;                   // on the sheet

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, text);
    return l;
}
static lv_obj_t *plain(lv_obj_t *parent, int w, int h) {
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, w, h);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return b;
}
static lv_obj_t *button(lv_obj_t *parent, const char *glyph, const char *text, uint32_t color, lv_event_cb_t cb, void *user) {
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_height(b, 56);
    lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_set_style_radius(b, 12, 0);
    lv_obj_set_style_pad_hor(b, 20, 0);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(b, 10, 0);
    if (glyph) label(b, &mdi_36, C_TEXT, glyph);
    if (text) label(b, &lv_font_montserrat_20, C_TEXT, text);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
    return b;
}

// How much fits, in photos of the usual size.
static void room_text(char *out, size_t size) {
    photo_space_t b, c;
    photo_space(PHOTO_BUILTIN, &b);
    photo_space(PHOTO_CARD, &c);
    bool card = photo_card_state() == CARD_READY;
    photo_space_t *s = card ? &c : &b;
    int each = s->photos && s->total > s->free_bytes && !card ? (int)((s->total - s->free_bytes) / s->photos) : card ? 200000 : 80000;
    if (each < 20000) each = 20000;
    unsigned long long more = s->free_bytes / each;
    snprintf(out, size, "%d photo%s, room for about %llu more%s", photo_count(), photo_count() == 1 ? "" : "s", more, card ? " on the card" : "");
}

// ---------------------------------------------------------------- the small pictures, one after another on the photo task
static void shrink(const photo_pic_t *p, uint16_t *out) {
    memset(out, 0, TW * TH * 2);
    int w = p->w / 5 > TW ? TW : p->w / 5, h = p->h / 5 > TH ? TH : p->h / 5, left = (TW - w) / 2, top = (TH - h) / 2;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            unsigned r = 0, g = 0, b = 0;
            for (int j = 0; j < 5; j++)
                for (int i = 0; i < 5; i++) {
                    uint16_t v = p->px[(y * 5 + j) * p->stride + x * 5 + i];
                    r += v >> 11; g += v >> 5 & 63; b += v & 31;
                }
            out[(top + y) * TW + left + x] = r / 25 << 11 | g / 25 << 5 | b / 25;
        }
}

typedef struct { unsigned run; int first; } thumb_job_t;
static void thumb_job(void *arg) {
    thumb_job_t j = *(thumb_job_t *)arg;
    free(arg);
    photo_pic_t pic = {0};
    uint16_t *one = heap_caps_malloc(TW * TH * 2, MALLOC_CAP_SPIRAM);
    for (int i = 0; one && i < PAGE && j.run == thumb_run; i++) {
        photo_t p;
        size_t len;
        int w, h;
        if (!photo_at(j.first + i, &p)) break;
        uint8_t *jpg = photo_read(&p, &len);
        bool ok = jpg && !photo_check(jpg, &len, &w, &h) && photo_decode(jpg, len, &pic);
        free(jpg);
        if (jpg) photo_mark(&p, !ok, ok ? w : 0, ok ? h : 0);
        if (ok) shrink(&pic, one);
        display_lock(0);
        if (j.run == thumb_run && small[i] && thumbs) {
            if (ok) {
                memcpy(thumbs + i * TW * TH, one, TW * TH * 2);
                dsc[i] = (lv_image_dsc_t){.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = TW, .h = TH, .stride = TW * 2},
                                          .data_size = TW * TH * 2, .data = (const uint8_t *)(thumbs + i * TW * TH)};
                lv_image_set_src(small[i], &dsc[i]);
            } else lv_obj_center(label(lv_obj_get_parent(small[i]), &lv_font_montserrat_20, C_DIM, "Cannot be shown"));
        }
        display_unlock();
    }
    free(one);
    photo_pic_free(&pic);
}

// ---------------------------------------------------------------- one photo's page
static void close_sheet(void *arg) {
    (void)arg;
    if (sheet) lv_obj_delete(sheet);
    sheet = sheet_note = NULL;
}
static void on_close(lv_event_t *e) { (void)e; lv_async_call(close_sheet, NULL); }

typedef struct { photo_t p; int by; } edit_t;   // by: places to move; 0: delete
static void edit_job(void *arg) {
    edit_t *j = arg;
    const char *why = NULL;
    if (j->by) {
        photo_space_t s;
        photo_space(PHOTO_BUILTIN, &s);
        int at = photo_find(j->p.name, j->p.where) - (j->p.where == PHOTO_CARD ? s.photos : 0);
        why = photo_move(j->p.name, j->p.where, at + j->by);
    } else why = photo_delete(j->p.name, j->p.where);
    display_lock(0);
    if (why && sheet_note) lv_label_set_text(sheet_note, j->by ? "It could not be moved." : "It could not be deleted.");
    else if (!j->by) close_sheet(NULL);
    display_unlock();
    free(j);
}
static void edit(int by) {
    edit_t *j = malloc(sizeof(*j));
    if (!j) return;
    *j = (edit_t){picked, by};
    if (!photo_work(edit_job, j)) free(j);
}
static void on_delete_yes(lv_event_t *e) { (void)e; edit(0); }
static void on_earlier(lv_event_t *e) { (void)e; edit(-1); }
static void on_later(lv_event_t *e) { (void)e; edit(1); }
static void on_show(lv_event_t *e) { (void)e; lv_async_call(close_sheet, NULL); photos_open(photo_find(picked.name, picked.where)); }

static void on_delete(lv_event_t *e);
static void open_sheet(void *confirm) {
    close_sheet(NULL);
    sheet = plain(scr, BOARD_SCREEN_W, BOARD_SCREEN_H);
    lv_obj_add_flag(sheet, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(sheet, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(sheet, LV_OPA_70, 0);
    lv_obj_t *card = plain(sheet, 760, 400);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 20, 0);
    lv_obj_t *t = label(card, &lv_font_montserrat_28, C_TEXT, confirm ? "Delete this photo?" : picked.name);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_set_size(t, 680, 34);
    lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 28);
    if (sheet_has_pic) {
        lv_obj_t *pic = lv_image_create(card);
        lv_image_set_src(pic, &dsc[PAGE]);
        lv_obj_align(pic, LV_ALIGN_TOP_MID, 0, 80);
    }
    char n[120];
    if (confirm) snprintf(n, sizeof(n), "It is removed from the %s for good.", picked.where == PHOTO_CARD ? "memory card" : "display");
    else snprintf(n, sizeof(n), "%u KB, %s", (unsigned)(picked.bytes + 1023) / 1024, picked.where == PHOTO_CARD ? "on the memory card" : "built in");
    sheet_note = label(card, &lv_font_montserrat_20, C_DIM, n);
    lv_obj_set_width(sheet_note, 680);
    lv_obj_set_style_text_align(sheet_note, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(sheet_note, LV_ALIGN_TOP_MID, 0, 216);
    lv_obj_t *row = plain(card, 720, 60);
    lv_obj_align(row, LV_ALIGN_BOTTOM_MID, 0, -28);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    if (confirm) {
        button(row, MDI_DELETE, "Delete", C_RED, on_delete_yes, NULL);
        button(row, NULL, "Keep", C_LINE, on_close, NULL);
        return;
    }
    button(row, NULL, "Show", C_ACCENT, on_show, NULL);
    button(row, NULL, "Earlier", C_LINE, on_earlier, NULL);
    button(row, NULL, "Later", C_LINE, on_later, NULL);
    button(row, NULL, "Delete", C_RED, on_delete, NULL);
    button(row, NULL, "Close", C_LINE, on_close, NULL);
}
static void on_delete(lv_event_t *e) { (void)e; lv_async_call(open_sheet, (void *)1); }

static void on_photo(lv_event_t *e) {
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (!photo_at(page * PAGE + i, &picked)) return;
    sheet_has_pic = thumbs && small[i] && lv_image_get_src(small[i]);
    if (sheet_has_pic) {
        memcpy(thumbs + PAGE * TW * TH, thumbs + i * TW * TH, TW * TH * 2);
        dsc[PAGE] = dsc[i];
        dsc[PAGE].data = (const uint8_t *)(thumbs + PAGE * TW * TH);
    }
    open_sheet(NULL);
}

// ---------------------------------------------------------------- the list
static void draw_list(void) {
    thumb_run++;
    shown_gen = photo_generation();
    memset(small, 0, sizeof(small));
    lv_obj_clean(grid);
    int n = photo_count(), pages = (n + PAGE - 1) / PAGE;
    if (page >= pages) page = pages ? pages - 1 : 0;
    lv_obj_set_hidden(empty, n > 0);
    lv_obj_set_hidden(grid, n == 0);
    lv_obj_set_hidden(foot, pages < 2);
    lv_obj_set_hidden(play, photo_playable() == 0);
    lv_label_set_text_fmt(page_text, "%d of %d", page + 1, pages);
    if (!n) return;
    if (!thumbs) thumbs = heap_caps_malloc((PAGE + 1) * TW * TH * 2, MALLOC_CAP_SPIRAM);
    for (int i = 0; i < PAGE && page * PAGE + i < n; i++) {
        lv_obj_t *c = lv_obj_create(grid);
        lv_obj_remove_style_all(c);
        lv_obj_set_size(c, TW + 12, TH + 12);
        lv_obj_set_pos(c, i % COLS * (TW + 12 + 20), i / COLS * (TH + 12 + 20));
        lv_obj_set_style_bg_color(c, lv_color_hex(C_CARD), 0);
        lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(c, lv_color_hex(C_ACCENT), LV_STATE_PRESSED);
        lv_obj_set_style_radius(c, 10, 0);
        lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(c, on_photo, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        small[i] = lv_image_create(c);
        lv_obj_center(small[i]);
    }
    thumb_job_t *j = malloc(sizeof(*j));
    if (!j) return;
    *j = (thumb_job_t){thumb_run, page * PAGE};
    if (!photo_work(thumb_job, j)) free(j);
}

static void on_page(lv_event_t *e) { page += (int)(intptr_t)lv_event_get_user_data(e); if (page < 0) page = 0; draw_list(); }
static void on_play(lv_event_t *e) { (void)e; photos_open(-1); }
static void on_add(lv_event_t *e) { (void)e; settings_open_photos_page(); }

static void tick(lv_timer_t *t) {
    (void)t;
    if (lv_screen_active() != scr) {
        if (!thumbs) return;
        thumb_run++;                     // no more small pictures; give back what they took
        close_sheet(NULL);
        lv_obj_clean(grid);
        memset(small, 0, sizeof(small));
        free(thumbs);
        thumbs = NULL;
        shown_gen = photo_generation() - 1;
        return;
    }
    if (shown_gen != photo_generation()) draw_list();
    char r[96];
    room_text(r, sizeof(r));
    if (strcmp(lv_label_get_text(room), r)) lv_label_set_text(room, r);
}

static void start(void) {
    photo_show_start();
    scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_set_scrollable(scr, false);
    lv_obj_t *b = plain(scr, BOARD_SCREEN_W, STATUSBAR_H);
    statusbar_home(b);
    statusbar_add(b, STATUSBAR_FULL);
    lv_obj_t *head = plain(scr, BOARD_SCREEN_W - 2 * 58, HEAD_H);
    lv_obj_set_pos(head, 58, STATUSBAR_H + 4);
    lv_obj_align(label(head, &lv_font_montserrat_28, C_TEXT, "Photos"), LV_ALIGN_TOP_LEFT, 0, 4);
    room = label(head, &lv_font_montserrat_20, C_DIM, "");
    lv_obj_align(room, LV_ALIGN_TOP_LEFT, 0, 42);
    lv_obj_t *side = plain(head, 420, HEAD_H);   // the buttons, from the right
    lv_obj_align(side, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_flex_flow(side, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(side, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(side, 16, 0);
    button(side, MDI_PLUS, "Add", C_CARD, on_add, NULL);
    play = button(side, MDI_PLAY, "Play", C_ACCENT, on_play, NULL);
    grid = plain(scr, COLS * (TW + 12) + (COLS - 1) * 20, 2 * (TH + 12) + 20);
    lv_obj_align(grid, LV_ALIGN_TOP_MID, 0, STATUSBAR_H + HEAD_H + 24);
    foot = plain(scr, 420, 60);
    lv_obj_align(foot, LV_ALIGN_BOTTOM_MID, 0, -24);
    lv_obj_align(button(foot, MDI_PREVIOUS, NULL, C_CARD, on_page, (void *)-1), LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_align(button(foot, MDI_NEXT, NULL, C_CARD, on_page, (void *)1), LV_ALIGN_RIGHT_MID, 0, 0);
    page_text = label(foot, &lv_font_montserrat_20, C_DIM, "");
    lv_obj_center(page_text);
    empty = plain(scr, 760, 330);
    lv_obj_align(empty, LV_ALIGN_TOP_MID, 0, STATUSBAR_H + HEAD_H + 20);
    lv_obj_set_flex_flow(empty, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(empty, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(empty, 18, 0);
    label(empty, &mdi_96, C_DIM, MDI_IMAGE);
    label(empty, &lv_font_montserrat_28, C_TEXT, "No photos yet");
    lv_obj_t *how = label(empty, &lv_font_montserrat_20, C_DIM,
                          "Add some from a phone, or ask an assistant that is connected to this display to send them.");
    lv_obj_set_width(how, 640);
    lv_obj_set_style_text_align(how, LV_TEXT_ALIGN_CENTER, 0);
    button(empty, MDI_CELLPHONE, "Add from a phone", C_ACCENT, on_add, NULL);
    shown_gen = photo_generation() - 1;
    lv_timer_create(tick, 250, NULL);
}

static bool want_list;
static int want_first = -1;
static void opening(void) {
    listing = want_list || photo_playable() == 0;
    if (!listing) photo_show_begin(want_first);
    want_list = false;
    want_first = -1;
}
void photos_open(int first) { want_first = first; ui_open(APP_PHOTOS); }
void photos_focus(int first) {
    want_first = first;
    ui_focus(APP_PHOTOS);
}
void photos_list_open(void) { want_list = true; ui_open(APP_PHOTOS); }

static lv_obj_t *screen(void) { return listing ? scr : photo_show_screen(); }

static void state(char *out, size_t size) {
    int n = photo_count();
    if (n) snprintf(out, size, "%d photo%s", n, n == 1 ? "" : "s"); else snprintf(out, size, "None yet");
}

// ---------------------------------------------------------------- its section in Settings
static const int INTERVALS[] = {5, 10, 15, 30, 60, 300, 900, 3600, 10800, 21600, 43200, 86400}, AFTER[] = {60, 120, 300, 600, 900, 1800, 3600};
#define N(a) (int)(sizeof(a) / sizeof(a[0]))
static lv_obj_t *card_note, *space_value;
static card_t card_drawn;
static bool ask_format;
static volatile bool card_busy;

static int nearest(const int *a, int n, int v) {
    int best = 0;
    for (int i = 1; i < n; i++) if (abs(a[i] - v) < abs(a[best] - v)) best = i;
    return best;
}
enum { S_AUTO, S_INTERVAL, S_ORDER, S_CLOCK, S_SAVER, S_AFTER, S_CORNER, S_SIZE };
static void on_choice(lv_event_t *e) {
    int v = lv_dropdown_get_selected(lv_event_get_target(e));
    photo_settings_t s = photo_settings();
    switch ((int)(intptr_t)lv_obj_get_user_data(lv_event_get_target_obj(e))) {
    case S_AUTO: s.by_hand = !v; break;
    case S_INTERVAL: s.interval_s = INTERVALS[v]; break;
    case S_ORDER: s.shuffle = v; break;
    case S_CLOCK: s.clock = v; break;
    case S_SAVER: s.saver = v; break;
    case S_AFTER: s.saver_s = AFTER[v]; break;
    case S_CORNER: s.corner = v; break;
    case S_SIZE: s.large = v; break;
    }
    photo_settings_set(&s);
}
static void choice(lv_obj_t *list, const char *glyph, const char *name, const char *note, int what, const char *options, int now) {
    lv_obj_t *dd = settings_dropdown(settings_row2(list, glyph, name, note, NULL), 240, on_choice);
    lv_obj_set_user_data(dd, (void *)(intptr_t)what);
    lv_dropdown_set_options_static(dd, options);
    lv_dropdown_set_selected(dd, now);
}

enum { C_LOOK, C_ON, C_OFF, C_FORMAT };
static void card_job(void *arg) {
    int what = (int)(intptr_t)arg;
    if (what == C_ON || what == C_OFF) photo_card_use(what == C_ON);
    else if (what == C_LOOK) photo_card_look();
    else photo_card_erase();
    card_busy = false;
    if (display_lock(0)) { settings_rebuild(); display_unlock(); }
}
static void card_do(int what) {
    if (card_busy) return;
    card_busy = photo_work(card_job, (void *)(intptr_t)what);
    settings_rebuild();
}
static void on_card(lv_event_t *e) {
    int what = (int)(intptr_t)lv_event_get_user_data(e);
    if (what == C_FORMAT && ui_touch_is_remote()) return;   // erasing takes a finger on the screen
    ask_format = false;
    card_do(what);
}
static void on_card_switch(lv_event_t *e) { card_do(lv_obj_has_state(lv_event_get_target_obj(e), LV_STATE_CHECKED) ? C_ON : C_OFF); }
static void on_ask_format(lv_event_t *e) { ask_format = lv_event_get_user_data(e) != NULL; settings_rebuild(); }
static void on_phone(lv_event_t *e) { (void)e; settings_show_photos_page(); }

static void card_words(char *out, size_t size) {
    photo_space_t c;
    photo_space(PHOTO_CARD, &c);
    int skipped = photo_card_skipped(), n = 0;
    if (card_busy) { snprintf(out, size, "One moment"); return; }
    switch (photo_card_state()) {
    case CARD_OFF: snprintf(out, size, "For many photos. Off: the slot is not used."); break;
    case CARD_NONE: snprintf(out, size, "No card found. Put one in, then Look again."); break;
    case CARD_UNFORMATTED: snprintf(out, size, "This card has no format the display can read."); break;
    case CARD_FAILED: snprintf(out, size, "The card does not work. Try another one."); break;
    case CARD_READY:
        n = snprintf(out, size, "%d photos, %.1f GB free", c.photos, c.free_bytes / 1e9);
        if (skipped) snprintf(out + n, size - n, ", %d not used", skipped);
    }
}

static void show_rows(lv_obj_t *list) {   // in Settings, and over the slideshow
    photo_settings_t s = photo_settings();
    choice(list, MDI_PLAY, "Change by itself", "Off: a photo stays until you swipe or tap.", S_AUTO, "Off\nOn", !s.by_hand);
    choice(list, MDI_IMAGE, "Time per photo", "In the slideshow and the screen saver.", S_INTERVAL,
           "5 seconds\n10 seconds\n15 seconds\n30 seconds\n1 minute\n5 minutes\n15 minutes\n1 hour\n3 hours\n6 hours\n12 hours\nOnce a day", nearest(INTERVALS, N(INTERVALS), s.interval_s));
    choice(list, MDI_SHUFFLE, "Order", "Shuffled: each once, then mixed again.", S_ORDER, "In order\nShuffled", s.shuffle);
    choice(list, MDI_CLOCK, "Clock in the slideshow", "The time over the photo.", S_CLOCK, "Off\nOn", s.clock);
}

void photos_quick_settings(lv_obj_t *parent) {
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_center(card);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_bg_color(card, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 24, 0);
    lv_obj_set_style_pad_hor(card, 24, 0);
    lv_obj_set_style_pad_ver(card, 8, 0);
    show_rows(card);
}

static void settings(lv_obj_t *list) {
    photo_settings_t s = photo_settings();
    show_rows(list);
    choice(list, MDI_GRID, "Screen saver", "Starts by itself; a touch ends it.", S_SAVER, "Off\nPhotos\nPhotos and clock\nClock only", s.saver);
    choice(list, MDI_CLOCK, "Start after", "Without a touch.", S_AFTER,
           "1 minute\n2 minutes\n5 minutes\n10 minutes\n15 minutes\n30 minutes\n1 hour", nearest(AFTER, N(AFTER), s.saver_s));
    choice(list, MDI_CLOCK, "Clock position", "On a photo.", S_CORNER, "Bottom left\nBottom right\nTop left\nTop right\nCenter", s.corner);
    choice(list, MDI_CLOCK, "Clock size", "On a photo.", S_SIZE, "Normal\nLarge", s.large);
    space_value = settings_value(settings_row(list, MDI_IMAGE, "Stored"), false);
    settings_link(list, MDI_CELLPHONE, "Add from a phone", on_phone);

    card_drawn = photo_card_state();
    if (!PHOTO_CARD_BUILT) return;
    char t[96];
    card_words(t, sizeof(t));
    lv_obj_t *r = settings_row2(list, MDI_CARD, "Memory card", t, &card_note);
    lv_obj_t *sw = lv_switch_create(r);
    lv_obj_set_size(sw, 84, 44);
    lv_obj_align(sw, LV_ALIGN_RIGHT_MID, -8, 0);
    if (photo_card_used()) lv_obj_add_state(sw, LV_STATE_CHECKED);
    lv_obj_add_event_cb(sw, on_card_switch, LV_EVENT_VALUE_CHANGED, NULL);
    if (!photo_card_used() || card_busy) return;
    if (ask_format) {
        r = settings_row2(list, MDI_DELETE, "Erase the whole card?", "Everything on it is lost.", NULL);
        settings_button(r, "Erase and format", 0x6b2b2b, on_card, (void *)C_FORMAT);
        settings_button(settings_row(list, MDI_CARD, "Leave it as it is"), "Keep", C_LINE, on_ask_format, NULL);
        return;
    }
    settings_button(settings_row(list, MDI_CARD, "Another card, or put in just now"), "Look again", C_LINE, on_card, (void *)C_LOOK);
    if (card_drawn == CARD_READY || card_drawn == CARD_UNFORMATTED)
        settings_button(settings_row2(list, MDI_DELETE, "Format the card", "It asks first.", NULL), "Format", 0x3a2a2a, on_ask_format, (void *)1);
}

static void settings_refresh(void) {
    char t[96];
    room_text(t, sizeof(t));
    settings_set_text(space_value, t);
    if (photo_card_state() != card_drawn && !card_busy) { ask_format = false; settings_rebuild(); return; }
    card_words(t, sizeof(t));
    settings_set_text(card_note, t);
}

const app_t photos_app = {APP_PHOTOS, "Photos", "Photos", MDI_IMAGE, 0x7a4fa3, start, screen, state, settings, settings_refresh, opening};
