#include "photo_show.h"
#include "autohide.h"
#include "board.h"
#include "brightness.h"
#include "clock.h"
#include "display.h"
#include "icons.h"
#include "photo_decode.h"
#include "photos_app.h"
#include "stacks.h"
#include "statusbar.h"
#include "store.h"
#include "ui.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "freertos/queue.h"

#define C_TEXT 0xffffff
#define C_BAR 0x10151b
#define C_ON 0x4fc3f7                // the clock's button while it is on
#define C_OFF 0x8a949e
#define BAR_H 96                      // the buttons
#define BAR_UP 28                     // from the bottom
#define SHEET_MS 30000
#define MARGIN 40               // of the clock, more than it moves (photo_drift)
LV_FONT_DECLARE(clock_mid);

// ---------------------------------------------------------------- settings
const char *const photo_corner_names[5] = {"bottom-left", "bottom-right", "top-left", "top-right", "center"};
const char *const photo_saver_names[4] = {"off", "photos", "photos-clock", "clock"};
#define KEPT offsetof(photo_settings_t, by_hand)
static photo_settings_t set;
static uint32_t shown_at;
static void draw_buttons(void);
static void draw_clock(void);

photo_settings_t photo_settings(void) { return set; }

static bool valid(const photo_settings_t *s) {
    return s->interval_s >= 5 && s->interval_s <= 86400 && s->saver >= SAVER_OFF && s->saver <= SAVER_CLOCK && s->saver_s >= 60 && s->saver_s <= 7200 &&
           s->corner >= 0 && s->corner <= PC_CENTER;
}
bool photo_settings_set(const photo_settings_t *s) {
    if (!valid(s)) return false;
    photo_settings_t was = set;
    set = *s;
    // `auto` by itself: the rest keeps the size it has had since 0.15.0, so that an update, and a way back, find it.
    if (memcmp(&was, s, KEPT)) store_set_blob("photo_set", s, KEPT);
    if (was.by_hand != s->by_hand) store_set_int("photo_auto", !s->by_hand);
    if (was.by_hand != s->by_hand || was.interval_s != s->interval_s) shown_at = lv_tick_get();   // from now, not at once
    draw_buttons();
    return true;
}

// ---------------------------------------------------------------- the task
typedef struct { void (*fn)(void *); void *arg; } job_t;
static QueueHandle_t jobs;

static void task(void *arg) {
    (void)arg;
    photo_card_look();   // when the owner uses one
    for (job_t j;;) if (xQueueReceive(jobs, &j, portMAX_DELAY) == pdTRUE) j.fn(j.arg);
}
bool photo_work(void (*job)(void *), void *arg) { return jobs && xQueueSend(jobs, (&(job_t){job, arg}), 0) == pdTRUE; }

int photo_playable(void) {
    photo_t p;
    int n = 0;
    for (int i = 0; photo_at(i, &p); i++) n += !p.bad;
    return n;
}

// ---------------------------------------------------------------- the show. All of it under the display lock.
static lv_obj_t *scr, *image, *time_box, *time_label, *date_label, *controls, *pause_icon, *clock_icon, *place, *sheet;
static EXT_RAM_BSS_ATTR photo_deck_t deck;
static unsigned deck_of;                 // the list it was made from (photo_generation)
static photo_pic_t pics[2];              // one shown, one being made
static lv_image_dsc_t dsc[2];
static int front = -1;
static photo_t shown, wanted;
static bool loading, again, paused, saver;
static int failed;                       // photos in a row that could not be shown

lv_obj_t *photo_show_screen(void) { return scr; }
bool photo_show_active(void) { return scr && lv_screen_active() == scr; }
bool photo_saver_active(void) { return saver && photo_show_active(); }
bool photo_show_paused(void) { return paused; }
void photo_show_now(char *name, size_t size) { snprintf(name, size, "%s", photo_show_active() && front >= 0 ? shown.name : ""); }

static void load_job(void *arg);
static void want(int i) {
    if (!photo_at(i, &wanted)) return;
    again = loading;                     // the one being made is not the one wanted any more
    if (!loading) loading = photo_work(load_job, NULL);
}

static void make_deck(int first) {
    if (first < 0 && front >= 0) first = photo_find(shown.name, shown.where);
    photo_deck_make(&deck, photo_count(), set.shuffle, first, esp_random());
    deck_of = photo_generation();
}


