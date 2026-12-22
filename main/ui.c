#include "ui.h"
#include "web_auth.h"
#include "esp_timer.h"
#include "agent_ui.h"
#include "home_ui.h"
#include "photos_app.h"
#include "privacy.h"
#include "voice_ui.h"
#include "app.h"
#include "clock.h"
#include "store.h"
#include "assist.h"
#include "display.h"
#include "icons.h"
#include "status.h"
#include "update.h"
#include "settings.h"
#include "dash_ui.h"
#include "esp_timer.h"
#include "board.h"
#include "statusbar.h"
#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "lvgl.h"

#define BAR_H STATUSBAR_H   // the same top bar as every other screen
#define FOOT_H 44
#define PANEL_W 300
#define C_BG 0x10151b
#define C_BAR 0x1b222b
#define C_TEXT 0xeef2f6
#define C_DIM 0x7d8894
#define C_ACCENT 0x41bdf5     // Home Assistant blue
#define C_LIVE 0xff5252       // recording
#define C_BAD 0xffb74d

static volatile bool ready;
static lv_obj_t *ha_icon, *ha_text;
static lv_obj_t *state_icon, *state_text, *heard_cap, *heard, *answer_cap, *answer;
static lv_obj_t *panel, *qr, *panel_title, *panel_text, *foot, *ask_btn, *code_btn, *code_label;
static char qr_data[160];
static lv_obj_t *main_scr;
static volatile int tap_x, tap_y;
static volatile int64_t tap_until;
static volatile bool tap_usb;
static lv_indev_t *tap_indev;

static ui_app_t app;
static bool setup_shown;   // the status screen stands in for the home screen while there is no network to use
ui_app_t ui_app(void) { return app; }
int ui_start_app(void) { int a = store_get_int("start_app", 0); return a >= APP_HOME && a <= APP_HA ? a : APP_HOME; }
void ui_set_start_app(int a) { store_set_int("start_app", a); }
lv_obj_t *ui_main_screen(void) {
    const app_t *a = app_get(app);
    if (a && a->screen) return a->screen();
    return setup_shown ? main_scr : home_ui_screen();
}
void ui_open(ui_app_t a) {
    const app_t *def = app_get(a);
    if (def && !def->screen) { settings_open(APP_SETTINGS); return; }
    app = a;
    if (def && def->opening) def->opening();
    settings_left();
    lv_screen_load(ui_main_screen());
    printf("UI open %s\n", a == APP_HOME ? "home" : a == APP_DASHBOARD ? "dashboard" : a == APP_PHOTOS ? "photos" : "ha");
}
// From outside (an assistant): the app comes to the front, the screen wakes. A message or prompt on the screen stays;
// it closes to that app.
void ui_focus(ui_app_t a) {
    screen_wake();
    if (agent_ui_screen() && lv_screen_active() == agent_ui_screen()) {
        app = a;
        if (app_get(a) && app_get(a)->opening) app_get(a)->opening();
        settings_left();
        return;
    }
    ui_open(a);
}
bool ui_open_named(const char *n) {
    if (!strcmp(n, "home")) ui_open(APP_HOME);
    else if (!strcmp(n, "dashboard")) ui_open(APP_DASHBOARD);
    else if (!strcmp(n, "ha")) ui_open(APP_HA);
    else if (!strcmp(n, "photos")) ui_open(APP_PHOTOS);
    else if (!strcmp(n, "photos list")) photos_list_open();
    else if (!strcmp(n, "settings photos")) settings_open(APP_PHOTOS);
    else if (!strcmp(n, "settings") || !strcmp(n, "settings panel")) settings_open(APP_SETTINGS);
    else if (!strcmp(n, "settings dashboard")) settings_open(APP_DASHBOARD);
    else if (!strcmp(n, "settings ha")) settings_open(APP_HA);
    else if (!strcmp(n, "settings about")) settings_open_about();
    else return false;
    return true;
}
lv_obj_t *ui_status_screen(void) { return main_scr; }

