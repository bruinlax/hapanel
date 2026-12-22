// The Dashboard app: a large clock, and the assistants connected to the panel through MCP (docs/AGENT.md).
#include "app.h"
#include "agent.h"
#include "agent_keys.h"
#include "board.h"
#include "clock.h"
#include "icons.h"
#include "settings.h"
#include "statusbar.h"
#include <stdio.h>
#include <string.h>

#define C_TEXT 0xeef2f6
#define C_DIM 0x8b97a4
#define C_ACCENT 0x41bdf5
#define C_CARD 0x1b222b

static lv_obj_t *desk, *desk_time, *desk_date, *link_icon, *link_text, *connect;

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, text);
    return l;
}
static void set_text(lv_obj_t *l, const char *t) { if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t); }

#define RING_D 420
#define RING_Y (-14)              // centred between the status bar and the line about what is connected
#define C_RING 0x00ff00           // a solid #00FF00 circle
#define C_RING_IDLE 0x00b000      // the same green, deeper, while no assistant is connected
#define C_ON_RING 0x06140a        // the time on the green
#define C_ON_RING_DIM 0x0b3315    // the date
LV_FONT_DECLARE(clock_mid);       // Inter SemiBold 120 px, digits and colon (tools/make_fonts.sh)
static lv_obj_t *ring;

static void on_connect(lv_event_t *e) { (void)e; settings_open_phone(true); }

static void tick(lv_timer_t *timer) {
    (void)timer;
    if (agent_take_focus()) ui_focus(APP_DASHBOARD);   // an assistant asked for the screen (AGENT FOCUS)
    if (lv_screen_active() != desk) return;
    char t[96], who[96];
    int n = agent_clients(who, sizeof(who));
    bool known = clock_text(t, sizeof(t));   // until the time is known, no clock: only a word on the date line
    lv_obj_set_hidden(desk_time, !known);
    if (known) set_text(desk_time, t);
    if (known) clock_date(t, sizeof(t));
    set_text(desk_date, known ? t : "Waiting for the time");
    lv_obj_set_style_bg_color(ring, lv_color_hex(n ? C_RING : C_RING_IDLE), 0);
    set_text(link_icon, n ? MDI_LINK : MDI_LINK_OFF);
    lv_obj_set_style_text_color(link_icon, lv_color_hex(n ? C_ACCENT : C_DIM), 0);
    set_text(link_text, n ? who : "Idle");
    lv_obj_set_style_text_color(link_text, lv_color_hex(n ? C_TEXT : C_DIM), 0);
    lv_obj_set_hidden(connect, n > 0);
}

