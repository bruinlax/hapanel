// The status items of the top bar (see statusbar.h). One timer updates every bar made.
#include "statusbar.h"
#include <stdio.h>
#include <string.h>
#include "audio.h"
#include "brightness.h"
#include "clock.h"
#include "dash_model.h"
#include "icons.h"
#include "privacy.h"
#include "settings.h"
#include "tailnet.h"
#include "ui.h"
#include "status.h"

extern const lv_font_t mdi_28;

#define C_TEXT 0xeef2f6
#define C_DIM 0x7d8894
#define C_LIVE 0xff5252
#define C_BAD 0xffb74d
#define C_VPN 0x66d19e
#define C_TILE 0x1f2731
#define MAX_BARS 8
#define ITEM_GAP 10

typedef struct { lv_obj_t *root, *mic, *ha, *vpn, *net, *vol, *time; } bar_t;
static bar_t bars[MAX_BARS];
static int n_bars;
static lv_timer_t *timer;

static void set_icon(lv_obj_t *l, const char *name, uint32_t color) {
    char g[5];
    if (!name || !dash_icon_glyph(name, g)) { lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN); return; }
    if (strcmp(lv_label_get_text(l), g)) lv_label_set_text(l, g);
    if (!lv_color_eq(lv_obj_get_style_text_color(l, 0), lv_color_hex(color))) lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    if (lv_obj_has_flag(l, LV_OBJ_FLAG_HIDDEN)) lv_obj_remove_flag(l, LV_OBJ_FLAG_HIDDEN);   // changes only: privacy.c calls this often
}

static void update(lv_timer_t *t) {
    (void)t;
    status_t s;
    status_get(&s);
    char now[12];
    bool have_time = clock_text(now, sizeof(now));
    for (int i = 0; i < n_bars; i++) {
        bar_t *b = &bars[i];
        if (!b->net) continue;   // privacy only
        set_icon(b->ha, s.ha == HA_CONNECTED || s.ha == HA_NOT_SET ? NULL : "home-assistant", C_BAD);   // yellow: Home Assistant is set up but not reachable
        // The VPN as a word, not an icon: green once connected, dim while it joins.
        lv_obj_set_flag(b->vpn, LV_OBJ_FLAG_HIDDEN, !tailnet_on());
        lv_obj_set_style_text_color(b->vpn, lv_color_hex(!strcmp(tailnet_state(), "connected") ? C_VPN : C_DIM), 0);
        const char *net = "wifi-off";
        uint32_t net_color = s.net == NET_CONNECTED || s.eth_up ? C_TEXT : C_DIM;
        if (s.eth_up) net = "ethernet";
        else if (s.setup_ap[0]) { net = "access-point"; net_color = C_BAD; }   // the panel's own setup network
        else if (s.net == NET_CONNECTED) {
            static const char *const levels[] = {"wifi-strength-1", "wifi-strength-2", "wifi-strength-3", "wifi-strength-4"};
            int l = s.rssi >= -55 ? 3 : s.rssi >= -66 ? 2 : s.rssi >= -77 ? 1 : 0;
            net = levels[l];
        }
        set_icon(b->net, net, net_color);
        int v = audio_volume();
        set_icon(b->vol, v == 0 ? "volume-off" : v < 34 ? "volume-low" : v < 67 ? "volume-medium" : "volume-high", C_TEXT);
        const char *tt = have_time ? now : "";
        if (strcmp(lv_label_get_text(b->time), tt)) lv_label_set_text(b->time, tt);
        // An empty dark box looks broken: until the time is known the tile is see-through and not tappable. It keeps
        // its place, so the icons beside it do not move when the time arrives.
        lv_obj_t *tile = lv_obj_get_parent(b->time);
        if (have_time != lv_obj_has_flag(tile, LV_OBJ_FLAG_CLICKABLE)) {
            lv_obj_set_style_bg_opa(tile, have_time ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
            if (have_time) lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
            else lv_obj_remove_flag(tile, LV_OBJ_FLAG_CLICKABLE);
        }
    }
}

static void on_settings(lv_event_t *e) {   // the cog opens the section of the app in front
    (void)e;
    settings_open(ui_app());
}
static void on_panel(lv_event_t *e) { (void)e; settings_open(APP_SETTINGS); }
static void go_home(void *arg) { (void)arg; ui_open(APP_HOME); }
static void on_home(lv_event_t *e) { (void)e; lv_async_call(go_home, NULL); }   // later: it may delete this button's page

// The microphone's sign, set by privacy.c before the microphone may be read: crossed out (off), an ear (listening for the
// wake word only), red (recording). True when the screen shown has a bar that now shows it.
bool statusbar_show_mic(int capture) {
    const char *name = capture == CAPTURE_RECORDING ? "microphone" : capture == CAPTURE_LISTENING ? "ear-hearing" : "microphone-off";
    uint32_t color = capture == CAPTURE_RECORDING ? C_LIVE : capture == CAPTURE_LISTENING ? C_TEXT : privacy_muted() ? C_BAD : C_DIM;
    lv_obj_t *now = lv_screen_active();
    bool seen = false;
    for (int i = 0; i < n_bars; i++) {
        set_icon(bars[i].mic, name, color);
        if (lv_obj_get_screen(bars[i].root) == now && !lv_obj_has_flag(bars[i].mic, LV_OBJ_FLAG_HIDDEN)) seen = true;
    }
    return seen;
}

lv_obj_t *statusbar_home(lv_obj_t *bar) {
    lv_obj_t *b = lv_button_create(bar);
    lv_obj_set_size(b, STATUSBAR_HOME_W, lv_pct(100));
    lv_obj_align(b, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_obj_set_style_text_font(l, &mdi_36, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
    lv_label_set_text(l, MDI_HOME);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, on_home, LV_EVENT_CLICKED, NULL);
    return b;
}
static void on_clock(lv_event_t *e) {
    (void)e;
    lv_indev_t *i = lv_indev_active();
    if (i) lv_indev_wait_release(i);
    clock_show();
}

// A bar goes with its screen (settings pages are made afresh each time).
static void on_delete(lv_event_t *e) {
    lv_obj_t *c = lv_event_get_target(e);
    for (int i = 0; i < n_bars; i++)
        if (bars[i].root == c) { bars[i] = bars[--n_bars]; break; }
}

static lv_obj_t *icon(lv_obj_t *parent) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, &mdi_28, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(C_TEXT), 0);
    lv_label_set_text(l, "");
    lv_obj_add_flag(l, LV_OBJ_FLAG_HIDDEN);
    return l;
}