bool ui_touch_is_remote(void) { return lv_indev_active() == tap_indev && !tap_usb; }
static volatile int tap_dx, tap_dy, tap_reads;   // reads: a slow screen (the emulator) still sees every touch
#define SWIPE_READS 8
static void touch(int x, int y, int dx, int dy) {
    tap_x = x; tap_y = y; tap_dx = dx; tap_dy = dy;
    tap_until = esp_timer_get_time() + 150000;
    tap_reads = dx || dy ? SWIPE_READS : 1;
}
void ui_tap(int x, int y, bool usb) { tap_usb = usb; touch(x, y, 0, 0); }
void ui_swipe(int x, int y, int to_x, int to_y) { tap_usb = true; touch(x, y, to_x - x, to_y - y); }

static void tap_read(lv_indev_t *indev, lv_indev_data_t *data) {
    int left = tap_reads;
    data->point.x = tap_x + tap_dx * (SWIPE_READS - left) / SWIPE_READS; data->point.y = tap_y + tap_dy * (SWIPE_READS - left) / SWIPE_READS;
    data->state = left > 0 || esp_timer_get_time() < tap_until ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    if (left > 0) tap_reads = left - 1;
}

bool ui_ready(void) { return ready; }

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, "");
    return l;
}

static void set_text(lv_obj_t *l, const char *t) {
    if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t);
}

static void set_color(lv_obj_t *l, uint32_t c) { lv_obj_set_style_text_color(l, lv_color_hex(c), 0); }

static void show(lv_obj_t *o, bool on) {
    lv_obj_set_hidden(o, !on);
}

static void on_ask(lv_event_t *e) { assist_wake("screen"); }
static void refresh(lv_timer_t *t);
// A touch here is the only way (with the USB console) to make a setup-page code; a new one replaces the old.
static void on_show_code(lv_event_t *e) {
    char code[7];
    web_auth_new_code((uint32_t)(esp_timer_get_time() / 1000000), code);
    printf("WEB new code shown on the panel\n");
    refresh(NULL);
}