static void put_on(bool ok, const photo_t *p) {
    loading = false;
    if (again) { again = false; loading = photo_work(load_job, NULL); return; }
    if (!ok) {                           // skip it, but not for ever
        if (++failed <= deck.n && photo_show_active() && photo_playable()) photo_show_step(1);
        return;
    }
    failed = 0;
    int back = front == 0;
    const photo_pic_t *q = &pics[back];
    dsc[back] = (lv_image_dsc_t){.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = q->w, .h = q->h, .stride = q->stride * 2},
                                 .data_size = (uint32_t)q->stride * 2 * q->h, .data = (const uint8_t *)q->px};
    front = back;
    shown = *p;
    lv_image_set_src(image, &dsc[back]);
    lv_obj_center(image);
    shown_at = lv_tick_get();
    draw_clock();
    printf("PHOTOS showing %d of %d\n", photo_find(p->name, p->where) + 1, photo_count());
}

static void load_job(void *arg) {        // on the photo task
    (void)arg;
    photo_t p;
    display_lock(0);                     // 0: as long as it takes
    again = false;
    p = wanted;
    photo_pic_t *to = &pics[front == 0];
    display_unlock();
    size_t len = 0;
    int w, h;
    uint8_t *jpg = photo_read(&p, &len);
    const char *why = jpg ? photo_check(jpg, &len, &w, &h) : NULL;   // a card's files come from anywhere
    bool ok = jpg && !why && photo_decode(jpg, len, to);
    free(jpg);
    if (jpg && !p.w) photo_mark(&p, !ok, ok ? w : 0, ok ? h : 0);
    else if (jpg && !ok) photo_mark(&p, true, p.w, p.h);
    if (!ok) printf("PHOTOS one could not be shown (%s)\n", why ? why : jpg ? "undecodable" : "unreadable");
    display_lock(0);
    put_on(ok, &p);
    display_unlock();
}

void photo_show_step(int by) {
    if (deck_of != photo_generation()) make_deck(-1);
    photo_t p;
    int i = -1;
    for (int tries = 0; tries < deck.n; tries++) {
        i = photo_deck_step(&deck, by);
        if (photo_at(i, &p) && !p.bad) break;
    }
    shown_at = lv_tick_get();
    want(i);
}

void photo_show_pause(bool on) {
    paused = on;
    draw_buttons();
}
static void draw_buttons(void) {
    if (!controls) return;
    lv_label_set_text(pause_icon, paused ? MDI_PLAY : MDI_PAUSE);
    lv_obj_set_style_text_opa(pause_icon, set.by_hand ? LV_OPA_30 : LV_OPA_COVER, 0);   // nothing to pause
    lv_obj_set_style_text_color(clock_icon, lv_color_hex(set.clock ? C_ON : C_OFF), 0);
    if (photo_show_active()) draw_clock();
}