static lv_obj_t *tappable(lv_obj_t *o, lv_event_cb_t cb) {
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(o, 10);
    lv_obj_add_event_cb(o, cb, LV_EVENT_CLICKED, NULL);
    return o;
}

lv_obj_t *statusbar_add(lv_obj_t *bar, statusbar_kind_t kind) {
    if (n_bars >= MAX_BARS) return NULL;
    bar_t *b = &bars[n_bars++];
    memset(b, 0, sizeof(*b));
    lv_obj_t *c = lv_obj_create(bar);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, LV_SIZE_CONTENT, STATUSBAR_H);
    lv_obj_align(c, LV_ALIGN_RIGHT_MID, -8, 0);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_ROW_REVERSE);
    lv_obj_set_flex_align(c, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(c, ITEM_GAP, 0);
    b->root = c;
    lv_obj_add_event_cb(c, on_delete, LV_EVENT_DELETE, NULL);
    if (kind == STATUSBAR_FULL) {
        // The clock tile, 84 x 48.
        lv_obj_t *tile = lv_obj_create(c);
        lv_obj_remove_style_all(tile);
        lv_obj_set_size(tile, 84, STATUSBAR_H - 8);
        lv_obj_set_style_bg_color(tile, lv_color_hex(C_TILE), 0);
        lv_obj_set_style_bg_opa(tile, LV_OPA_TRANSP, 0);   // shown once the time is known (update)
        lv_obj_set_style_radius(tile, 10, 0);
        tappable(tile, on_clock);
        lv_obj_remove_flag(tile, LV_OBJ_FLAG_CLICKABLE);
        b->time = lv_label_create(tile);
        lv_obj_set_style_text_font(b->time, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(b->time, lv_color_hex(C_TEXT), 0);
        lv_label_set_text(b->time, "");
        lv_obj_center(b->time);
        lv_obj_t *cog = icon(c);
        set_icon(cog, "cog-outline", C_TEXT);
        tappable(cog, on_settings);
        lv_obj_t *sun = icon(c);
        set_icon(sun, "brightness-7", C_TEXT);
        tappable(sun, brightness_opener);
        b->vol = tappable(icon(c), on_panel);
        b->net = icon(c);
        b->vpn = tappable(icon(c), on_panel);
        lv_obj_set_style_text_font(b->vpn, &lv_font_montserrat_20, 0);
        lv_label_set_text(b->vpn, "VPN");
        lv_obj_add_flag(b->vpn, LV_OBJ_FLAG_HIDDEN);
        b->ha = icon(c);
    }
    b->mic = kind == STATUSBAR_FULL ? tappable(icon(c), on_panel) : icon(c);   // yellow while muted: Settings > Panel
    statusbar_show_mic(privacy_state());
    if (!timer) timer = lv_timer_create(update, 1000, NULL);
    update(NULL);
    return c;
}