static void refresh(lv_timer_t *t) {
    status_t s; status_get(&s);
    // Top bar: Home Assistant link on the left; the status items (statusbar.h) on the right.
    set_text(ha_text, "Home Assistant");
    set_color(ha_icon, s.ha == HA_CONNECTED ? C_ACCENT : C_DIM);

    // The main state.
    bool online = s.net == NET_CONNECTED || s.eth_up;
    const char *icon = MDI_ACCOUNT_VOICE, *text = "Say \"Jarvis\"";
    char words[48];
    uint32_t color = C_DIM;
    if (s.voice == VOICE_RECORDING) { icon = MDI_MICROPHONE; text = "Listening"; color = C_LIVE; }
    else if (s.voice == VOICE_THINKING) { icon = MDI_DOTS; text = "Thinking"; color = C_ACCENT; }
    else if (s.voice == VOICE_SPEAKING || s.playing) { icon = MDI_VOLUME; text = "Speaking"; color = C_ACCENT; }
    else if (s.voice == VOICE_ERROR) { icon = MDI_ALERT; text = s.voice_error; color = C_BAD; }
    else if (!online) { icon = MDI_CLOUD_OFF; text = s.setup_ap[0] ? "Connect to Wi-Fi" : "Joining Wi-Fi"; }
    else if (s.openai && s.mic_ok && s.wake_enabled) text = "Say \"Jarvis\" \xE2\x80\xA2 OpenAI";
    else if (s.ha == HA_NOT_SET || s.ha == HA_SIGNING_IN || s.ha == HA_AUTH_FAILED) { icon = MDI_CLOUD_OFF; text = "Sign in to Home Assistant"; }
    else if (s.ha != HA_CONNECTED) { icon = MDI_CLOUD_OFF; ha_app.state(words, sizeof(words)); text = words; }
    else if (!s.mic_ok) { icon = MDI_MICROPHONE_OFF; text = "Microphone unavailable"; }
    else if (!s.wake_enabled) { icon = MDI_MICROPHONE_OFF; text = "Wake word off"; }
    set_text(state_icon, icon); set_color(state_icon, color);
    set_text(state_text, text);
    set_text(heard, s.heard); set_text(answer, s.answer);
    show(heard_cap, s.heard[0]); show(answer_cap, s.answer[0]);

    // Right panel: a QR code for the next setup step, if there is one. The setup page asks for a code that is made
    // only when someone taps Show code here (web_auth.h); while one is showing, the QR link fills it in.
    char data[160] = "", title[64] = "", info[200] = "", code[7] = "", btn[32];
    bool setup_ap = s.setup_ap[0] && !online;
    bool sign_in = online && s.ip[0] && (s.ha == HA_NOT_SET || s.ha == HA_SIGNING_IN || s.ha == HA_AUTH_FAILED);
    if (setup_ap || sign_in) web_auth_code((uint32_t)(esp_timer_get_time() / 1000000), code);
    snprintf(btn, sizeof(btn), code[0] ? "code %s" : "Show code", code);
    if (setup_ap) {
        snprintf(data, sizeof(data), "WIFI:T:WPA;S:%s;P:%s;;", s.setup_ap, s.setup_ap_key);
        snprintf(title, sizeof(title), "Set up Wi-Fi");
        snprintf(info, sizeof(info), "Join %s\npassword %s\nthen open\nhttp://192.168.4.1", s.setup_ap, s.setup_ap_key);
    } else if (sign_in) {
        if (code[0]) snprintf(data, sizeof(data), "http://%s/?code=%s", s.ip, code);
        else snprintf(data, sizeof(data), "http://%s/", s.ip);
        snprintf(title, sizeof(title), "Scan to sign in");
        snprintf(info, sizeof(info), "or open\nhttp://%s\non a phone on this network", s.ip);
    }
    set_text(code_label, btn);
    bool want_panel = data[0] != 0;
    if (want_panel && strcmp(data, qr_data)) {
        snprintf(qr_data, sizeof(qr_data), "%s", data);
        lv_qrcode_update(qr, qr_data, strlen(qr_data));
    }
    show(panel, want_panel);
    set_text(panel_title, title); set_text(panel_text, info);
    int w = BOARD_SCREEN_W - 64 - (want_panel ? PANEL_W + 24 : 0);
    lv_obj_set_width(state_text, w - 136); lv_obj_set_width(heard, w); lv_obj_set_width(answer, w);
    show(ask_btn, (s.ha == HA_CONNECTED || s.openai) && s.voice == VOICE_IDLE && s.mic_ok);

    char f[128];
    snprintf(f, sizeof(f), "%s  \xE2\x80\xA2  %s  \xE2\x80\xA2  %s%s", esp_app_get_description()->version,
             update_running_slot(), s.ip[0] ? s.ip : "no address", s.openai ? "  \xE2\x80\xA2  OpenAI answers"
             : s.ha == HA_NOT_SET ? "" : "  \xE2\x80\xA2  Home Assistant answers");
    set_text(foot, f);
    // Without any network the home screen gives way to this one, which has the QR code of the setup hotspot.
    if (setup_ap != setup_shown) {
        lv_obj_t *was = ui_main_screen();
        setup_shown = setup_ap;
        if (lv_screen_active() == was && was != ui_main_screen()) lv_screen_load(ui_main_screen());
    }
    if (!ready) printf("UI ready\n");
    ready = true;
}