// A few of the settings over the photo, made by photos_app.c: the same rows as in Settings > Photos.
static void sheet_close(void) {
    if (!sheet) return;
    lv_obj_add_flag(sheet, LV_OBJ_FLAG_HIDDEN);
    lv_obj_delete_async(sheet);
    sheet = NULL;
}
static void on_sheet(lv_event_t *e) { if (lv_event_get_target(e) == sheet) sheet_close(); }
static void sheet_open(void) {
    if (sheet) return;
    sheet = lv_obj_create(scr);
    lv_obj_remove_style_all(sheet);
    lv_obj_set_size(sheet, BOARD_SCREEN_W, BOARD_SCREEN_H);
    lv_obj_remove_flag(sheet, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(sheet, on_sheet, LV_EVENT_CLICKED, NULL);   // beside the panel
    photos_quick_settings(sheet);
}

static void begin(int first) {
    failed = 0;
    if (first >= 0 || !deck.n || deck_of != photo_generation() || deck.shuffle != !!set.shuffle) make_deck(first);
    int i = photo_deck_now(&deck);
    photo_t p;
    if (photo_at(i, &p) && p.bad) photo_show_step(1); else want(i);
}
void photo_saver_begin(void) { sheet_close(); saver = true; paused = false; begin(-1); }
void photo_show_begin(int first) { saver = false; photo_show_pause(false); begin(first); }

// ---------------------------------------------------------------- the clock on the photo
// White on a dark plate, so that it is readable on any photo; it moves a little every minute. No time, no clock.
static void draw_clock(void) {
    char t[16], d[48];
    bool on = (saver ? set.saver == SAVER_PHOTOS_CLOCK : set.clock) && clock_text(t, sizeof(t));
    lv_obj_set_hidden(time_box, !on);
    if (!on) return;
    clock_date(d, sizeof(d));
    if (strcmp(lv_label_get_text(time_label), t)) lv_label_set_text(time_label, t);
    if (strcmp(lv_label_get_text(date_label), d)) lv_label_set_text(date_label, d);
    const lv_font_t *f = set.large ? clock_big_font() : &clock_mid;
    if (lv_obj_get_style_text_font(time_label, 0) != f) lv_obj_set_style_text_font(time_label, f, 0);
    static const lv_align_t align[] = {LV_ALIGN_BOTTOM_LEFT, LV_ALIGN_BOTTOM_RIGHT, LV_ALIGN_TOP_LEFT, LV_ALIGN_TOP_RIGHT, LV_ALIGN_CENTER};
    int x, y, c = set.corner;
    photo_drift(lv_tick_get() / 60000, &x, &y);
    x += c == PC_CENTER ? 0 : c == PC_BOTTOM_LEFT || c == PC_TOP_LEFT ? MARGIN : -MARGIN;
    y += c == PC_CENTER ? 0 : c == PC_TOP_LEFT || c == PC_TOP_RIGHT ? STATUSBAR_H + 20 : -MARGIN;   // below the microphone's sign
    if ((c == PC_BOTTOM_LEFT || c == PC_BOTTOM_RIGHT) && autohide_shown(controls)) y -= BAR_UP + BAR_H - 12;   // above the buttons
    lv_obj_align(time_box, align[c], x, y);
}

// ---------------------------------------------------------------- touches
static void show_controls(bool on) {
    autohide_show(controls, on);
    draw_clock();
    if (!on) return;
    char t[24];
    snprintf(t, sizeof(t), "%d / %d", photo_find(shown.name, shown.where) + 1, photo_count());
    lv_label_set_text(place, t);
}

static void on_press(lv_event_t *e) { if (saver) clock_leave_on_touch(e); }   // the first touch only ends the screen saver

static void on_click(lv_event_t *e) {
    (void)e;
    lv_point_t at;
    if (saver || !lv_indev_active()) return;
    lv_indev_get_point(lv_indev_active(), &at);
    if (at.x < BOARD_SCREEN_W / 4) photo_show_step(-1);
    else if (at.x >= BOARD_SCREEN_W * 3 / 4) photo_show_step(1);
    else show_controls(!autohide_shown(controls));
}

static void on_gesture(lv_event_t *e) {
    (void)e;
    lv_indev_t *i = lv_indev_active();
    if (!i || saver) return;
    lv_dir_t d = lv_indev_get_gesture_dir(i);
    lv_indev_wait_release(i);            // a swipe is not a tap as well
    if (sheet) return;
    if (d == LV_DIR_LEFT) photo_show_step(1);
    else if (d == LV_DIR_RIGHT) photo_show_step(-1);
    else if (d == LV_DIR_BOTTOM) ui_open(APP_HOME);
    else if (d == LV_DIR_TOP) photos_list_open();
}

enum { B_PREVIOUS, B_PAUSE, B_NEXT, B_CLOCK, B_BRIGHTNESS, B_SETTINGS, B_LIST, B_HOME, BUTTONS };
static void on_button(lv_event_t *e) {
    photo_settings_t s = set;
    switch ((int)(intptr_t)lv_event_get_user_data(e)) {
    case B_PREVIOUS: photo_show_step(-1); break;
    case B_PAUSE: if (!set.by_hand) photo_show_pause(!paused); break;
    case B_NEXT: photo_show_step(1); break;
    case B_CLOCK: s.clock = !s.clock; photo_settings_set(&s); break;
    case B_BRIGHTNESS: brightness_open(); break;
    case B_SETTINGS: show_controls(false); sheet_open(); return;
    case B_LIST: photos_list_open(); break;
    default: ui_open(APP_HOME);
    }
    if (photo_show_active()) show_controls(true);
}

static void tick(lv_timer_t *t) {
    (void)t;
    static uint32_t away_at;
    if (!photo_show_active()) {
        saver = false;
        sheet_close();
        if (front >= 0 || pics[0].px || pics[1].px) {   // 2.4 MB: given back a little after the show has ended
            if (!away_at) away_at = lv_tick_get() | 1;
            if (loading || lv_tick_elaps(away_at) < 3000) return;
            lv_image_set_src(image, NULL);
            photo_pic_free(&pics[0]); photo_pic_free(&pics[1]);
            front = -1;
            printf("PHOTOS show ended\n");
        }
        away_at = 0;
        return;
    }
    away_at = 0;
    if (!photo_playable() && !loading) {   // the last one was deleted, or the card is gone
        if (saver) clock_leave(); else photos_list_open();
        return;
    }
    if (deck_of != photo_generation()) {
        bool here = photo_find(shown.name, shown.where) >= 0;
        make_deck(-1);
        if (!here) want(photo_deck_now(&deck));
    }
    if (front < 0 && !loading && failed == 0) begin(-1);
    if (autohide_shown(controls)) {
        if (saver) show_controls(false);
        else lv_label_set_text_fmt(place, "%d / %d", photo_find(shown.name, shown.where) + 1, photo_count());
    }
    if (sheet && lv_display_get_inactive_time(NULL) > SHEET_MS) sheet_close();
    draw_clock();
    if (!paused && !set.by_hand && !loading && screen_on() && lv_tick_elaps(shown_at) >= (uint32_t)set.interval_s * 1000 && photo_playable() > 1) photo_show_step(1);
}

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, const char *text) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
    lv_label_set_text(l, text);
    return l;
}
static lv_obj_t *box(lv_obj_t *parent, int w, int h) {
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, w, h);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return b;
}
static void plate(lv_obj_t *b, lv_opa_t opa) {
    lv_obj_set_style_bg_color(b, lv_color_hex(C_BAR), 0);
    lv_obj_set_style_bg_opa(b, opa, 0);
    lv_obj_set_style_radius(b, 24, 0);
}

