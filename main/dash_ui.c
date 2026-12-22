// The dashboard screen: Home Assistant's default dashboard drawn natively in LVGL at 1024 x 600. A top bar with the
// views as tabs (or swipe left and right), the view below it scrolling up and down. Cards are drawn from the
// configuration (dash.c reads it); states, pictures and rendered markdown come in through dash_lock().
#include "dash_ui.h"
#include "camera_view.h"
#include "dash.h"
#include "panel_mqtt.h"
#include "mqtt_link.h"
#include "assist.h"
#include "display.h"
#include "icons.h"
#include "settings.h"
#include "status.h"
#include "ui.h"
#include "board.h"
#include "statusbar.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "lvgl.h"

LV_FONT_DECLARE(mdi_28);

#define BAR_H STATUSBAR_H
#define PAD 12
#define GAP 8
#define BODY_W (BOARD_SCREEN_W - 2 * PAD)
#define ROW_H 48
#define C_BG 0x10151b
#define C_BAR 0x1b222b
#define C_CARD 0x1f2731
#define C_TEXT 0xeef2f6
#define C_DIM 0x7d8894
#define C_ICON 0x9aa7b4
#define C_ACCENT 0x41bdf5
#define C_ON 0xffc107       // a light, switch, ... that is on
#define C_LIVE 0xff5252
#define C_BAD 0xffb74d
#define MAX_BINDINGS 700

typedef enum {
    B_STATE, B_ICON, B_NAME, B_SWITCH, B_CAMERA, B_GAUGE, B_BRIGHTNESS, B_AVAILABLE,
    B_T_TARGET, B_T_ARC, B_T_CURRENT, B_T_WORDS, B_T_BUTTONS,           // thermostat (slot: its thermo[] entry)
    B_W_ICON, B_W_TEMP, B_W_WORDS, B_W_MORE, B_W_FORECAST,              // weather
} bind_kind_t;
typedef struct {
    uint8_t kind;
    int16_t slot;           // camera slot
    const char *entity;     // points into the configuration (which lives as long as the objects)
    const char *icon;       // the configuration's own icon, or NULL
    lv_obj_t *obj;
    const cJSON *card;      // gauges: min / max
    lv_obj_t *alt;          // B_AVAILABLE: shown instead of obj while the entity is unavailable or missing
} binding_t;

static lv_obj_t *scr, *tabs, *body, *toast, *toast_icon, *toast_text, *sheet;
static cJSON *config;                   // the configuration drawn now (taken from dash.c, freed here)
static const cJSON *md_cards[DASH_MAX_MARKDOWN];
static lv_obj_t *md_objs[DASH_MAX_MARKDOWN];
static int n_md;
static binding_t *binds;
static int n_binds, sheet_mark;
static int view, want_view = -1;
static uint32_t seen_states, seen_markdown, seen_cameras;
static uint16_t *shown[DASH_MAX_CAMERAS];
static lv_image_dsc_t dsc[DASH_MAX_CAMERAS];
static volatile int stat_views, stat_view, stat_cameras, stat_cards;
static uint32_t seen_weather;
static char ui_board[48];               // the dashboard drawn now ("" = the default)

// Thermostats on the view: the target shown, which follows taps on - and + at once and Home Assistant otherwise.
// A tap is sent after a short pause, so several taps make one change.
#define MAX_THERMO 8
#define THERMO_SEND_US 700000
#define THERMO_HOLD_US 4000000          // how long the tapped target is shown before Home Assistant's is again
typedef struct { const char *entity; float shown; int64_t touched_us; bool pending; const lv_font_t *font; } thermo_t;
static thermo_t thermo[MAX_THERMO];
static int n_thermo;

static volatile bool to_front;   // a view was asked for from outside: Home Assistant comes to the front
lv_obj_t *dash_ui_screen(void) { return config ? scr : NULL; }
void dash_ui_show_view(int n) { want_view = n; to_front = true; }

// ---------------------------------------------------------------- views for Home Assistant (panel_mqtt.h)
// Called from other tasks: the configuration belongs to the LVGL task, so these hold the display lock.
int panel_view_titles(char titles[][HA_MQTT_VIEW_MAX], int max) {
    if (!display_lock(1000)) return 0;
    int n = config ? dash_view_count(config) : 0;
    if (n > max) n = max;
    for (int i = 0; i < n; i++) dash_view_title(dash_view(config, i), i, titles[i], HA_MQTT_VIEW_MAX);
    display_unlock();
    return n;
}

bool panel_view_show(const char *title) {
    if (!display_lock(1000)) return false;
    int found = -1;
    for (int i = 0; config && i < dash_view_count(config) && found < 0; i++) {
        char t[HA_MQTT_VIEW_MAX];
        dash_view_title(dash_view(config, i), i, t, sizeof(t));
        if (!strcmp(t, title)) found = i;
    }
    if (found >= 0) { want_view = found; to_front = true; }
    display_unlock();
    return found >= 0;
}

void panel_view_current(char *title, size_t size) {
    if (!size) return;
    title[0] = 0;
    if (!display_lock(1000)) return;
    if (config && view < dash_view_count(config)) dash_view_title(dash_view(config, view), view, title, size);
    display_unlock();
}

void dash_ui_status(int *views, int *current, int *cards, int *pictures) {
    *views = stat_views; *current = stat_view; *cards = stat_cards; *pictures = stat_cameras;
}

// ---------------------------------------------------------------- small helpers
static lv_obj_t *box(lv_obj_t *parent, int w) {
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, LV_SIZE_CONTENT);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *card_box(lv_obj_t *parent, int w) {
    lv_obj_t *o = box(parent, w);
    lv_obj_set_style_bg_color(o, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, 12, 0);
    lv_obj_set_style_pad_all(o, PAD, 0);
    lv_obj_set_flex_flow(o, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(o, 4, 0);
    stat_cards++;
    return o;
}

static lv_obj_t *text(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *t) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, t ? t : "");
    return l;
}

// A label on one line, cut with "..." (LVGL wraps a dotted label that has no fixed height).
static void one_line(lv_obj_t *l, int max_w) {
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_style_max_width(l, max_w, 0);
    lv_obj_set_height(l, lv_font_get_line_height(lv_obj_get_style_text_font(l, 0)));
}

// A label of at most two lines, cut with "..." after that.
static void two_lines(lv_obj_t *l, int w) {
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_width(l, w);
    lv_obj_set_style_max_height(l, 2 * lv_font_get_line_height(lv_obj_get_style_text_font(l, 0)), 0);
    lv_obj_set_height(l, LV_SIZE_CONTENT);
}

static const char *str(const cJSON *o, const char *key) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static binding_t *bind(bind_kind_t kind, const char *entity, lv_obj_t *obj) {
    if (!entity || !binds || n_binds >= MAX_BINDINGS) return NULL;
    binding_t *b = &binds[n_binds++];
    memset(b, 0, sizeof(*b));
    b->kind = kind; b->entity = entity; b->obj = obj; b->slot = -1;
    return b;
}

static const char *object_id(const char *entity) {
    const char *dot = entity ? strchr(entity, '.') : NULL;
    return dot ? dot + 1 : entity ? entity : "";
}

