// The settings screens: Wi-Fi (scan, join with a password, saved networks, forget), volume, the wake word, and
// what is running. Opened from the cog in the status screen's top bar. All calls here run under the LVGL lock.
#include "esp_attr.h"
#include "settings.h"
#include "brightness.h"
#include "app.h"
#include "privacy.h"
#include "clock.h"
#include "statusbar.h"
#include "audio.h"
#include "board.h"
#include "icons.h"
#include "net.h"
#include "status.h"
#include "ui.h"
#include "update.h"
#include "wake.h"
#include "openai.h"
#include "wifilist.h"
#include "web_auth.h"
#include "dash.h"
#include "agent.h"
#include "timezone.h"
#include "tailnet.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "lvgl.h"
#include "sdkconfig.h"

#define C_BG 0x10151b
#define C_CARD 0x1b222b
#define C_LINE 0x2a333d
#define C_TEXT 0xeef2f6
#define C_DIM 0x7d8894
#define C_ACCENT 0x41bdf5
#define C_BAD 0xffb74d
#define HEAD_H 72
#define MAX_ROWS 24

typedef enum { PAGE_NONE, PAGE_MAIN, PAGE_WIFI, PAGE_PASSWORD, PAGE_PHONE, PAGE_CONNECT } page_t;

static page_t page;
static lv_obj_t *scr;            // the settings screen (all pages are rebuilt on it)
static lv_obj_t *body;           // the page content under the header
static lv_timer_t *timer;
// Main page
static lv_obj_t *wifi_value, *vpn_value, *vol_slider, *vol_value, *bright_value, *wake_switch, *ai_switch, *ai_note, *about_text;
#define SECTION_ABOUT (-1)
static int section;              // the app whose section is shown (ui_app_t), or SECTION_ABOUT
static bool phone_photos;        // the QR page is for the page that takes photos (/photos)
static bool phone_direct;        // the QR page was opened from an app, not from the settings: Back goes there
#define SIDE_W 240
#define ROW_W (BOARD_SCREEN_W - SIDE_W - 48)
// Wi-Fi page
static lv_obj_t *wifi_status, *wifi_list, *sheet;
static int shown_scan = -1;
static EXT_RAM_BSS_ATTR char rows[MAX_ROWS][33];  // network names behind the list rows
static bool row_secured[MAX_ROWS], row_saved[MAX_ROWS];
static char chosen[33];          // the network the sheet or the password page is about
// Password page
static lv_obj_t *pw_area, *pw_eye, *pw_note;

static void show_main(void);
static void show_wifi(void);
static void show_password(void);
static void show_phone(bool connect);

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, text);
    return l;
}

static void set_text(lv_obj_t *l, const char *t) {
    if (l && strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t);
}

static lv_obj_t *plain(lv_obj_t *parent) {
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    return o;
}

static lv_obj_t *icon_button(lv_obj_t *parent, const char *glyph, lv_event_cb_t cb) {
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, 64, 56);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_t *l = label(b, &mdi_36, C_TEXT, glyph);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