static void start(void) {
    desk = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(desk, lv_color_hex(0x10151b), 0);   // flat: the green circle is the only colour
    lv_obj_set_scrollable(desk, false);
    lv_obj_t *b = lv_obj_create(desk);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, BOARD_SCREEN_W, STATUSBAR_H);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    statusbar_home(b);
    statusbar_add(b, STATUSBAR_FULL);
    // The assistant's face: the clock on a solid green circle (#00FF00); a deeper green while idle.
    ring = lv_obj_create(desk);
    lv_obj_remove_style_all(ring);
    lv_obj_set_size(ring, RING_D, RING_D);
    lv_obj_align(ring, LV_ALIGN_CENTER, 0, RING_Y);
    lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(ring, lv_color_hex(C_RING_IDLE), 0);
    lv_obj_set_style_bg_opa(ring, LV_OPA_COVER, 0);
    lv_obj_remove_flag(ring, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    desk_time = label(ring, &clock_mid, C_ON_RING, "");   // dark on the green: about 15:1
    lv_obj_align(desk_time, LV_ALIGN_CENTER, 0, -22);
    desk_date = label(ring, &lv_font_montserrat_28, C_ON_RING_DIM, "");
    lv_obj_align(desk_date, LV_ALIGN_CENTER, 0, 70);
    // What is connected: a line at the bottom, with a button only while there is nothing.
    lv_obj_t *foot = lv_obj_create(desk);
    lv_obj_remove_style_all(foot);
    lv_obj_set_size(foot, BOARD_SCREEN_W, 64);
    lv_obj_align(foot, LV_ALIGN_BOTTOM_MID, 0, -28);
    lv_obj_set_flex_flow(foot, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(foot, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(foot, 14, 0);
    link_icon = label(foot, &mdi_36, C_DIM, MDI_LINK_OFF);
    link_text = label(foot, &lv_font_montserrat_20, C_DIM, "Idle");
    connect = lv_button_create(foot);
    lv_obj_set_size(connect, 150, 52);
    lv_obj_set_style_margin_left(connect, 14, 0);
    lv_obj_set_style_bg_color(connect, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_radius(connect, 26, 0);
    lv_obj_set_style_shadow_width(connect, 0, 0);
    lv_obj_center(label(connect, &lv_font_montserrat_20, C_TEXT, "Connect"));
    lv_obj_add_event_cb(connect, on_connect, LV_EVENT_CLICKED, NULL);
    lv_timer_create(tick, 250, NULL);
}

static lv_obj_t *screen(void) { return desk; }

static void state(char *out, size_t size) {
    char who[96];
    snprintf(out, size, "%s", agent_clients(who, sizeof(who)) ? who : "Idle");
}

// ---------------------------------------------------------------- its section in Settings
static lv_obj_t *conn_value, *seen_value[AGENT_KEYS_MAX];
static char key_ids[AGENT_KEYS_MAX][9];
static int n_keys;

static void on_add(lv_event_t *e) { (void)e; settings_show_phone(true); }
static void on_remove(lv_event_t *e) {
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (i >= 0 && i < n_keys) agent_key_remove(key_ids[i]);
    settings_rebuild();
}
static void on_sound(lv_event_t *e) { agent_set_sound((sound_t)lv_dropdown_get_selected(lv_event_get_target(e))); }
static void on_remove_all(lv_event_t *e) { (void)e; agent_keys_remove_all(); settings_rebuild(); }

static void seen_words(int i, char *out, size_t size) {
    int s = agent_key_last_seen_s(key_ids[i]);
    if (s < 0) snprintf(out, size, "Not used since the panel started");
    else if (s < 120) snprintf(out, size, "In use");
    else if (s < 7200) snprintf(out, size, "Used %d minutes ago", s / 60);
    else snprintf(out, size, "Used %d hours ago", s / 3600);
}

static void settings(lv_obj_t *list) {
    conn_value = settings_value(settings_row(list, MDI_LINK, "Connected"), false);
    static agent_key_t keys[AGENT_KEYS_MAX];
    n_keys = agent_keys_list(keys);
    for (int i = 0; i < n_keys; i++) {
        memcpy(key_ids[i], keys[i].id, sizeof(key_ids[i]));
        lv_obj_t *r = settings_row2(list, MDI_ROBOT, keys[i].name, "", &seen_value[i]);
        settings_button(r, "Remove", 0x3a2a2a, on_remove, (void *)(intptr_t)i);
    }
    memset(keys, 0, sizeof(keys));
    settings_link(list, MDI_LINK, n_keys ? "Add an assistant" : "Connect an assistant", on_add);
    lv_obj_t *r = settings_row2(list, MDI_VOLUME, "Notification sound", "When an assistant's message asks for one. None: silent.", NULL);
    lv_obj_t *dd = settings_dropdown(r, 220, on_sound);
    lv_dropdown_set_options(dd, "None\nChime\nBell\nSoft");
    lv_dropdown_set_selected(dd, agent_sound());
    if (n_keys > 1) settings_button(settings_row2(list, MDI_LINK_OFF, "Remove all", "Each one has to connect again.", NULL),
                                    "Remove all", 0x6b2b2b, on_remove_all, NULL);
}

static void settings_refresh(void) {
    char t[96];
    settings_set_text(conn_value, agent_clients(t, sizeof(t)) ? t : "Idle");
    for (int i = 0; i < n_keys; i++) { seen_words(i, t, sizeof(t)); settings_set_text(seen_value[i], t); }
}

const app_t dashboard_app = {APP_DASHBOARD, "Dashboard", "Dashboard", MDI_DASHBOARD, 0x2f6fb3, start, screen, state, settings, settings_refresh};