// ---------------------------------------------------------------- bindings: entity state onto widgets
static void apply(dash_shared_t *d, binding_t *b) {
    dash_entity_t *e = dash_store_find(&d->store, b->entity);
    char t[64];
    switch (b->kind) {
    case B_STATE:
        dash_state_text(e, t, sizeof(t));
        if (strcmp(lv_label_get_text(b->obj), t)) lv_label_set_text(b->obj, t);
        lv_obj_set_style_text_color(b->obj, lv_color_hex(dash_unavailable(e) ? C_DIM : C_TEXT), 0);
        break;
    case B_NAME:
        if (e && e->name[0] && strcmp(lv_label_get_text(b->obj), e->name)) lv_label_set_text(b->obj, e->name);
        break;
    case B_ICON: {
        char g[5];
        if (!dash_icon_glyph(dash_icon(e, b->entity, b->icon), g) && !dash_icon_glyph(dash_icon(e, b->entity, NULL), g))
            dash_icon_glyph("bookmark", g);
        if (strcmp(lv_label_get_text(b->obj), g)) lv_label_set_text(b->obj, g);
        lv_obj_set_style_text_color(b->obj, lv_color_hex(dash_unavailable(e) ? C_DIM : dash_state_active(e) ? C_ON : C_ICON), 0);
        break;
    }
    case B_SWITCH:
        if (e && !strcmp(e->state, "on")) lv_obj_add_state(b->obj, LV_STATE_CHECKED);
        else lv_obj_remove_state(b->obj, LV_STATE_CHECKED);
        if (dash_unavailable(e)) lv_obj_add_state(b->obj, LV_STATE_DISABLED);
        else lv_obj_remove_state(b->obj, LV_STATE_DISABLED);
        break;
    case B_GAUGE: {
        const cJSON *mn = cJSON_GetObjectItemCaseSensitive(b->card, "min"), *mx = cJSON_GetObjectItemCaseSensitive(b->card, "max");
        int lo = cJSON_IsNumber(mn) ? mn->valueint : 0, hi = cJSON_IsNumber(mx) ? mx->valueint : 100;
        if (hi <= lo) hi = lo + 1;
        lv_arc_set_range(b->obj, lo, hi);
        lv_arc_set_value(b->obj, e && !dash_unavailable(e) ? (int)strtod(e->state, NULL) : lo);
        break;
    }
    case B_BRIGHTNESS:
        lv_slider_set_value(b->obj, e && e->brightness > 0 ? (e->brightness * 100 + 127) / 255 : 0, LV_ANIM_OFF);
        break;
    case B_AVAILABLE:
        if (!e || !strcmp(e->state, "unavailable")) {   // missing or unavailable: the words instead of the control
            lv_obj_add_flag(b->obj, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(b->alt, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(b->obj, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(b->alt, LV_OBJ_FLAG_HIDDEN);
        }
        break;
    case B_T_TARGET: {
        thermo_t *th = &thermo[b->slot];
        bool held = th->touched_us && esp_timer_get_time() - th->touched_us < THERMO_HOLD_US;
        if (!held) th->shown = e ? e->temp : NAN;
        const char *unit = e ? e->temp_unit : "";
        bool dual = isnan(th->shown) && e && !isnan(e->temp_lo) && !isnan(e->temp_hi);
        if (!isnan(th->shown)) dash_temp_text(th->shown, unit, t, sizeof(t));
        else if (dual) {   // two set points: both, smaller
            char lo[16], hi[24];
            dash_temp_text(e->temp_lo, "", lo, sizeof(lo));
            dash_temp_text(e->temp_hi, unit, hi, sizeof(hi));
            snprintf(t, sizeof(t), "%s - %s", lo, hi);
        } else dash_state_text(e, t, sizeof(t));
        lv_obj_set_style_text_font(b->obj, dual ? &lv_font_montserrat_28 : th->font, 0);
        if (strcmp(lv_label_get_text(b->obj), t)) lv_label_set_text(b->obj, t);
        break;
    }
    case B_T_ARC: {
        float lo = e && !isnan(e->temp_min) ? e->temp_min : 7, hi = e && !isnan(e->temp_max) ? e->temp_max : 35;
        const thermo_t *th = &thermo[b->slot];
        bool held = th->touched_us && esp_timer_get_time() - th->touched_us < THERMO_HOLD_US;
        float v = held ? th->shown : e && !isnan(e->temp) ? e->temp : e && !isnan(e->temp_lo) ? e->temp_lo : lo;
        if (hi <= lo) hi = lo + 1;
        lv_arc_set_range(b->obj, (int)(lo * 10), (int)(hi * 10));
        lv_arc_set_value(b->obj, (int)(v * 10));
        const char *what = e ? (e->action[0] ? e->action : e->state) : "";
        uint32_t c = !strncmp(what, "heat", 4) ? 0xff8a3d : !strncmp(what, "cool", 4) ? C_ACCENT : !strncmp(what, "dry", 3) ? 0xefbd07 : C_DIM;
        if (e && !strcmp(e->state, "heat_cool") && !e->action[0]) c = 0x8bc34a;
        lv_obj_set_style_arc_color(b->obj, lv_color_hex(c), LV_PART_INDICATOR);
        break;
    }
    case B_T_CURRENT: {
        char v[24];
        dash_temp_text(e ? e->cur_temp : NAN, e ? e->temp_unit : "", v, sizeof(v));
        snprintf(t, sizeof(t), v[0] ? "Currently %s" : "", v);
        if (strcmp(lv_label_get_text(b->obj), t)) lv_label_set_text(b->obj, t);
        break;
    }
    case B_T_WORDS:
        dash_climate_words(e, t, sizeof(t));
        if (strcmp(lv_label_get_text(b->obj), t)) lv_label_set_text(b->obj, t);
        break;
    case B_T_BUTTONS: {
        float v;
        bool can = dash_climate_next(e, NAN, +1, &v);   // a single target to change
        for (uint32_t i = 0; i < lv_obj_get_child_count(b->obj); i++) {
            lv_obj_t *k = lv_obj_get_child(b->obj, i);
            if (lv_obj_check_type(k, &lv_button_class)) lv_obj_set_style_opa(k, can ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
            if (lv_obj_check_type(k, &lv_button_class)) { if (can) lv_obj_remove_state(k, LV_STATE_DISABLED); else lv_obj_add_state(k, LV_STATE_DISABLED); }
        }
        break;
    }
    case B_W_ICON: {
        char g[5];
        if (!dash_icon_glyph(dash_weather_icon(e ? e->state : NULL), g)) dash_icon_glyph("weather-partly-cloudy", g);
        if (strcmp(lv_label_get_text(b->obj), g)) lv_label_set_text(b->obj, g);
        lv_obj_set_style_text_color(b->obj, lv_color_hex(dash_unavailable(e) ? C_DIM : C_TEXT), 0);
        break;
    }
    case B_W_TEMP:
        dash_temp_text(e ? e->temp : NAN, e ? e->temp_unit : "", t, sizeof(t));
        if (strcmp(lv_label_get_text(b->obj), t)) lv_label_set_text(b->obj, t);
        break;
    case B_W_WORDS:
        if (dash_unavailable(e)) dash_state_text(e, t, sizeof(t));
        else snprintf(t, sizeof(t), "%s", dash_weather_words(e->state));
        if (strcmp(lv_label_get_text(b->obj), t)) lv_label_set_text(b->obj, t);
        break;
    case B_W_MORE: {
        char h[24] = "", w[32] = "";
        if (e && !isnan(e->humidity)) snprintf(h, sizeof(h), "Humidity %.0f%%", e->humidity);
        if (e && !isnan(e->wind)) { dash_temp_text(e->wind, e->wind_unit, w + 5, sizeof(w) - 5); memcpy(w, "Wind ", 5); }
        snprintf(t, sizeof(t), "%s%s%s", h, h[0] && w[0] ? "  \xE2\x80\xA2  " : "", w);
        if (strcmp(lv_label_get_text(b->obj), t)) lv_label_set_text(b->obj, t);
        break;
    }
    case B_W_FORECAST: {
        const dash_weather_t *w = NULL;
        for (int i = 0; i < d->n_weather; i++) if (!strcmp(d->weather[i].entity, b->entity)) w = &d->weather[i];
        int n = w ? w->n : 0;
        lv_obj_set_hidden(b->obj, n == 0);
        for (int i = 0; i < DASH_FORECAST_N; i++) {
            lv_obj_t *cell = lv_obj_get_child(b->obj, i);
            if (!cell) break;
            lv_obj_set_hidden(cell, i >= n);
            if (i >= n) continue;
            const dash_forecast_t *f = &w->f[i];
            time_t when = (time_t)f->when;
            struct tm tm;
            localtime_r(&when, &tm);
            char day[12], g[5], hi[12], lo[12];
            strftime(day, sizeof(day), w->hourly ? "%H:%M" : "%a", &tm);
            if (!dash_icon_glyph(dash_weather_icon(f->condition), g)) dash_icon_glyph("weather-partly-cloudy", g);
            dash_temp_text(roundf(f->hi), "", hi, sizeof(hi));
            dash_temp_text(roundf(f->lo), "", lo, sizeof(lo));
            if (hi[0]) strcat(hi, "\xC2\xB0");
            if (lo[0]) strcat(lo, "\xC2\xB0");
            lv_label_set_text(lv_obj_get_child(cell, 0), day);
            lv_label_set_text(lv_obj_get_child(cell, 1), g);
            lv_label_set_text(lv_obj_get_child(cell, 2), hi);
            lv_label_set_text(lv_obj_get_child(cell, 3), lo);
        }
        break;
    }
    case B_CAMERA:
        if (b->slot >= 0 && shown[b->slot] && lv_image_get_src(b->obj) != &dsc[b->slot]) {
            lv_image_set_src(b->obj, &dsc[b->slot]);
            lv_obj_remove_flag(b->obj, LV_OBJ_FLAG_HIDDEN);
        }
        break;
    }
}

// ---------------------------------------------------------------- taps
static void open_sheet(const char *entity);

static const char *entity_of(const cJSON *item) {
    if (cJSON_IsString(item)) return item->valuestring;
    const char *e = str(item, "entity");
    return e ? e : str(item, "camera_image");
}

// A card's or row's tap_action (default: def), carried out.
static void act(const cJSON *item, const char *which, const char *def) {
    const char *entity = entity_of(item);
    const cJSON *ta = cJSON_IsObject(item) ? cJSON_GetObjectItemCaseSensitive(item, which) : NULL;
    const char *action = str(ta, "action");
    if (!action) action = def;
    if (!strcmp(action, "toggle") && entity) {
        char domain[32], service[24], state[40] = "";
        dash_shared_t *d = dash_lock();
        dash_entity_t *e = dash_store_find(&d->store, entity);
        if (e) snprintf(state, sizeof(state), "%s", e->state);
        dash_unlock();
        if (dash_tap_service(entity, state, domain, sizeof(domain), service, sizeof(service)))
            dash_call(domain, service, entity, -1);
        else open_sheet(entity);
    } else if (!strcmp(action, "more-info") && entity) {
        open_sheet(entity);
    } else if (!strcmp(action, "navigate")) {
        // A view of this dashboard, or another dashboard (shown now; the one chosen in Settings comes back after a
        // restart). Other pages of Home Assistant (history, settings, ...) are not on the panel.
        dash_nav_t n;
        if (!dash_nav_parse(str(ta, "navigation_path"), &n)) return;
        if (n.has_dashboard && strcmp(n.dashboard, ui_board)) { dash_navigate(n.dashboard, n.view); return; }
        int v = n.view[0] ? dash_view_find(config, n.view) : 0;
        if (v >= 0) want_view = v;
    } else if (!strcmp(action, "call-service") || !strcmp(action, "perform-action")) {
        dash_perform(cJSON_Duplicate(ta, true));
    }
}

static void on_more_info(lv_event_t *ev) { act(lv_event_get_user_data(ev), "tap_action", "more-info"); }
static void on_toggle(lv_event_t *ev) { act(lv_event_get_user_data(ev), "tap_action", "toggle"); }
static void on_icon_tap(lv_event_t *ev) { act(lv_event_get_user_data(ev), "icon_tap_action", "toggle"); }

// The switch was flipped: toggle (its look follows the state Home Assistant then reports).
static void on_switch(lv_event_t *ev) {
    const char *entity = lv_event_get_user_data(ev);
    char domain[32], service[24];
    if (dash_tap_service(entity, "", domain, sizeof(domain), service, sizeof(service))) dash_call(domain, service, entity, -1);
}

static void on_brightness(lv_event_t *ev) {
    lv_obj_t *s = lv_event_get_target(ev);
    dash_call("light", "turn_on", lv_event_get_user_data(ev), lv_slider_get_value(s));
}

static void on_button(lv_event_t *ev) {
    const char *entity = lv_event_get_user_data(ev);
    char domain[32], service[24];
    if (dash_tap_service(entity, "", domain, sizeof(domain), service, sizeof(service))) dash_call(domain, service, entity, -1);
}

static void thermo_step(int i, int dir) {
    if (i < 0 || i >= n_thermo) return;
    thermo_t *th = &thermo[i];
    float v;
    dash_shared_t *d = dash_lock();
    bool ok = dash_climate_next(dash_store_find(&d->store, th->entity), th->shown, dir, &v);
    if (ok) {
        th->shown = v;
        th->touched_us = esp_timer_get_time();
        th->pending = true;
        for (int b = 0; b < n_binds; b++)
            if ((binds[b].kind == B_T_TARGET || binds[b].kind == B_T_ARC) && binds[b].slot == i) apply(d, &binds[b]);
    }
    dash_unlock();
}
static void on_thermo_down(lv_event_t *ev) { thermo_step((int)(intptr_t)lv_event_get_user_data(ev), -1); }
static void on_thermo_up(lv_event_t *ev) { thermo_step((int)(intptr_t)lv_event_get_user_data(ev), +1); }

// The taps' target goes to Home Assistant once they pause.
static void thermo_send(void) {
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < n_thermo; i++)
        if (thermo[i].pending && now - thermo[i].touched_us >= THERMO_SEND_US) {
            thermo[i].pending = false;
            printf("DASH thermostat %d set to %.1f\n", i, thermo[i].shown);
            dash_set_temperature(thermo[i].entity, thermo[i].shown);
        }
}

// ---------------------------------------------------------------- the more-info sheet
static void close_sheet(void) {
    camera_view_close();
    if (!sheet) return;
    n_binds = sheet_mark;
    lv_obj_delete_async(sheet);
    sheet = NULL;
}
static void on_close_sheet(lv_event_t *ev) {
    if (lv_event_get_target(ev) == lv_event_get_current_target(ev)) close_sheet();
}

static lv_obj_t *icon_label(lv_obj_t *parent, const char *entity, const char *icon) {
    lv_obj_t *l = text(parent, &mdi_28, C_ICON, "");
    binding_t *b = bind(B_ICON, entity, l);
    if (b) b->icon = icon;
    return l;
}

static void open_sheet(const char *entity) {
    close_sheet();
    sheet_mark = n_binds;
    dash_shared_t *d = dash_lock();
    dash_entity_t *e = dash_store_find(&d->store, entity);
    if (!strncmp(entity, "camera.", 7)) {   // live video, starting with the picture its card has
        char name[64];
        snprintf(name, sizeof(name), "%s", e && e->name[0] ? e->name : object_id(entity));
        int slot = -1;
        for (int i = 0; i < d->n_cameras; i++) if (shown[i] && !strcmp(d->cameras[i].entity, entity)) slot = i;
        dash_unlock();
        if (slot < 0) camera_view_open(scr, entity, name, NULL, 0, 0);
        else camera_view_open(scr, entity, name, shown[slot], dsc[slot].header.w, dsc[slot].header.h);
        return;
    }
    bool dimmable = e && e->dimmable && !strncmp(entity, "light.", 6);
    dash_unlock();
    // A dimmed backdrop over everything; a tap on it closes.
    sheet = lv_obj_create(scr);
    lv_obj_remove_style_all(sheet);
    lv_obj_set_size(sheet, BOARD_SCREEN_W, BOARD_SCREEN_H);
    lv_obj_set_style_bg_color(sheet, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(sheet, LV_OPA_60, 0);
    lv_obj_add_flag(sheet, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(sheet, on_close_sheet, LV_EVENT_CLICKED, NULL);
    int w = 520;
    lv_obj_t *p = card_box(sheet, w);
    stat_cards--;
    lv_obj_center(p);
    lv_obj_set_style_pad_all(p, 20, 0);
    lv_obj_set_style_pad_row(p, 16, 0);
    lv_obj_t *head = box(p, w - 40);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(head, 12, 0);
    icon_label(head, entity, NULL);
    lv_obj_t *name = text(head, &lv_font_montserrat_28, C_TEXT, object_id(entity));
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    lv_obj_set_flex_grow(name, 1);
    bind(B_NAME, entity, name);
    lv_obj_t *x = lv_button_create(head);
    lv_obj_set_style_bg_color(x, lv_color_hex(C_BAR), 0);
    lv_obj_t *xl = text(x, &lv_font_montserrat_20, C_TEXT, "Close");
    lv_obj_center(xl);
    lv_obj_add_event_cb(x, on_close_sheet, LV_EVENT_CLICKED, NULL);
    lv_obj_t *row = box(p, w - 40);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *st = text(row, &lv_font_montserrat_40, C_TEXT, "");
    bind(B_STATE, entity, st);
    const char *label = NULL;
    dash_control_t ctl = dash_control(entity, &label);
    if (ctl == CTRL_SWITCH) {
        lv_obj_t *sw = lv_switch_create(row);
        lv_obj_set_size(sw, 96, 48);
        lv_obj_add_event_cb(sw, on_switch, LV_EVENT_VALUE_CHANGED, (void *)entity);
        bind(B_SWITCH, entity, sw);
    } else if (ctl == CTRL_BUTTON) {
        lv_obj_t *bt = lv_button_create(row);
        lv_obj_t *bl = text(bt, &lv_font_montserrat_20, C_TEXT, label);
        lv_obj_center(bl);
        lv_obj_add_event_cb(bt, on_button, LV_EVENT_CLICKED, (void *)entity);
    }
    if (dimmable) {
        text(p, &lv_font_montserrat_20, C_DIM, "Brightness");
        lv_obj_t *s = lv_slider_create(p);
        lv_obj_set_width(s, w - 60);
        lv_obj_set_height(s, 24);
        lv_slider_set_range(s, 1, 100);
        lv_obj_add_event_cb(s, on_brightness, LV_EVENT_RELEASED, (void *)entity);
        bind(B_BRIGHTNESS, entity, s);
    }
    d = dash_lock();
    for (int i = sheet_mark; i < n_binds; i++) apply(d, &binds[i]);
    dash_unlock();
}

// ---------------------------------------------------------------- cards
static lv_obj_t *build_card(lv_obj_t *parent, const cJSON *card, int w, int h, dash_shared_t *d);

static void card_title(lv_obj_t *c, const cJSON *card, int w) {
    const char *t = str(card, "title");
    if (!t || !*t) return;
    lv_obj_t *l = text(c, &lv_font_montserrat_28, C_TEXT, t);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_width(l, w - 2 * PAD);
    lv_obj_set_style_pad_bottom(l, 6, 0);
}

static void placeholder(lv_obj_t *parent, const cJSON *card, int w) {
    lv_obj_t *c = card_box(parent, w);
    lv_obj_set_style_border_color(c, lv_color_hex(C_DIM), 0);
    lv_obj_set_style_border_width(c, 1, 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0);
    char t[96];
    snprintf(t, sizeof(t), "Card \"%s\" is not drawn on the panel", dash_card_type(card));
    lv_obj_t *l = text(c, &lv_font_montserrat_20, C_DIM, t);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, w - 2 * PAD);
}

// One row of an entities card: icon, name, and on the right a switch, a button or the state.
static void entity_row(lv_obj_t *c, const cJSON *item, const dash_row_t *r, int w) {
    lv_obj_t *row = box(c, w);
    lv_obj_set_height(row, ROW_H);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 12, 0);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, on_more_info, LV_EVENT_CLICKED, (void *)item);
    icon_label(row, r->entity, r->icon);
    lv_obj_t *name = text(row, &lv_font_montserrat_20, C_TEXT, r->name ? r->name : object_id(r->entity));
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);    // one line, "..." only when it really does not fit
    lv_obj_set_height(name, lv_font_get_line_height(&lv_font_montserrat_20));
    lv_obj_set_flex_grow(name, 1);
    if (!r->name) bind(B_NAME, r->entity, name);
    const char *label = NULL;
    dash_control_t ctl = dash_control(r->entity, &label);
    lv_obj_t *control = NULL;
    if (ctl == CTRL_SWITCH) {
        lv_obj_t *sw = lv_switch_create(row);
        lv_obj_set_size(sw, 64, 32);
        lv_obj_set_ext_click_area(sw, 8);
        lv_obj_add_event_cb(sw, on_switch, LV_EVENT_VALUE_CHANGED, (void *)r->entity);
        bind(B_SWITCH, r->entity, sw);
        control = sw;
    } else if (ctl == CTRL_BUTTON) {
        lv_obj_t *bt = lv_button_create(row);
        lv_obj_set_style_bg_color(bt, lv_color_hex(C_BAR), 0);
        lv_obj_t *bl = text(bt, &lv_font_montserrat_20, C_ACCENT, label);
        lv_obj_center(bl);
        lv_obj_add_event_cb(bt, on_button, LV_EVENT_CLICKED, (void *)r->entity);
        control = bt;
    }
    // The state in words; for a switch or button, only while the entity is unavailable or missing.
    lv_obj_t *st = text(row, &lv_font_montserrat_20, control ? C_DIM : C_TEXT, "");
    lv_label_set_long_mode(st, LV_LABEL_LONG_DOT);
    lv_obj_set_height(st, lv_font_get_line_height(&lv_font_montserrat_20));
    lv_obj_set_style_max_width(st, w * 2 / 5, 0);
    bind(B_STATE, r->entity, st);
    if (control) {
        binding_t *b = bind(B_AVAILABLE, r->entity, control);
        if (b) b->alt = st;
        else lv_obj_add_flag(st, LV_OBJ_FLAG_HIDDEN);
    }
}

static void entities_card(lv_obj_t *parent, const cJSON *card, int w) {
    lv_obj_t *c = card_box(parent, w);
    lv_obj_set_style_pad_row(c, 0, 0);
    card_title(c, card, w);
    int inner = w - 2 * PAD;
    const cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(card, "entities")) {
        dash_row_t r;
        if (!dash_row(item, &r)) continue;
        if (r.kind == ROW_ENTITY) entity_row(c, item, &r, inner);
        else if (r.kind == ROW_DIVIDER) {
            lv_obj_t *line = box(c, inner);
            lv_obj_set_height(line, 1);
            lv_obj_set_style_bg_color(line, lv_color_hex(0x38424e), 0);
            lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
            lv_obj_set_style_margin_ver(line, 6, 0);
        } else if (r.kind == ROW_SECTION) {
            lv_obj_t *l = text(c, &lv_font_montserrat_20, C_ACCENT, r.label ? r.label : "");
            lv_obj_set_style_pad_top(l, 10, 0);
        } else {
            char t[80];
            snprintf(t, sizeof(t), "Row \"%s\" is not drawn on the panel", r.type);
            lv_obj_t *l = text(c, &lv_font_montserrat_14, C_DIM, t);
            lv_obj_set_height(l, 28);
        }
    }
}