static lv_obj_t *text_button(lv_obj_t *parent, const char *text, uint32_t bg, lv_event_cb_t cb, void *user) {
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_height(b, 56);
    lv_obj_set_style_pad_hor(b, 28, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_t *l = label(b, &lv_font_montserrat_20, C_TEXT, text);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
    return b;
}

// A page: a header with a back arrow and a title, and an empty body below it.
static lv_obj_t *new_page(const char *title, lv_event_cb_t back, lv_obj_t **header_out) {
    lv_obj_clean(scr);
    sheet = NULL;
    wifi_value = vpn_value = vol_slider = vol_value = bright_value = wake_switch = ai_switch = ai_note = about_text = NULL;
    wifi_status = wifi_list = NULL;
    pw_area = pw_eye = pw_note = NULL;
    lv_obj_t *head = plain(scr);
    lv_obj_set_size(head, BOARD_SCREEN_W, HEAD_H);
    lv_obj_set_style_bg_color(head, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_bg_opa(head, LV_OPA_COVER, 0);
    statusbar_home(head);
    int x = STATUSBAR_HOME_W + 12;
    if (back) {
        lv_obj_align(icon_button(head, MDI_BACK, back), LV_ALIGN_LEFT_MID, STATUSBAR_HOME_W, 0);
        x = STATUSBAR_HOME_W + 72;
    }
    lv_obj_t *t = label(head, &lv_font_montserrat_28, C_TEXT, title);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_set_width(t, BOARD_SCREEN_W - x - STATUSBAR_ITEMS_W - 72);
    lv_obj_align(t, LV_ALIGN_LEFT_MID, x, 0);
    statusbar_add(head, STATUSBAR_FULL);
    if (header_out) *header_out = head;
    body = plain(scr);
    lv_obj_set_size(body, BOARD_SCREEN_W, BOARD_SCREEN_H - HEAD_H);
    lv_obj_set_pos(body, 0, HEAD_H);
    return body;
}

// ---------------------------------------------------------------- main page

static void on_close(lv_event_t *e) { settings_close(); }
static void show_section(void *arg) { (void)arg; if (page == PAGE_MAIN) show_main(); }
static void on_open_wifi(lv_event_t *e) { show_wifi(); }
static void on_open_phone(lv_event_t *e) { phone_direct = phone_photos = false; show_phone(false); }
static void on_start_app(lv_event_t *e) { ui_set_start_app(lv_dropdown_get_selected(lv_event_get_target(e))); }
static void on_zone(lv_event_t *e) {   // the first choice, when no zone was chosen yet, is "Choose"
    int i = lv_dropdown_get_selected(lv_event_get_target(e)) - (clock_zone()[0] ? 0 : 1);
    if (i < 0 || i >= TIMEZONE_COUNT) return;
    char name[40];
    snprintf(name, sizeof(name), "%.*s", (int)strcspn(TIMEZONES[i].iana, " "), TIMEZONES[i].iana);
    bool first = !clock_zone()[0];
    clock_set_zone(name);
    if (first) lv_async_call(show_section, NULL);   // the list no longer needs "Choose"
}
static void on_volume(lv_event_t *e) {
    int v = lv_slider_get_value(vol_slider);
    char t[8]; snprintf(t, sizeof(t), "%d%%", v);
    set_text(vol_value, t);
    if (lv_event_get_code(e) == LV_EVENT_RELEASED) audio_set_volume(v);   // stored once, when let go
}

// Leaving the VPN forgets its identity: joining again needs a new key. So the first tap only asks.
static void on_vpn_out(lv_event_t *e) {
    static uint32_t armed_at;
    lv_obj_t *l = lv_obj_get_child(lv_event_get_target(e), 0);
    if (!armed_at || lv_tick_elaps(armed_at) > 5000) { armed_at = lv_tick_get(); lv_label_set_text(l, "Tap again to sign out"); return; }
    armed_at = 0;
    tailnet_forget();
    printf("TAILNET signed out on the panel\n");
    lv_async_call(show_section, NULL);
}
static void on_mute(lv_event_t *e) { privacy_set_muted(lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED)); }
static void on_wake(lv_event_t *e) { wake_set_enabled(lv_obj_has_state(wake_switch, LV_STATE_CHECKED)); }

static void on_ai(lv_event_t *e) {
    if (!openai_set_active(lv_obj_has_state(ai_switch, LV_STATE_CHECKED))) lv_obj_remove_state(ai_switch, LV_STATE_CHECKED);
}

// Times to choose from (seconds; 0 = never), and their words, in the same order.
static const int CLOCK_CHOICES[] = {0, 30, 60, 120, 300, 600, 1800, -1};
static const int OFF_CHOICES[] = {0, 300, 600, 1800, 3600, 7200, -1};
static const char *choice_words(const int *c) {
    return c == CLOCK_CHOICES ? "Never\n30 seconds\n1 minute\n2 minutes\n5 minutes\n10 minutes\n30 minutes"
                              : "Never\n5 minutes\n10 minutes\n30 minutes\n1 hour\n2 hours";
}
static void on_clock_after(lv_event_t *e) { clock_set_after(CLOCK_CHOICES[lv_dropdown_get_selected(lv_event_get_target(e))]); }
static void on_off_after(lv_event_t *e) { screen_set_off_after(OFF_CHOICES[lv_dropdown_get_selected(lv_event_get_target(e))]); }
static lv_obj_t *dropdown(lv_obj_t *r, int width, lv_event_cb_t cb);
static void time_choice(lv_obj_t *r, const int *choices, int now, lv_event_cb_t cb) {
    lv_obj_t *dd = dropdown(r, 240, cb);
    lv_dropdown_set_options_static(dd, choice_words(choices));
    int sel = 0;
    for (int i = 0; choices[i] >= 0; i++) if (choices[i] == now) sel = i;
    lv_dropdown_set_selected(dd, sel);
}

static lv_obj_t *dropdown(lv_obj_t *r, int width, lv_event_cb_t cb) {
    lv_obj_t *dd = lv_dropdown_create(r);
    lv_obj_set_width(dd, width);
    lv_obj_set_style_text_font(dd, &lv_font_montserrat_20, 0);
    lv_obj_align(dd, LV_ALIGN_RIGHT_MID, -8, 0);
    lv_obj_add_event_cb(dd, cb, LV_EVENT_VALUE_CHANGED, NULL);
    // Dark, as the rest of the page: the box, and the list it opens.
    lv_obj_set_style_bg_color(dd, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_text_color(dd, lv_color_hex(C_TEXT), 0);
    lv_obj_set_style_border_color(dd, lv_color_hex(C_LINE), 0);
    lv_obj_t *list = lv_dropdown_get_list(dd);
    lv_obj_set_style_bg_color(list, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_text_color(list, lv_color_hex(C_TEXT), 0);
    lv_obj_set_style_border_color(list, lv_color_hex(C_LINE), 0);
    lv_obj_set_style_text_font(list, &lv_font_montserrat_20, 0);
    lv_obj_set_style_bg_color(list, lv_color_hex(C_ACCENT), LV_PART_SELECTED | LV_STATE_CHECKED);
    return dd;
}

static lv_obj_t *row(lv_obj_t *parent, const char *glyph, const char *name) {
    lv_obj_t *r = plain(parent);
    lv_obj_set_size(r, ROW_W, 84);
    lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(r, 1, 0);
    lv_obj_set_style_border_color(r, lv_color_hex(C_LINE), 0);
    lv_obj_t *i = label(r, &mdi_36, C_DIM, glyph);
    lv_obj_align(i, LV_ALIGN_LEFT_MID, 8, 0);
    lv_obj_t *n = label(r, &lv_font_montserrat_28, C_TEXT, name);
    lv_obj_align(n, LV_ALIGN_LEFT_MID, 72, 0);
    return r;
}

static lv_obj_t *value(lv_obj_t *r, bool chevron) {   // the row's state, at its right
    lv_obj_t *v = label(r, &lv_font_montserrat_20, C_DIM, "");
    lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
    lv_obj_set_size(v, 360, 24);
    lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(v, LV_ALIGN_RIGHT_MID, chevron ? -48 : -8, 0);
    return v;
}
static lv_obj_t *link_row(lv_obj_t *b, const char *glyph, const char *name, lv_event_cb_t cb) {   // opens another page
    lv_obj_t *r = row(b, glyph, name);
    lv_obj_set_clickable(r, true);
    lv_obj_add_event_cb(r, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_align(label(r, &mdi_36, C_DIM, MDI_CHEVRON), LV_ALIGN_RIGHT_MID, -4, 0);
    return r;
}

// For the apps' sections (settings.h).
lv_obj_t *settings_row(lv_obj_t *list, const char *glyph, const char *name) { return row(list, glyph, name); }
lv_obj_t *settings_row2(lv_obj_t *list, const char *glyph, const char *name, const char *note, lv_obj_t **note_out) {
    lv_obj_t *r = row(list, glyph, name);
    lv_obj_align(lv_obj_get_child(r, 1), LV_ALIGN_LEFT_MID, 72, -14);
    lv_obj_t *n = label(r, &lv_font_montserrat_20, C_DIM, note);
    lv_label_set_long_mode(n, LV_LABEL_LONG_DOT);
    lv_obj_set_size(n, ROW_W - 72 - 200, 24);
    lv_obj_align(n, LV_ALIGN_LEFT_MID, 72, 20);
    if (note_out) *note_out = n;
    return r;
}
lv_obj_t *settings_value(lv_obj_t *r, bool chevron) { return value(r, chevron); }
lv_obj_t *settings_link(lv_obj_t *list, const char *glyph, const char *name, lv_event_cb_t cb) { return link_row(list, glyph, name, cb); }
lv_obj_t *settings_button(lv_obj_t *r, const char *text, uint32_t color, lv_event_cb_t cb, void *user) {
    lv_obj_t *b = text_button(r, text, color, cb, user);
    lv_obj_align(b, LV_ALIGN_RIGHT_MID, -4, 0);
    return b;
}
lv_obj_t *settings_dropdown(lv_obj_t *r, int width, lv_event_cb_t cb) { return dropdown(r, width, cb); }
void settings_set_text(lv_obj_t *l, const char *text) { set_text(l, text); }
void settings_rebuild(void) { lv_async_call(show_section, NULL); }   // later: the pressed button is in what goes
void settings_show_phone(bool connect) { phone_direct = phone_photos = false; show_phone(connect); }
void settings_show_photos_page(void) { phone_direct = false; phone_photos = true; show_phone(false); }

static void refresh_main(void) {
    status_t s; status_get(&s);
    char t[220], tip[16];
    set_text(wifi_value, s.net == NET_CONNECTED ? s.ssid : s.eth_up ? "Ethernet" : "Not connected");
    tailnet_ip(tip, sizeof(tip));
    const char *ts = tailnet_state();
    if (!tailnet_on()) snprintf(t, sizeof(t), "Off: join with a key from your Tailscale or Headscale");
    else if (!strcmp(ts, "connected")) snprintf(t, sizeof(t), "Connected, %s", tip);
    else snprintf(t, sizeof(t), "%s", !strcmp(ts, "key-refused") ? "Key refused" : !strcmp(ts, "error") ? "Cannot reach the server" : "Joining");
    set_text(vpn_value, t);
    snprintf(t, sizeof(t), "%d%%", screen_brightness());
    set_text(bright_value, t);
    if (section >= 0 && app_get(section) && app_get(section)->settings_refresh) app_get(section)->settings_refresh();
    if (about_text) {
        char other[16], other_version[32];
        update_other_slot(other, sizeof(other), other_version, sizeof(other_version));
        snprintf(t, sizeof(t), "hapanel %s\n\nRunning from %s\n%s%s\nAddress %s%s%s", esp_app_get_description()->version, update_running_slot(),
                 other_version[0] ? "Previous version " : "No previous version", other_version, s.ip[0] ? s.ip : "none", tip[0] ? "\nVPN address " : "", tip);
        set_text(about_text, t);
    }
}

static void section_panel(lv_obj_t *b) {
    wifi_value = value(link_row(b, MDI_WIFI_4, "Wi-Fi", on_open_wifi), true);
    // The VPN: the word in place of an icon, as in the status bar. Joined on the setup page; left here (twice to be sure).
    lv_obj_t *vr = row(b, "", "VPN");
    lv_obj_align(label(vr, &lv_font_montserrat_20, C_ACCENT, "VPN"), LV_ALIGN_LEFT_MID, 10, 0);
    lv_obj_add_flag(lv_obj_get_child(vr, 1), LV_OBJ_FLAG_HIDDEN);   // the name: the word already says it
    lv_obj_t *vn = label(vr, &lv_font_montserrat_28, C_TEXT, "Tailscale VPN");
    lv_obj_align(vn, LV_ALIGN_LEFT_MID, 72, -14);
    vpn_value = label(vr, &lv_font_montserrat_20, C_DIM, "");
    lv_label_set_long_mode(vpn_value, LV_LABEL_LONG_DOT);
    lv_obj_set_size(vpn_value, ROW_W - 72 - 220, 24);
    lv_obj_align(vpn_value, LV_ALIGN_LEFT_MID, 72, 20);
    if (tailnet_on()) lv_obj_align(text_button(vr, "Sign out", 0x6b2b2b, on_vpn_out, NULL), LV_ALIGN_RIGHT_MID, -4, 0);
    else lv_obj_align(text_button(vr, "Join", C_LINE, on_open_phone, NULL), LV_ALIGN_RIGHT_MID, -4, 0);

    lv_obj_t *r = row(b, MDI_VOLUME, "Volume");
    vol_slider = lv_slider_create(r);
    lv_slider_set_range(vol_slider, 0, CONFIG_HAPANEL_SPEAKER_VOLUME_MAX);
    lv_slider_set_value(vol_slider, audio_volume(), LV_ANIM_OFF);
    lv_obj_set_width(vol_slider, 340);
    lv_obj_align(vol_slider, LV_ALIGN_RIGHT_MID, -100, 0);
    lv_obj_set_ext_click_area(vol_slider, 20);
    lv_obj_add_event_cb(vol_slider, on_volume, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(vol_slider, on_volume, LV_EVENT_RELEASED, NULL);
    vol_value = label(r, &lv_font_montserrat_20, C_DIM, "");
    lv_obj_align(vol_value, LV_ALIGN_RIGHT_MID, -8, 0);
    char t[8]; snprintf(t, sizeof(t), "%d%%", audio_volume()); lv_label_set_text(vol_value, t);

    bright_value = value(link_row(b, MDI_BRIGHTNESS, "Brightness", brightness_opener), true);

    status_t s; status_get(&s);
    r = row(b, MDI_MICROPHONE_OFF, "Mute the microphone");
    lv_obj_t *mute = lv_switch_create(r);
    lv_obj_set_size(mute, 84, 44);
    lv_obj_align(mute, LV_ALIGN_RIGHT_MID, -8, 0);
    if (privacy_muted()) lv_obj_add_state(mute, LV_STATE_CHECKED);
    lv_obj_add_event_cb(mute, on_mute, LV_EVENT_VALUE_CHANGED, NULL);

    r = row(b, MDI_MICROPHONE, "Wake word \"Jarvis\"");
    wake_switch = lv_switch_create(r);
    lv_obj_set_size(wake_switch, 84, 44);
    lv_obj_align(wake_switch, LV_ALIGN_RIGHT_MID, -8, 0);
    if (s.wake_enabled) lv_obj_add_state(wake_switch, LV_STATE_CHECKED);
    lv_obj_add_event_cb(wake_switch, on_wake, LV_EVENT_VALUE_CHANGED, NULL);

    r = row(b, MDI_ROBOT, "Always answer with OpenAI");
    lv_obj_align(lv_obj_get_child(r, 1), LV_ALIGN_LEFT_MID, 72, -14);
    ai_note = label(r, &lv_font_montserrat_20, C_DIM, openai_has_key()
                    ? "Off: Home Assistant answers, OpenAI only while it is away."
                    : "Home Assistant answers. Add an OpenAI key on the setup page.");
    lv_label_set_long_mode(ai_note, LV_LABEL_LONG_DOT);
    lv_obj_set_size(ai_note, ROW_W - 72 - 104, 24);
    lv_obj_align(ai_note, LV_ALIGN_LEFT_MID, 72, 20);
    ai_switch = lv_switch_create(r);
    lv_obj_set_size(ai_switch, 84, 44);
    lv_obj_align(ai_switch, LV_ALIGN_RIGHT_MID, -8, 0);
    if (s.openai) lv_obj_add_state(ai_switch, LV_STATE_CHECKED);
    if (!openai_has_key()) lv_obj_add_state(ai_switch, LV_STATE_DISABLED);
    lv_obj_add_event_cb(ai_switch, on_ai, LV_EVENT_VALUE_CHANGED, NULL);

    r = row(b, MDI_HOME, "Start with");
    lv_obj_t *dd = dropdown(r, 300, on_start_app);
    lv_dropdown_set_options_static(dd, "Home\nDashboard\nHome Assistant");
    lv_dropdown_set_selected(dd, ui_start_app());
    r = row(b, MDI_CLOCK, "Time zone");
    static EXT_RAM_BSS_ATTR char zones[700];
    zones[0] = 0;
    int zone = timezone_find(clock_zone());
    if (zone < 0) strcpy(zones, "Choose\n");
    for (int i = 0; i < TIMEZONE_COUNT; i++) {
        size_t at = strlen(zones);
        snprintf(zones + at, sizeof(zones) - at, "%s%s", TIMEZONES[i].label, i + 1 < TIMEZONE_COUNT ? "\n" : "");
    }
    dd = dropdown(r, 300, on_zone);
    lv_dropdown_set_options_static(dd, zones);
    lv_dropdown_set_selected(dd, zone < 0 ? 0 : zone);
    r = row(b, MDI_CLOCK, "Clock after no touch");
    time_choice(r, CLOCK_CHOICES, clock_after(), on_clock_after);
    r = row(b, MDI_SLEEP, "Screen off after no touch");
    time_choice(r, OFF_CHOICES, screen_off_after(), on_off_after);
    link_row(b, MDI_LOCK, "Set up from a phone", on_open_phone);
}

static void show_main(void);
static void on_section(lv_event_t *e) {
    section = (int)(intptr_t)lv_event_get_user_data(e);
    lv_async_call(show_section, NULL);   // later: it deletes the button that was pressed
}

static void show_main(void) {
    // The sidebar: the panel's own section (the Settings app's), then each other app that has one, then About.
    int ids[6], n = 0;
    ids[n++] = APP_SETTINGS;
    for (int i = 0; i < APP_COUNT && n < 5; i++) if (APPS[i]->settings && APPS[i]->id != APP_SETTINGS) ids[n++] = APPS[i]->id;
    ids[n++] = SECTION_ABOUT;
    page = PAGE_MAIN;
    lv_obj_t *all = new_page("Settings", ui_app() == APP_HOME ? NULL : on_close, NULL);
    lv_obj_t *menu = plain(all);
    lv_obj_set_size(menu, SIDE_W, BOARD_SCREEN_H - HEAD_H);
    lv_obj_set_flex_flow(menu, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(menu, 8, 0);
    lv_obj_set_style_pad_row(menu, 4, 0);
    for (int i = 0; i < n; i++) {
        const app_t *a = ids[i] == SECTION_ABOUT ? NULL : app_get(ids[i]);
        lv_obj_t *m = plain(menu);
        lv_obj_set_size(m, SIDE_W - 16, 64);
        lv_obj_set_style_radius(m, 12, 0);
        lv_obj_set_style_bg_color(m, lv_color_hex(C_LINE), 0);
        lv_obj_set_style_bg_opa(m, ids[i] == section ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_clickable(m, true);
        lv_obj_add_event_cb(m, on_section, LV_EVENT_CLICKED, (void *)(intptr_t)ids[i]);
        lv_obj_align(label(m, &mdi_36, ids[i] == section ? C_ACCENT : C_DIM, a ? a->glyph : MDI_INFO), LV_ALIGN_LEFT_MID, 10, 0);
        lv_obj_align(label(m, &lv_font_montserrat_20, C_TEXT, a ? a->section : "About"), LV_ALIGN_LEFT_MID, 58, 0);
    }
    lv_obj_t *b = plain(all);
    lv_obj_set_size(b, BOARD_SCREEN_W - SIDE_W, BOARD_SCREEN_H - HEAD_H);
    lv_obj_set_pos(b, SIDE_W, 0);
    lv_obj_set_scroll_dir(b, LV_DIR_VER);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_left(b, 16, 0);
    lv_obj_set_style_pad_top(b, 8, 0);
    const app_t *a = section == SECTION_ABOUT ? NULL : app_get(section);
    if (a && a->settings) a->settings(b);
    else {
        about_text = label(b, &lv_font_montserrat_20, C_DIM, "");
        lv_obj_set_style_text_line_space(about_text, 10, 0);
        lv_obj_set_style_pad_all(about_text, 16, 0);
    }
    refresh_main();
}

static void panel_state(char *out, size_t size) {
    status_t s;
    status_get(&s);
    snprintf(out, size, "%s", s.net == NET_CONNECTED ? s.ssid : s.eth_up ? "Ethernet" : s.setup_ap[0] ? "Setup hotspot" : "No network");
}
const app_t settings_app = {APP_SETTINGS, "Settings", "Panel", MDI_COG, 0x475463, NULL, NULL, panel_state, section_panel, NULL, NULL};

static void on_back_main(lv_event_t *e) { show_main(); }
static void on_back_phone(lv_event_t *e) { if (phone_direct) settings_close(); else show_main(); }

// ---------------------------------------------------------------- Set up from a phone
// The code the setup web page asks for (web_auth.h), with a QR code that opens the page with the code filled in. A
// code is made when this page opens and on New code, never by itself; it is good for one sign-in within 10 minutes.
static lv_obj_t *phone_qr, *phone_code, *phone_note;
static char phone_data[96];
static bool phone_connect;   // the QR code opens the page for assistants (/connect) rather than the first one

static void refresh_phone(void) {
    status_t s; status_get(&s);
    char code[7], t[240], data[96];
    bool have = web_auth_code((uint32_t)(esp_timer_get_time() / 1000000), code);
    if (!s.ip[0]) snprintf(t, sizeof(t), "The panel has no network address yet.");
    else if (!have) snprintf(t, sizeof(t), "The code was used or has expired. Tap New code for another.");
    else snprintf(t, sizeof(t), "Scan the code, or open\nhttp://%s%s\non a %s on this network and enter the code. "
                  "It works once, for 10 minutes.", s.ip, phone_connect ? "/connect" : phone_photos ? "/photos" : "", phone_connect ? "computer" : "phone");
    set_text(phone_note, t);
    set_text(phone_code, have && s.ip[0] ? code : "------");
    const char *path = phone_connect ? "connect" : phone_photos ? "photos" : "";
    if (have && s.ip[0]) snprintf(data, sizeof(data), "http://%s/%s?code=%s", s.ip, path, code);
    else snprintf(data, sizeof(data), "http://%s/%s", s.ip, path);
    if (strcmp(data, phone_data)) {
        snprintf(phone_data, sizeof(phone_data), "%s", data);
        lv_qrcode_update(phone_qr, phone_data, strlen(phone_data));
    }
}

static void on_new_code(lv_event_t *e) {
    char code[7];
    web_auth_new_code((uint32_t)(esp_timer_get_time() / 1000000), code);
    printf("WEB new code shown on the panel\n");
    refresh_phone();
}

static void show_phone(bool connect) {
    page = connect ? PAGE_CONNECT : PAGE_PHONE;
    phone_connect = connect;
    lv_obj_t *b = new_page(connect ? "Connect an assistant" : phone_photos ? "Add photos from a phone" : "Set up from a phone", on_back_phone, NULL);
    phone_qr = lv_qrcode_create(b);
    lv_qrcode_set_size(phone_qr, 280);
    lv_qrcode_set_dark_color(phone_qr, lv_color_black());
    lv_qrcode_set_light_color(phone_qr, lv_color_white());
    lv_obj_set_style_border_color(phone_qr, lv_color_white(), 0);
    lv_obj_set_style_border_width(phone_qr, 10, 0);
    lv_obj_align(phone_qr, LV_ALIGN_LEFT_MID, 64, 0);
    phone_code = label(b, &lv_font_montserrat_40, C_TEXT, "");
    lv_obj_align(phone_code, LV_ALIGN_TOP_LEFT, 420, 90);
    phone_note = label(b, &lv_font_montserrat_28, C_DIM, "");
    lv_label_set_long_mode(phone_note, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(phone_note, BOARD_SCREEN_W - 420 - 48);
    lv_obj_align(phone_note, LV_ALIGN_TOP_LEFT, 420, 180);
    lv_obj_t *again = text_button(b, "New code", C_LINE, on_new_code, NULL);
    lv_obj_align(again, LV_ALIGN_TOP_LEFT, 420, 400);
    phone_data[0] = 0;
    on_new_code(NULL);   // opening this page is the touch that asks for a code
}

static void on_rescan(lv_event_t *e) {
    net_scan_request();
    set_text(wifi_status, "Looking for networks");
}

static void close_sheet(void) {
    if (sheet) { lv_obj_delete(sheet); sheet = NULL; }
}
static void on_sheet_cancel(lv_event_t *e) { close_sheet(); }
static void on_sheet_join(lv_event_t *e) { close_sheet(); net_join_saved(chosen); }
static void on_sheet_forget(lv_event_t *e) {
    close_sheet();
    net_forget(chosen);
    shown_scan = -1;   // redraw the list
}

// A small panel over the list: what to do with a saved network.
static void open_sheet(void) {
    close_sheet();
    sheet = plain(scr);
    lv_obj_set_size(sheet, BOARD_SCREEN_W, BOARD_SCREEN_H);
    lv_obj_set_style_bg_color(sheet, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(sheet, LV_OPA_60, 0);
    lv_obj_set_clickable(sheet, true);
    lv_obj_t *card = plain(sheet);
    lv_obj_set_size(card, 620, 250);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 14, 0);
    lv_obj_t *t = label(card, &lv_font_montserrat_28, C_TEXT, chosen);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    lv_obj_set_width(t, 560);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 28);
    status_t s; status_get(&s);
    bool current = s.net == NET_CONNECTED && !strcmp(s.ssid, chosen);
    lv_obj_t *n = label(card, &lv_font_montserrat_20, C_DIM,
                        current ? "Connected. Forgetting it makes the panel leave this network."
                                : "Saved network");
    lv_obj_set_width(n, 560);
    lv_obj_set_style_text_align(n, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(n, LV_ALIGN_TOP_MID, 0, 80);
    lv_obj_t *bar = plain(card);
    lv_obj_set_size(bar, 580, 64);
    lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, -20);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    text_button(bar, "Forget", 0x6b2b2b, on_sheet_forget, NULL);
    if (!current) text_button(bar, "Join", 0x1f6f9a, on_sheet_join, NULL);
    text_button(bar, "Cancel", C_LINE, on_sheet_cancel, NULL);
}

static void on_row(lv_event_t *e) {
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i < 0 || i >= MAX_ROWS) return;
    snprintf(chosen, sizeof(chosen), "%s", rows[i]);
    if (row_saved[i]) open_sheet();
    else if (!row_secured[i]) net_set_wifi(chosen, "");
    else show_password();
}

static void fill_list(void) {
    net_seen_t seen[MAX_ROWS];
    int n = net_scan_results(seen, MAX_ROWS);
    char saved_names[WL_MAX][33];
    int ns = net_saved_names(saved_names, WL_MAX);
    status_t s; status_get(&s);
    lv_obj_clean(wifi_list);
    int count = 0;
    // Networks in range, strongest first; then saved networks not in range.
    for (int pass = 0; pass < 2; pass++) {
        int m = pass == 0 ? n : ns;
        for (int k = 0; k < m && count < MAX_ROWS; k++) {
            const char *name = pass == 0 ? seen[k].ssid : saved_names[k];
            if (pass == 1) {
                bool in_range = false;
                for (int j = 0; j < n; j++) if (!strcmp(seen[j].ssid, name)) in_range = true;
                if (in_range) continue;
            }
            bool saved = pass == 0 ? seen[k].saved : true;
            snprintf(rows[count], sizeof(rows[count]), "%s", name);
            row_secured[count] = pass == 0 ? seen[k].secured : true;
            row_saved[count] = saved;
            lv_obj_t *r = plain(wifi_list);
            lv_obj_set_size(r, BOARD_SCREEN_W - 64, 76);
            lv_obj_set_style_border_side(r, LV_BORDER_SIDE_BOTTOM, 0);
            lv_obj_set_style_border_width(r, 1, 0);
            lv_obj_set_style_border_color(r, lv_color_hex(C_LINE), 0);
            lv_obj_set_clickable(r, true);
            lv_obj_add_event_cb(r, on_row, LV_EVENT_CLICKED, (void *)(intptr_t)count);
            static const char *const bars[] = {MDI_WIFI_1, MDI_WIFI_1, MDI_WIFI_2, MDI_WIFI_3, MDI_WIFI_4};
            lv_obj_t *ic = label(r, &mdi_36, pass == 0 ? C_TEXT : C_DIM,
                                 pass == 0 ? bars[wl_bars(seen[k].rssi)] : MDI_WIFI_NONE);
            lv_obj_align(ic, LV_ALIGN_LEFT_MID, 8, 0);
            lv_obj_t *nm = label(r, &lv_font_montserrat_28, C_TEXT, name);
            lv_label_set_long_mode(nm, LV_LABEL_LONG_DOT);
            lv_obj_set_width(nm, 560);
            lv_obj_align(nm, LV_ALIGN_LEFT_MID, 72, 0);
            bool current = s.net == NET_CONNECTED && !strcmp(s.ssid, name);
            const char *tag = current ? "Connected" : saved ? (pass == 0 ? "Saved" : "Saved, not in range") : "";
            lv_obj_t *tg = label(r, &lv_font_montserrat_20, current ? C_ACCENT : C_DIM, tag);
            lv_obj_align(tg, LV_ALIGN_RIGHT_MID, -64, 0);
            if (row_secured[count]) {
                lv_obj_t *lk = label(r, &mdi_36, C_DIM, MDI_LOCK);
                lv_obj_align(lk, LV_ALIGN_RIGHT_MID, -8, 0);
            }
            count++;
        }
    }
    if (!count) {
        lv_obj_t *l = label(wifi_list, &lv_font_montserrat_20, C_DIM, "No networks found");
        lv_obj_set_style_pad_top(l, 24, 0);
    }
}

static void refresh_wifi(void) {
    net_join_t j = net_join_status();
    status_t s; status_get(&s);
    char t[128];
    uint32_t color = C_DIM;
    if (j.state == NET_JOIN_TRYING) { snprintf(t, sizeof(t), "Joining %s", j.ssid); color = C_ACCENT; }
    else if (j.state == NET_JOIN_FAILED) {
        if (s.net == NET_CONNECTED) snprintf(t, sizeof(t), "%s: %s. Still on %s.", j.ssid, j.message, s.ssid);
        else snprintf(t, sizeof(t), "%s: %s. Not connected to Wi-Fi.", j.ssid, j.message);
        color = C_BAD;
    } else if (j.state == NET_JOIN_OK && s.net == NET_CONNECTED && !strcmp(j.ssid, s.ssid)) {
        snprintf(t, sizeof(t), "Connected to %s", s.ssid); color = C_ACCENT;
    } else if (s.net == NET_CONNECTED) snprintf(t, sizeof(t), "Connected to %s", s.ssid);
    else snprintf(t, sizeof(t), "Not connected. Choose a network.");
    set_text(wifi_status, t);
    lv_obj_set_style_text_color(wifi_status, lv_color_hex(color), 0);
    static net_join_state_t last_state = NET_JOIN_IDLE;
    if (net_scan_generation() != shown_scan || j.state != last_state) {
        shown_scan = net_scan_generation();
        last_state = j.state;
        if (!sheet) fill_list();
    }
}

static void show_wifi(void) {
    page = PAGE_WIFI;
    lv_obj_t *head;
    lv_obj_t *b = new_page("Wi-Fi", on_back_main, &head);
    lv_obj_t *rb = icon_button(head, MDI_REFRESH, on_rescan);
    lv_obj_align(rb, LV_ALIGN_RIGHT_MID, -STATUSBAR_ITEMS_W, 0);   // left of the status items
    wifi_status = label(b, &lv_font_montserrat_20, C_DIM, "");
    lv_label_set_long_mode(wifi_status, LV_LABEL_LONG_DOT);
    lv_obj_set_width(wifi_status, BOARD_SCREEN_W - 64);
    lv_obj_set_pos(wifi_status, 32, 16);
    wifi_list = plain(b);
    lv_obj_set_size(wifi_list, BOARD_SCREEN_W, BOARD_SCREEN_H - HEAD_H - 56);
    lv_obj_set_pos(wifi_list, 0, 56);
    lv_obj_set_style_pad_hor(wifi_list, 32, 0);
    lv_obj_set_flex_flow(wifi_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(wifi_list, true);
    lv_obj_set_scroll_dir(wifi_list, LV_DIR_VER);
    shown_scan = -1;
    net_scan_request();
    refresh_wifi();
}

// ---------------------------------------------------------------- password page

static void wipe_password(void) {
    if (pw_area) lv_textarea_set_text(pw_area, "");
}

static void on_back_wifi(lv_event_t *e) { wipe_password(); show_wifi(); }

static void on_eye(lv_event_t *e) {
    bool hidden = lv_textarea_get_password_mode(pw_area);
    lv_textarea_set_password_mode(pw_area, !hidden);
    lv_label_set_text(lv_obj_get_child(pw_eye, 0), hidden ? MDI_EYE_OFF : MDI_EYE);
}

static void on_join(lv_event_t *e) {
    const char *p = lv_textarea_get_text(pw_area);
    if (!wl_check(chosen, p)) {
        set_text(pw_note, "A Wi-Fi password has 8 to 63 characters.");
        lv_obj_set_style_text_color(pw_note, lv_color_hex(C_BAD), 0);
        return;
    }
    net_set_wifi(chosen, p);
    wipe_password();
    show_wifi();
}

static void show_password(void) {
    page = PAGE_PASSWORD;
    char title[64];
    snprintf(title, sizeof(title), "Join %s", chosen);
    lv_obj_t *b = new_page(title, on_back_wifi, NULL);
    pw_area = lv_textarea_create(b);
    lv_textarea_set_one_line(pw_area, true);
    lv_textarea_set_password_mode(pw_area, true);
    lv_textarea_set_password_show_time(pw_area, 0);   // never show the last character typed
    lv_textarea_set_max_length(pw_area, 64);
    lv_textarea_set_placeholder_text(pw_area, "Password");
    lv_obj_set_style_text_font(pw_area, &lv_font_montserrat_28, 0);
    lv_obj_set_size(pw_area, 640, 64);
    lv_obj_set_pos(pw_area, 32, 20);
    lv_obj_add_state(pw_area, LV_STATE_FOCUSED);
    pw_eye = icon_button(b, MDI_EYE, on_eye);
    lv_obj_set_pos(pw_eye, 684, 24);
    lv_obj_t *join = text_button(b, "Join", 0x1f6f9a, on_join, NULL);
    lv_obj_set_pos(join, 780, 24);
    pw_note = label(b, &lv_font_montserrat_20, C_DIM, "The password stays on this panel.");
    lv_obj_set_pos(pw_note, 36, 96);
    lv_obj_t *kb = lv_keyboard_create(b);
    lv_obj_set_size(kb, BOARD_SCREEN_W, 380);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_text_font(kb, &lv_font_montserrat_28, 0);
    lv_keyboard_set_textarea(kb, pw_area);
    lv_obj_add_event_cb(kb, on_join, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(kb, on_back_wifi, LV_EVENT_CANCEL, NULL);
}

// ---------------------------------------------------------------- open / close

static void tick(lv_timer_t *t) {
    if (page == PAGE_MAIN) refresh_main();
    else if (page == PAGE_WIFI) refresh_wifi();
    else if (page == PAGE_PHONE || page == PAGE_CONNECT) refresh_phone();
}

static void open_screen(void) {
    if (!scr) {
        scr = lv_obj_create(NULL);
        lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
        lv_obj_set_scrollable(scr, false);
        timer = lv_timer_create(tick, 500, NULL);
    }
}

void settings_open(ui_app_t app) {
    const app_t *a = app_get(app);
    open_screen();
    wipe_password();
    section = a && a->settings ? (int)app : APP_SETTINGS;
    show_main();
    lv_screen_load(scr);
    printf("UI settings\n");
}

void settings_open_about(void) {
    settings_open(APP_SETTINGS);
    section = SECTION_ABOUT;
    show_main();
}

void settings_open_photos_page(void) { settings_open_phone(false); phone_photos = true; show_phone(false); }
bool settings_setting_up(void) { return scr && lv_screen_active() == scr && page > PAGE_MAIN; }

void settings_open_phone(bool connect) {
    open_screen();
    phone_direct = true;
    phone_photos = false;
    show_phone(connect);
    lv_screen_load(scr);
    printf("UI settings\n");
}

void settings_left(void) {
    if (page == PAGE_NONE) return;
    wipe_password();
    page = PAGE_NONE;
    pw_area = NULL;
}

void settings_close(void) {
    settings_left();
    lv_screen_load(ui_main_screen());
}

bool settings_type(const char *text) {
    if (page != PAGE_PASSWORD || !pw_area) return false;
    lv_textarea_add_text(pw_area, text);
    return true;
}

const char *settings_page(void) {
    static const char *const names[] = {"status", "settings", "wifi", "password", "phone", "connect"};
    return names[page];
}