void photo_show_start(void) {
    set = (photo_settings_t){.interval_s = 15, .shuffle = 0, .clock = 0, .saver = SAVER_OFF, .saver_s = 300, .corner = PC_BOTTOM_LEFT};
    photo_settings_t kept = {0};
    if (store_get_blob("photo_set", &kept, KEPT) && valid(&kept)) set = kept;
    set.by_hand = !store_get_int("photo_auto", 1);
    scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(scr, on_press, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(scr, on_click, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(scr, on_gesture, LV_EVENT_GESTURE, NULL);
    image = lv_image_create(scr);
    lv_obj_center(image);
    time_box = box(scr, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    plate(time_box, LV_OPA_60);
    lv_obj_set_style_pad_hor(time_box, 28, 0);
    lv_obj_set_style_pad_ver(time_box, 14, 0);
    lv_obj_set_flex_flow(time_box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(time_box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    time_label = label(time_box, &clock_mid, "");
    date_label = label(time_box, &lv_font_montserrat_28, "");
    lv_obj_set_style_pad_row(time_box, 8, 0);
    lv_obj_set_hidden(time_box, true);
    lv_obj_t *bar = box(scr, BOARD_SCREEN_W, STATUSBAR_H);   // the microphone's sign stays visible on every screen
    statusbar_add(bar, STATUSBAR_PRIVACY_ONLY);
    controls = box(scr, 888, BAR_H);
    plate(controls, LV_OPA_90);
    lv_obj_add_flag(controls, LV_OBJ_FLAG_CLICKABLE);        // a tap between the buttons is not one on the photo
    lv_obj_align(controls, LV_ALIGN_BOTTOM_MID, 0, -BAR_UP);
    static const char *const glyphs[] = {MDI_PREVIOUS, MDI_PAUSE, MDI_NEXT, MDI_CLOCK, MDI_BRIGHTNESS, MDI_COG, MDI_GRID, MDI_HOME};   // B_*
    static const int at[] = {24, 112, 200, 432, 520, 608, 696, 784};
    for (int i = 0; i < BUTTONS; i++) {
        lv_obj_t *b = lv_button_create(controls);
        lv_obj_set_size(b, 80, 72);
        lv_obj_set_pos(b, at[i], 12);
        lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_add_event_cb(b, on_button, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *g = label(b, &mdi_36, glyphs[i]);
        lv_obj_center(g);
        if (i == B_PAUSE) pause_icon = g;
        if (i == B_CLOCK) clock_icon = g;
    }
    place = label(controls, &lv_font_montserrat_20, "");
    lv_obj_set_width(place, 128);
    lv_obj_set_style_text_align(place, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(place, 292, 36);
    autohide_add(controls);
    draw_buttons();
    lv_timer_create(tick, 200, NULL);
    jobs = xQueueCreate(8, sizeof(job_t));
    if (jobs) task_in_psram(task, "photos", 8192, 3, NULL, tskNO_AFFINITY);
}