void ui_start(void) {
    if (!display_lock(5000)) return;

    lv_obj_t *scr = lv_screen_active();
    main_scr = scr;
    lv_indev_t *tap = tap_indev = lv_indev_create();
    lv_indev_set_type(tap, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(tap, tap_read);
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_set_scrollable(scr, false);

    lv_obj_t *bar = lv_obj_create(scr);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, BOARD_SCREEN_W, BAR_H);
    lv_obj_set_style_bg_color(bar, lv_color_hex(C_BAR), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    ha_icon = label(bar, &mdi_36, C_DIM); lv_label_set_text(ha_icon, MDI_HOME_ASSISTANT);
    lv_obj_align(ha_icon, LV_ALIGN_LEFT_MID, 72, 0);
    statusbar_home(bar);
    ha_text = label(bar, &lv_font_montserrat_20, C_TEXT);
    lv_obj_align(ha_text, LV_ALIGN_LEFT_MID, 120, 0);
    statusbar_add(bar, STATUSBAR_FULL);

    state_icon = label(scr, &mdi_96, C_DIM);
    lv_obj_set_pos(state_icon, 32, BAR_H + 28);
    state_text = label(scr, &lv_font_montserrat_40, C_TEXT);
    lv_label_set_long_mode(state_text, LV_LABEL_LONG_DOT);
    lv_obj_set_height(state_text, 100);
    lv_obj_set_pos(state_text, 168, BAR_H + 56);

    heard_cap = label(scr, &lv_font_montserrat_20, C_DIM); lv_label_set_text(heard_cap, "Heard");
    lv_obj_set_pos(heard_cap, 32, BAR_H + 160);
    heard = label(scr, &lv_font_montserrat_28, C_TEXT);
    lv_label_set_long_mode(heard, LV_LABEL_LONG_DOT);
    lv_obj_set_height(heard, 72);
    lv_obj_set_pos(heard, 32, BAR_H + 188);
    answer_cap = label(scr, &lv_font_montserrat_20, C_DIM); lv_label_set_text(answer_cap, "Answer");
    lv_obj_set_pos(answer_cap, 32, BAR_H + 276);
    answer = label(scr, &lv_font_montserrat_28, C_ACCENT);
    lv_label_set_long_mode(answer, LV_LABEL_LONG_DOT);
    lv_obj_set_height(answer, 176);
    lv_obj_set_pos(answer, 32, BAR_H + 304);


    panel = lv_obj_create(scr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, PANEL_W, BOARD_SCREEN_H - BAR_H - FOOT_H - 32);
    lv_obj_set_pos(panel, BOARD_SCREEN_W - PANEL_W - 24, BAR_H + 16);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_BAR), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(panel, 12, 0);
    panel_title = label(panel, &lv_font_montserrat_28, C_TEXT);
    lv_obj_align(panel_title, LV_ALIGN_TOP_MID, 0, 16);
    qr = lv_qrcode_create(panel);
    lv_qrcode_set_size(qr, 200);
    lv_qrcode_set_dark_color(qr, lv_color_black());
    lv_qrcode_set_light_color(qr, lv_color_white());
    lv_obj_set_style_border_color(qr, lv_color_white(), 0);
    lv_obj_set_style_border_width(qr, 8, 0);
    lv_obj_align(qr, LV_ALIGN_TOP_MID, 0, 60);
    panel_text = label(panel, &lv_font_montserrat_20, C_TEXT);
    lv_obj_set_width(panel_text, PANEL_W - 24);
    lv_obj_set_style_text_align(panel_text, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(panel_text, LV_ALIGN_TOP_MID, 0, 284);
    code_btn = lv_button_create(panel);
    lv_obj_set_size(code_btn, PANEL_W - 48, 48);
    lv_obj_align(code_btn, LV_ALIGN_BOTTOM_MID, 0, -12);
    lv_obj_set_style_bg_color(code_btn, lv_color_hex(C_BG), 0);
    lv_obj_set_style_shadow_width(code_btn, 0, 0);
    code_label = label(code_btn, &lv_font_montserrat_28, C_TEXT);
    lv_obj_center(code_label);
    lv_obj_add_event_cb(code_btn, on_show_code, LV_EVENT_CLICKED, NULL);
    show(panel, false);

    foot = label(scr, &lv_font_montserrat_20, C_DIM);
    lv_obj_align(foot, LV_ALIGN_BOTTOM_LEFT, 32, -12);
    ask_btn = lv_button_create(scr);
    lv_obj_set_size(ask_btn, 140, 40);
    lv_obj_align(ask_btn, LV_ALIGN_BOTTOM_RIGHT, -24, -4);
    lv_obj_set_style_bg_color(ask_btn, lv_color_hex(C_BAR), 0);
    lv_obj_t *ask = label(ask_btn, &lv_font_montserrat_20, C_TEXT);
    lv_label_set_text(ask, "Ask");
    lv_obj_center(ask);
    lv_obj_add_event_cb(ask_btn, on_ask, LV_EVENT_CLICKED, NULL);
    show(ask_btn, false);

    dash_ui_start();
    for (int i = 0; i < APP_COUNT; i++) if (APPS[i]->start) APPS[i]->start();
    home_ui_start();
    clock_start();
    agent_ui_start();
    voice_ui_start();
    privacy_start();   // last: its sign is above everything
    ui_open(ui_start_app());
    lv_timer_create(refresh, 250, NULL);
    refresh(NULL);
    display_unlock();
}