static void heading_card(lv_obj_t *parent, const cJSON *card, int w) {
    stat_cards++;
    const char *style = str(card, "heading_style");
    bool sub = style && !strcmp(style, "subtitle");
    lv_obj_t *row = box(parent, w);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 8, 0);
    lv_obj_set_style_pad_top(row, sub ? 4 : 12, 0);
    const char *icon = str(card, "icon");
    char g[5];
    if (icon && dash_icon_glyph(icon, g)) text(row, &mdi_28, C_ICON, g);
    lv_obj_t *l = text(row, sub ? &lv_font_montserrat_20 : &lv_font_montserrat_28, sub ? C_DIM : C_TEXT, str(card, "heading"));
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_style_max_width(l, w - 40, 0);
}

static void divider_card(lv_obj_t *parent, int w) {
    lv_obj_t *line = box(parent, w);
    lv_obj_set_height(line, 2);
    lv_obj_set_style_bg_color(line, lv_color_hex(0x38424e), 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    lv_obj_set_style_margin_ver(line, 6, 0);
}

// Markdown: headings, bold (brighter), bullets; a template's text comes rendered from Home Assistant.
typedef struct { lv_obj_t *sg; } md_ctx_t;
static void md_piece(dash_md_style_t style, bool first, bool bold, const char *t, size_t len, void *ctx) {
    lv_obj_t *sg = ((md_ctx_t *)ctx)->sg;
    if (first && lv_spangroup_get_span_count(sg)) {
        lv_span_t *nl = lv_spangroup_add_span(sg);
        lv_span_set_text(nl, "\n");
    }
    char *piece = malloc(len + 8);
    if (!piece) return;
    snprintf(piece, len + 8, "%s%.*s", first && style == MD_BULLET ? "\xE2\x80\xA2 " : "", (int)len, t);
    lv_span_t *s = lv_spangroup_add_span(sg);
    lv_span_set_text(s, piece);
    free(piece);
    lv_style_t *st = lv_span_get_style(s);
    const lv_font_t *font = style == MD_H1 ? &lv_font_montserrat_28 : &lv_font_montserrat_20;
    lv_style_set_text_font(st, font);
    uint32_t color = style == MD_H2 || style == MD_H3 ? C_ACCENT : bold || style == MD_H1 ? 0xffffff : 0xc9d1d9;
    lv_style_set_text_color(st, lv_color_hex(color));
}

void dash_ui_markdown(lv_obj_t *sg, const char *md) {
    while (lv_spangroup_get_span_count(sg)) lv_spangroup_delete_span(sg, lv_spangroup_get_child(sg, 0));
    md_ctx_t ctx = {sg};
    dash_markdown(md ? md : "\xE2\x80\xA6", md_piece, &ctx);
    lv_spangroup_refresh(sg);
}

static void markdown_card(lv_obj_t *parent, const cJSON *card, int w, dash_shared_t *d) {
    lv_obj_t *c = card_box(parent, w);
    card_title(c, card, w);
    lv_obj_t *sg = lv_spangroup_create(c);
    lv_obj_set_width(sg, w - 2 * PAD);
    lv_obj_set_height(sg, LV_SIZE_CONTENT);
    lv_obj_set_style_text_line_space(sg, 4, 0);
    const char *content = str(card, "content");
    for (int i = 0; i < n_md; i++)
        if (md_cards[i] == card && content && dash_has_template(content)) {
            md_objs[i] = sg;
            dash_ui_markdown(sg, d->markdown[i]);
            return;
        }
    dash_ui_markdown(sg, content ? content : "");
}

static void glance_icons(lv_obj_t *bar, const cJSON *card) {
    const cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(card, "entities")) {
        dash_row_t r;
        if (!dash_row(item, &r) || r.kind != ROW_ENTITY) continue;
        lv_obj_t *l = icon_label(bar, r.entity, r.icon);
        lv_obj_add_flag(l, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(l, 10);
        lv_obj_add_event_cb(l, on_toggle, LV_EVENT_CLICKED, (void *)item);
    }
}

// A camera (or the entity's picture) filling the card, with the title and entity icons along the bottom.
static void picture_card(lv_obj_t *parent, const cJSON *card, int w, int h, dash_shared_t *d) {
    stat_cards++;
    if (h <= 0) {
        const char *ar = str(card, "aspect_ratio");
        int a = 0, b = 0;
        if (ar && sscanf(ar, "%d:%d", &a, &b) == 2 && a > 0 && b > 0) h = w * b / a;
        else if (ar && sscanf(ar, "%d%%", &a) == 1 && a > 0) h = w * a / 100;
        else h = w * 9 / 16;
    }
    w &= ~1; h &= ~1;
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, w, h);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(c, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(c, 12, 0);
    lv_obj_set_style_clip_corner(c, true, 0);
    const char *camera = str(card, "camera_image");
    if (!camera && dash_card_kind(card) == CARD_PICTURE_ENTITY) {
        const char *e = str(card, "entity");
        if (e && !strncmp(e, "camera.", 7)) camera = e;
    }
    char g[5];
    dash_icon_glyph(camera ? "video" : "image", g);
    lv_obj_t *ph = text(c, &mdi_28, C_DIM, g);
    lv_obj_center(ph);
    if (camera) {
        lv_obj_t *img = lv_image_create(c);
        lv_obj_set_size(img, w, h);
        lv_obj_add_flag(img, LV_OBJ_FLAG_HIDDEN);
        binding_t *b = bind(B_CAMERA, camera, img);
        if (b) { b->slot = dash_camera_slot(d, camera, w, h); apply(d, b); }
        lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(c, on_more_info, LV_EVENT_CLICKED, (void *)card);
    } else if (cJSON_GetObjectItemCaseSensitive(card, "tap_action")) {   // a picture that leads somewhere
        lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(c, on_more_info, LV_EVENT_CLICKED, (void *)card);
    }
    const char *title = str(card, "title");
    if (!title && dash_card_kind(card) == CARD_PICTURE_ENTITY) title = str(card, "name");
    const cJSON *ents = cJSON_GetObjectItemCaseSensitive(card, "entities");
    if ((title && *title) || cJSON_GetArraySize(ents)) {
        lv_obj_t *bar = box(c, w);
        lv_obj_set_height(bar, 40);
        lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_bg_color(bar, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_50, 0);
        lv_obj_set_style_pad_hor(bar, 10, 0);
        lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(bar, 8, 0);
        lv_obj_t *l = text(bar, w < 200 ? &lv_font_montserrat_14 : &lv_font_montserrat_20, C_TEXT, title ? title : "");
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        lv_obj_set_flex_grow(l, 1);
        glance_icons(bar, card);
    }
}

// Tile: icon in a circle (tap toggles), name and state (tap opens the details).
static void tile_card(lv_obj_t *parent, const cJSON *card, int w) {
    const char *entity = str(card, "entity");
    lv_obj_t *c = card_box(parent, w);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(c, w < 200 ? 8 : 12, 0);
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(c, on_more_info, LV_EVENT_CLICKED, (void *)card);
    lv_obj_t *ic = icon_label(c, entity, str(card, "icon"));
    lv_obj_set_style_bg_color(ic, lv_color_hex(0x2c3642), 0);
    lv_obj_set_style_bg_opa(ic, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(ic, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(ic, w < 200 ? 4 : 8, 0);
    lv_obj_add_flag(ic, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(ic, on_icon_tap, LV_EVENT_CLICKED, (void *)card);
    lv_obj_t *col = box(c, w - 2 * PAD - (w < 200 ? 44 : 60));
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    const char *name = str(card, "name");
    // A narrow tile (two to a section column) gets the small font, so a two-word name breaks between the words.
    lv_obj_t *n = text(col, w < 200 ? &lv_font_montserrat_14 : &lv_font_montserrat_20, C_TEXT, name ? name : object_id(entity));
    two_lines(n, w - 2 * PAD - (w < 200 ? 44 : 60));
    if (!name) bind(B_NAME, entity, n);
    lv_obj_t *s = text(col, &lv_font_montserrat_14, C_DIM, "");
    bind(B_STATE, entity, s);
}

// Button (and light): a big icon and the name; a tap toggles.
static void button_card(lv_obj_t *parent, const cJSON *card, int w, int h) {
    const char *entity = str(card, "entity");
    lv_obj_t *c = card_box(parent, w);
    if (h > 0) lv_obj_set_height(c, h);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(c, on_toggle, LV_EVENT_CLICKED, (void *)card);
    lv_obj_t *ic = icon_label(c, entity, str(card, "icon"));
    char g[5];
    if (!entity && dash_icon_glyph(str(card, "icon"), g)) lv_label_set_text(ic, g);   // no entity: its own icon, as is
    lv_obj_set_style_transform_scale(ic, 384, 0);   // 1.5 x
    lv_obj_set_style_pad_ver(ic, 10, 0);
    const char *name = str(card, "name");
    lv_obj_t *n = text(c, &lv_font_montserrat_20, C_TEXT, name ? name : entity ? object_id(entity) : "");
    two_lines(n, w - 2 * PAD);
    lv_obj_set_style_text_align(n, LV_TEXT_ALIGN_CENTER, 0);
    if (!name && entity) bind(B_NAME, entity, n);
    if (dash_card_kind(card) == CARD_LIGHT) {
        lv_obj_t *s = text(c, &lv_font_montserrat_14, C_DIM, "");
        bind(B_STATE, entity, s);
    }
}

// Glance: a row of entities, each icon, name, state.
static void glance_card(lv_obj_t *parent, const cJSON *card, int w) {
    lv_obj_t *c = card_box(parent, w);
    card_title(c, card, w);
    lv_obj_t *row = box(c, w - 2 * PAD);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    const cJSON *cols = cJSON_GetObjectItemCaseSensitive(card, "columns"), *item;
    int count = 0;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(card, "entities")) count++;
    int n = cJSON_IsNumber(cols) && cols->valueint > 0 ? cols->valueint : count < 1 ? 1 : count > 5 ? 5 : count;
    int cw = (w - 2 * PAD) / n;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(card, "entities")) {
        dash_row_t r;
        if (!dash_row(item, &r) || r.kind != ROW_ENTITY) continue;
        lv_obj_t *cell = box(row, cw);
        lv_obj_set_flex_flow(cell, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(cell, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(cell, on_more_info, LV_EVENT_CLICKED, (void *)item);
        lv_obj_t *nm = text(cell, &lv_font_montserrat_14, C_DIM, r.name ? r.name : object_id(r.entity));
        one_line(nm, cw - 4);
        if (!r.name) bind(B_NAME, r.entity, nm);
        icon_label(cell, r.entity, r.icon);
        lv_obj_t *st = text(cell, &lv_font_montserrat_14, C_TEXT, "");
        one_line(st, cw - 4);
        bind(B_STATE, r.entity, st);
    }
}

// Entity, sensor: the name, the icon and the state, large (graphs come later).
static void entity_card(lv_obj_t *parent, const cJSON *card, int w) {
    const char *entity = str(card, "entity");
    lv_obj_t *c = card_box(parent, w);
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(c, on_more_info, LV_EVENT_CLICKED, (void *)card);
    lv_obj_t *head = box(c, w - 2 * PAD);
    lv_obj_set_flex_flow(head, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    const char *name = str(card, "name");
    lv_obj_t *n = text(head, &lv_font_montserrat_20, C_DIM, name ? name : object_id(entity));
    lv_label_set_long_mode(n, LV_LABEL_LONG_DOT);
    lv_obj_set_style_max_width(n, w - 2 * PAD - 40, 0);
    if (!name) bind(B_NAME, entity, n);
    icon_label(head, entity, str(card, "icon"));
    lv_obj_t *s = text(c, &lv_font_montserrat_28, C_TEXT, "");
    lv_label_set_long_mode(s, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s, w - 2 * PAD);
    bind(B_STATE, entity, s);
}

static lv_obj_t *round_button(lv_obj_t *parent, const char *icon, lv_event_cb_t cb, int slot) {
    lv_obj_t *bt = lv_button_create(parent);
    lv_obj_set_size(bt, 56, 56);
    lv_obj_set_style_radius(bt, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(bt, lv_color_hex(0x2c3642), 0);
    lv_obj_set_style_shadow_width(bt, 0, 0);
    lv_obj_set_ext_click_area(bt, 8);
    char g[5];
    dash_icon_glyph(icon, g);
    lv_obj_center(text(bt, &mdi_28, C_TEXT, g));
    lv_obj_add_event_cb(bt, cb, LV_EVENT_CLICKED, (void *)(intptr_t)slot);
    return bt;
}

// Thermostat: the target in a dial (the dial only shows it), the current temperature, what it is doing, and - and +.
static void thermostat_card(lv_obj_t *parent, const cJSON *card, int w) {
    const char *entity = str(card, "entity");
    if (!entity || n_thermo >= MAX_THERMO) { entity_card(parent, card, w); return; }
    int slot = n_thermo++;
    thermo[slot] = (thermo_t){.entity = entity, .shown = NAN};
    lv_obj_t *c = card_box(parent, w);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    const char *name = str(card, "name");
    lv_obj_t *n = text(c, &lv_font_montserrat_20, C_DIM, name ? name : object_id(entity));
    one_line(n, w - 2 * PAD);
    if (!name) bind(B_NAME, entity, n);
    int size = w - 2 * PAD < 200 ? w - 2 * PAD : 200;
    lv_obj_t *arc = lv_arc_create(c);
    lv_obj_set_size(arc, size, size);
    lv_arc_set_bg_angles(arc, 135, 45);
    lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(arc, 14, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 14, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, lv_color_hex(0x2c3642), LV_PART_MAIN);
    binding_t *b = bind(B_T_ARC, entity, arc);
    if (b) b->slot = slot;
    lv_obj_t *mid = box(arc, size - 40);
    lv_obj_center(mid);
    lv_obj_set_flex_flow(mid, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(mid, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    thermo[slot].font = size < 160 ? &lv_font_montserrat_28 : &lv_font_montserrat_40;
    lv_obj_t *tg = text(mid, thermo[slot].font, C_TEXT, "");
    b = bind(B_T_TARGET, entity, tg);
    if (b) b->slot = slot;
    lv_obj_t *cur = text(mid, &lv_font_montserrat_14, C_DIM, "");
    bind(B_T_CURRENT, entity, cur);
    lv_obj_t *row = box(c, w - 2 * PAD);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_margin_top(row, -36, 0);   // up into the dial's open bottom
    round_button(row, "minus", on_thermo_down, slot);
    lv_obj_t *words = text(row, &lv_font_montserrat_20, C_TEXT, "");
    lv_label_set_long_mode(words, LV_LABEL_LONG_DOT);
    lv_obj_set_style_max_width(words, w - 2 * PAD - 130, 0);
    bind(B_T_WORDS, entity, words);
    round_button(row, "plus", on_thermo_up, slot);
    bind(B_T_BUTTONS, entity, row);
}

// Weather: the condition and temperature now, humidity and wind, and the forecast (weather/subscribe_forecast).
static void weather_card(lv_obj_t *parent, const cJSON *card, int w) {
    const char *entity = str(card, "entity");
    lv_obj_t *c = card_box(parent, w);
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(c, on_more_info, LV_EVENT_CLICKED, (void *)card);
    int inner = w - 2 * PAD;
    lv_obj_t *top = box(c, inner);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(top, 16, 0);
    lv_obj_t *ic = text(top, &mdi_28, C_TEXT, "");
    lv_obj_set_style_transform_scale(ic, 512, 0);   // 2 x, room made by the padding
    lv_obj_set_style_transform_pivot_x(ic, 28, 0);   // the middle of the padded 56 x 56 box
    lv_obj_set_style_transform_pivot_y(ic, 28, 0);
    lv_obj_set_style_pad_all(ic, 14, 0);
    bind(B_W_ICON, entity, ic);
    lv_obj_t *col = box(top, inner - 76);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_t *tmp = text(col, &lv_font_montserrat_40, C_TEXT, "");
    bind(B_W_TEMP, entity, tmp);
    lv_obj_t *wd = text(col, &lv_font_montserrat_20, C_TEXT, "");
    one_line(wd, inner - 76);
    bind(B_W_WORDS, entity, wd);
    const char *name = str(card, "name");
    lv_obj_t *n = text(col, &lv_font_montserrat_14, C_DIM, name ? name : object_id(entity));
    one_line(n, inner - 76);
    if (!name) bind(B_NAME, entity, n);
    lv_obj_t *more = text(c, &lv_font_montserrat_14, C_DIM, "");
    one_line(more, inner);
    bind(B_W_MORE, entity, more);
    if (cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(card, "show_forecast"))) return;
    lv_obj_t *fc = box(c, inner);
    lv_obj_set_flex_flow(fc, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_top(fc, 8, 0);
    int cw = inner / DASH_FORECAST_N;
    for (int i = 0; i < DASH_FORECAST_N; i++) {
        lv_obj_t *cell = box(fc, cw);
        lv_obj_set_flex_flow(cell, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(cell, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        text(cell, &lv_font_montserrat_14, C_DIM, "");
        text(cell, &mdi_28, C_TEXT, "");
        text(cell, &lv_font_montserrat_14, C_TEXT, "");
        text(cell, &lv_font_montserrat_14, C_DIM, "");
    }
    lv_obj_add_flag(fc, LV_OBJ_FLAG_HIDDEN);
    bind(B_W_FORECAST, entity, fc);
}

static void gauge_card(lv_obj_t *parent, const cJSON *card, int w) {
    const char *entity = str(card, "entity");
    lv_obj_t *c = card_box(parent, w);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    int size = w - 2 * PAD < 160 ? w - 2 * PAD : 160;
    lv_obj_t *arc = lv_arc_create(c);
    lv_obj_set_size(arc, size, size);
    lv_arc_set_bg_angles(arc, 180, 0);
    lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_margin_bottom(arc, -size / 2 + 24, 0);
    binding_t *b = bind(B_GAUGE, entity, arc);
    if (b) b->card = card;
    lv_obj_t *s = text(c, &lv_font_montserrat_20, C_TEXT, "");
    bind(B_STATE, entity, s);
    const char *name = str(card, "name");
    lv_obj_t *n = text(c, &lv_font_montserrat_14, C_DIM, name ? name : object_id(entity));
    if (!name) bind(B_NAME, entity, n);
}

static void stack_card(lv_obj_t *parent, const cJSON *card, int w, bool horizontal, dash_shared_t *d) {
    lv_obj_t *c = box(parent, w);
    lv_obj_set_flex_flow(c, horizontal ? LV_FLEX_FLOW_ROW : LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(c, GAP, 0);
    lv_obj_set_style_pad_column(c, GAP, 0);
    const cJSON *cards = cJSON_GetObjectItemCaseSensitive(card, "cards"), *k;
    int n = cJSON_GetArraySize(cards);
    int cw = horizontal && n ? (w - GAP * (n - 1)) / n : w;
    cJSON_ArrayForEach(k, cards) build_card(c, k, cw, 0, d);
}

static void grid_card(lv_obj_t *parent, const cJSON *card, int w, dash_shared_t *d) {
    lv_obj_t *c = box(parent, w);
    card_title(c, card, w);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_row(c, GAP, 0);
    lv_obj_set_style_pad_column(c, GAP, 0);
    int cols = dash_grid_columns(card);
    int cw = (w - GAP * (cols - 1)) / cols;
    bool square = dash_grid_square(card);
    const cJSON *k;
    cJSON_ArrayForEach(k, cJSON_GetObjectItemCaseSensitive(card, "cards")) build_card(c, k, cw, square ? cw : 0, d);
}

// Stacks and grids hold cards: nesting deeper than this is shown as a placeholder (bounded stack use, and a card
// six levels down would be a few pixels wide anyway).
#define CARD_MAX_NEST 6
static int card_nest;   // only the LVGL task builds

static lv_obj_t *build_card(lv_obj_t *parent, const cJSON *card, int w, int h, dash_shared_t *d) {
    if (card_nest >= CARD_MAX_NEST) { placeholder(parent, card, w); return NULL; }
    card_nest++;
    switch (dash_card_kind(card)) {
    case CARD_HEADING: heading_card(parent, card, w); break;
    case CARD_DIVIDER: divider_card(parent, w); break;
    case CARD_ENTITIES: entities_card(parent, card, w); break;
    case CARD_GRID: grid_card(parent, card, w, d); break;
    case CARD_PICTURE_GLANCE: case CARD_PICTURE_ENTITY: case CARD_PICTURE: picture_card(parent, card, w, h, d); break;
    case CARD_MARKDOWN: markdown_card(parent, card, w, d); break;
    case CARD_VSTACK: stack_card(parent, card, w, false, d); break;
    case CARD_HSTACK: stack_card(parent, card, w, true, d); break;
    case CARD_TILE: tile_card(parent, card, w); break;
    case CARD_BUTTON: case CARD_LIGHT: button_card(parent, card, w, h); break;
    case CARD_GLANCE: glance_card(parent, card, w); break;
    case CARD_GAUGE: gauge_card(parent, card, w); break;
    case CARD_THERMOSTAT: thermostat_card(parent, card, w); break;
    case CARD_WEATHER: weather_card(parent, card, w); break;
    case CARD_ENTITY: case CARD_SENSOR: entity_card(parent, card, w); break;
    default: placeholder(parent, card, w); break;
    }
    card_nest--;
    return NULL;
}

// ---------------------------------------------------------------- views
static void on_tab(lv_event_t *ev) { want_view = (int)(intptr_t)lv_event_get_user_data(ev); }

static void build_tabs(void) {
    lv_obj_clean(tabs);
    int n = dash_view_count(config);
    for (int i = 0; i < n; i++) {
        char t[48];
        dash_view_title(dash_view(config, i), i, t, sizeof(t));
        lv_obj_t *l = text(tabs, &lv_font_montserrat_20, i == view ? C_TEXT : C_DIM, t);
        lv_obj_set_style_pad_hor(l, 14, 0);
        lv_obj_set_style_pad_ver(l, 18, 0);
        lv_obj_set_style_border_side(l, LV_BORDER_SIDE_BOTTOM, 0);
        lv_obj_set_style_border_color(l, lv_color_hex(C_ACCENT), 0);
        lv_obj_set_style_border_width(l, i == view ? 3 : 0, 0);
        lv_obj_add_flag(l, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(l, on_tab, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
}

static void build_view(dash_shared_t *d) {
    close_sheet();
    n_binds = 0;
    n_thermo = 0;
    stat_cards = 0;
    lv_obj_clean(body);
    lv_obj_scroll_to_y(body, 0, LV_ANIM_OFF);
    for (int i = 0; i < d->n_cameras; i++) d->cameras[i].wanted = false;
    for (int i = 0; i < n_md; i++) md_objs[i] = NULL;
    const cJSON *v = dash_view(config, view);
    dash_view_kind_t kind = dash_view_kind(v);
    const cJSON *mc = cJSON_GetObjectItemCaseSensitive(v, "max_columns");
    int ncols = dash_columns(kind, cJSON_IsNumber(mc) ? mc->valueint : 0, BODY_W);
    int colw = (BODY_W - GAP * 2 * (ncols - 1)) / ncols;
    if (kind == VIEW_SECTIONS) {
        const cJSON *sec;
        cJSON_ArrayForEach(sec, dash_view_sections(v)) {
            lv_obj_t *s = box(body, colw);
            lv_obj_set_flex_flow(s, LV_FLEX_FLOW_ROW_WRAP);
            lv_obj_set_style_pad_row(s, GAP, 0);
            lv_obj_set_style_pad_column(s, GAP, 0);
            const cJSON *card;
            cJSON_ArrayForEach(card, cJSON_GetObjectItemCaseSensitive(sec, "cards")) {
                int span = dash_section_span(card);
                int cw = span >= 12 ? colw : (colw + GAP) * span / 12 - GAP;
                build_card(s, card, cw, 0, d);
            }
        }
    } else if (kind == VIEW_PANEL) {
        const cJSON *first = cJSON_GetArrayItem(dash_view_cards(v), 0);
        if (first) build_card(body, first, BODY_W, 0, d);
    } else {
        // Masonry: each card into the column that is shortest so far.
        const cJSON *cards = dash_view_cards(v), *card;
        int n = cJSON_GetArraySize(cards);
        int *heights = malloc(sizeof(int) * (n + 1)), *col = malloc(sizeof(int) * (n + 1));
        lv_obj_t *columns[8];
        if (ncols > 8) ncols = 8;
        for (int c = 0; c < ncols; c++) {
            columns[c] = box(body, colw);
            lv_obj_set_flex_flow(columns[c], LV_FLEX_FLOW_COLUMN);
            lv_obj_set_style_pad_row(columns[c], GAP, 0);
        }
        if (heights && col) {
            int i = 0;
            cJSON_ArrayForEach(card, cards) heights[i++] = dash_card_height(card, colw);
            dash_masonry(heights, n, ncols, col);
            i = 0;
            cJSON_ArrayForEach(card, cards) build_card(columns[col[i++]], card, colw, 0, d);
        }
        free(heights); free(col);
    }
    for (int i = 0; i < n_binds; i++) apply(d, &binds[i]);
    int pics = 0;
    for (int i = 0; i < n_binds; i++) pics += binds[i].kind == B_CAMERA;
    stat_view = view; stat_cameras = pics;
    dash_cameras_changed();
    printf("DASH view %d drawn: %d cards, %d bound widgets, %d pictures\n", view, stat_cards, n_binds, pics);
    mqtt_link_state_changed();
}

static void collect_md(const cJSON *card, void *ctx) {
    if (dash_card_kind(card) == CARD_MARKDOWN && n_md < DASH_MAX_MARKDOWN) md_cards[n_md++] = card;
}

static void on_gesture(lv_event_t *ev) {
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());
    int n = config ? dash_view_count(config) : 0;
    if (dir == LV_DIR_LEFT && view + 1 < n) want_view = view + 1;
    if (dir == LV_DIR_RIGHT && view > 0) want_view = view - 1;
}


// ---------------------------------------------------------------- the timer: new configuration, states, pictures
static void voice_strip(void) {
    status_t s; status_get(&s);
    const char *icon = NULL, *t = NULL;
    uint32_t color = C_ACCENT;
    if (s.voice == VOICE_RECORDING) { icon = MDI_MICROPHONE; t = "Listening"; color = C_LIVE; }
    else if (s.voice == VOICE_THINKING) { icon = MDI_DOTS; t = s.heard[0] ? s.heard : "Thinking"; }
    else if (s.voice == VOICE_SPEAKING) { icon = MDI_VOLUME; t = s.answer[0] ? s.answer : "Speaking"; }
    else if (s.voice == VOICE_ERROR) { icon = MDI_ALERT; t = s.voice_error; color = C_BAD; }
    lv_obj_set_hidden(toast, !icon);
    if (icon) {
        if (strcmp(lv_label_get_text(toast_icon), icon)) lv_label_set_text(toast_icon, icon);
        lv_obj_set_style_text_color(toast_icon, lv_color_hex(color), 0);
        if (strcmp(lv_label_get_text(toast_text), t)) lv_label_set_text(toast_text, t);
    }
}

static void refresh(lv_timer_t *timer) {
    dash_shared_t *d = dash_lock();
    if (d->pending) {
        close_sheet();
        n_binds = 0;
        lv_obj_clean(body);
        n_thermo = 0;
        cJSON_Delete(config);
        config = d->pending;
        d->pending = NULL;
        bool other_board = strcmp(ui_board, d->pending_board) != 0;
        snprintf(ui_board, sizeof(ui_board), "%s", d->pending_board);
        // Pictures belong to the old layout.
        for (int i = 0; i < DASH_MAX_CAMERAS; i++) { free(shown[i]); shown[i] = NULL; }
        for (int i = 0; i < d->n_cameras; i++) { free(d->cameras[i].ready); d->cameras[i].ready = NULL; }
        d->n_cameras = 0;
        n_md = 0;
        dash_each_card(config, collect_md, NULL);
        stat_views = dash_view_count(config);
        if (d->start_view[0]) { int v = dash_view_find(config, d->start_view); view = v >= 0 ? v : 0; d->start_view[0] = 0; }
        else if (other_board) view = 0;
        if (view >= stat_views) view = 0;
        build_tabs();
        build_view(d);
        mqtt_link_views_changed();
        seen_states = d->store.version; seen_markdown = d->markdown_gen; seen_cameras = d->camera_gen;
        seen_weather = d->weather_gen;
    } else if (config && want_view >= 0) {
        if (want_view != view && want_view < dash_view_count(config)) {
            view = want_view;
            build_tabs();
            build_view(d);
        }
        want_view = -1;
    }
    if (config && d->store.version != seen_states) {
        for (int i = 0; i < n_binds; i++) {
            dash_entity_t *e = dash_store_find(&d->store, binds[i].entity);
            if (!e || e->changed > seen_states || binds[i].kind == B_CAMERA) apply(d, &binds[i]);
        }
        seen_states = d->store.version;
    }
    if (config && d->weather_gen != seen_weather) {
        for (int i = 0; i < n_binds; i++) if (binds[i].kind == B_W_FORECAST) apply(d, &binds[i]);
        seen_weather = d->weather_gen;
    }
    // A tapped thermostat target shows until Home Assistant's own comes back: look again when the hold ends.
    for (int t = 0; t < n_thermo; t++) {
        if (!thermo[t].touched_us || thermo[t].pending || esp_timer_get_time() - thermo[t].touched_us < THERMO_HOLD_US) continue;
        thermo[t].touched_us = 0;
        for (int k = B_T_TARGET; k <= B_T_ARC; k++)   // the target first: the dial follows it
            for (int i = 0; i < n_binds; i++) if (binds[i].kind == k && binds[i].slot == t) apply(d, &binds[i]);
    }
    if (config && d->markdown_gen != seen_markdown) {
        for (int i = 0; i < n_md; i++) if (md_objs[i]) dash_ui_markdown(md_objs[i], d->markdown[i]);
        seen_markdown = d->markdown_gen;
    }
    if (config && d->camera_gen != seen_cameras) {
        for (int i = 0; i < d->n_cameras; i++) {
            dash_camera_t *c = &d->cameras[i];
            for (int b = 0; b < n_binds; b++)   // the last try failed: the picture still shown looks old, and says so
                if (binds[b].kind == B_CAMERA && binds[b].slot == i) {
                    lv_obj_set_style_image_opa(binds[b].obj, c->failed ? LV_OPA_40 : LV_OPA_COVER, 0);
                    if (c->failed && !lv_obj_get_child_count(binds[b].obj))
                        lv_obj_align(text(binds[b].obj, &lv_font_montserrat_20, C_BAD, "Old picture"), LV_ALIGN_TOP_LEFT, 12, 10);
                    lv_obj_t *old = lv_obj_get_child(binds[b].obj, 0);
                    if (old) lv_obj_set_hidden(old, !c->failed);
                }
            if (!c->ready) continue;
            uint16_t *old = shown[i];
            shown[i] = c->ready;
            c->ready = NULL;
            dsc[i] = (lv_image_dsc_t){.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565,
                                                 .w = c->w, .h = c->h, .stride = c->w * 2},
                                      .data_size = c->w * c->h * 2, .data = (const uint8_t *)shown[i]};
            for (int b = 0; b < n_binds; b++)
                if (binds[b].kind == B_CAMERA && binds[b].slot == i) {
                    lv_image_set_src(binds[b].obj, NULL);
                    apply(d, &binds[b]);
                    lv_obj_invalidate(binds[b].obj);
                }
            free(old);
        }
        seen_cameras = d->camera_gen;
    }
    dash_unlock();
    thermo_send();
    if (config && to_front) {
        to_front = false;
        if (ui_app() != APP_HA) ui_open(APP_HA);
    }
    // The dashboard replaces the status screen once there is one.
    if (config && ui_app() == APP_HA && lv_screen_active() == ui_status_screen()) lv_screen_load(scr);
    voice_strip();
}

void dash_ui_start(void) {
    binds = heap_caps_calloc(MAX_BINDINGS, sizeof(binding_t), MALLOC_CAP_SPIRAM);
    scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_set_scrollable(scr, false);
    lv_obj_add_event_cb(scr, on_gesture, LV_EVENT_GESTURE, NULL);

    lv_obj_t *bar = lv_obj_create(scr);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, BOARD_SCREEN_W, BAR_H);
    lv_obj_set_style_bg_color(bar, lv_color_hex(C_BAR), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    tabs = lv_obj_create(bar);
    lv_obj_remove_style_all(tabs);
    lv_obj_set_size(tabs, BOARD_SCREEN_W - STATUSBAR_HOME_W - STATUSBAR_ITEMS_W, BAR_H);
    lv_obj_set_pos(tabs, STATUSBAR_HOME_W, 0);
    lv_obj_set_flex_flow(tabs, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tabs, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scroll_dir(tabs, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(tabs, LV_SCROLLBAR_MODE_OFF);
    statusbar_add(bar, STATUSBAR_FULL);
    statusbar_home(bar);

    body = lv_obj_create(scr);
    lv_obj_remove_style_all(body);
    lv_obj_set_size(body, BOARD_SCREEN_W, BOARD_SCREEN_H - BAR_H);
    lv_obj_set_pos(body, 0, BAR_H);
    lv_obj_set_style_pad_all(body, PAD, 0);
    lv_obj_set_style_pad_column(body, 2 * GAP, 0);
    lv_obj_set_style_pad_row(body, 2 * GAP, 0);
    lv_obj_set_flex_flow(body, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_scroll_dir(body, LV_DIR_VER);

    // Voice: a strip at the bottom while a turn runs (listening, the words heard, the answer, or what went wrong).
    toast = lv_obj_create(scr);
    lv_obj_remove_style_all(toast);
    lv_obj_set_size(toast, 720, 64);
    lv_obj_align(toast, LV_ALIGN_BOTTOM_MID, 0, -16);
    lv_obj_set_style_bg_color(toast, lv_color_hex(C_BAR), 0);
    lv_obj_set_style_bg_opa(toast, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(toast, 32, 0);
    lv_obj_set_style_shadow_width(toast, 24, 0);
    lv_obj_set_style_shadow_opa(toast, LV_OPA_50, 0);
    lv_obj_set_style_pad_hor(toast, 20, 0);
    lv_obj_set_flex_flow(toast, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(toast, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(toast, 14, 0);
    toast_icon = text(toast, &mdi_36, C_ACCENT, "");
    toast_text = text(toast, &lv_font_montserrat_20, C_TEXT, "");
    lv_label_set_long_mode(toast_text, LV_LABEL_LONG_DOT);
    lv_obj_set_width(toast_text, 620);
    lv_obj_add_flag(toast, LV_OBJ_FLAG_HIDDEN);

    lv_timer_create(refresh, 200, NULL);
}
