// The Dashboard app: the mascot, a large clock, and the assistants connected to the panel through MCP (docs/AGENT.md).
#include "app.h"
#include "agent.h"
#include "agent_look.h"
#include "agent_keys.h"
#include "board.h"
#include "clock.h"
#include "icons.h"
#include "mascot_view.h"
#include "settings.h"
#include "status.h"
#include "statusbar.h"
#include <stdio.h>
#include <string.h>

#define C_TEXT 0xeef2f6
#define C_DIM 0x8b97a4
#define C_ACCENT 0x41bdf5
#define C_CARD 0x1b222b

static lv_obj_t *desk, *desk_time, *desk_date, *link_icon, *link_text, *connect, *show_button, *show_text;

static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *text) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, text);
    return l;
}
static void set_text(lv_obj_t *l, const char *t) { if (strcmp(lv_label_get_text(l), t)) lv_label_set_text(l, t); }

// Between the status bar and the line about what is connected: the mascot and its floor on the left, the time on the right.
// The mascot's picture goes on up behind the status bar: what it wears needs the room.
#define C_BG 0x10151b
#define STAGE_W 624
#define STAGE_H 440
#define STAGE_Y (STATUSBAR_H + 8)
LV_FONT_DECLARE(clock_mid);       // Inter SemiBold 120 px, digits and colon (tools/make_fonts.sh)
static lv_obj_t *mascot;

static void on_show(lv_event_t *e) { (void)e; agent_look_open(); }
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
    status_t s;
    status_get(&s);
    mascot_view_want(mascot, s.voice == VOICE_RECORDING ? MASCOT_LISTEN : s.voice == VOICE_THINKING ? MASCOT_ATTEND
                             : n ? MASCOT_AWAKE : MASCOT_ASLEEP);
    bool once;
    unsigned round;
    int face = agent_face(&once, &round);
    mascot_view_face(mascot, face, once, round);
    set_text(link_icon, n ? MDI_LINK : MDI_LINK_OFF);
    lv_obj_set_style_text_color(link_icon, lv_color_hex(n ? C_ACCENT : C_DIM), 0);
    set_text(link_text, n ? who : "Idle");
    lv_obj_set_style_text_color(link_text, lv_color_hex(n ? C_TEXT : C_DIM), 0);
    lv_obj_set_hidden(connect, n > 0);
    look_aside_t aside = agent_look_aside();   // a watch or a picture that was put aside: the way back to it
    lv_obj_set_hidden(show_button, aside == LOOK_IDLE_NOW && !(n && agent_look_allowed()));
    set_text(show_text, aside == LOOK_WATCH_ASIDE ? "Go on with the camera" : aside == LOOK_PICTURE_ASIDE ? "Your picture waits" : "Show the assistant something");
}

static lv_obj_t *foot_button(lv_obj_t *foot, int w, const char *t, lv_event_cb_t cb, lv_obj_t **words) {
    lv_obj_t *b = lv_button_create(foot);
    lv_obj_set_size(b, w, 52);
    lv_obj_set_style_margin_left(b, 14, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_radius(b, 26, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_t *l = label(b, &lv_font_montserrat_20, C_TEXT, t);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    if (words) *words = l;
    return b;
}

static void start(void) {
    desk = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(desk, lv_color_hex(C_BG), 0);
    lv_obj_set_scrollable(desk, false);
    lv_obj_t *b = lv_obj_create(desk);
    lv_obj_remove_style_all(b);
    lv_obj_set_size(b, BOARD_SCREEN_W, STATUSBAR_H);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    statusbar_home(b);
    statusbar_add(b, STATUSBAR_FULL);
    mascot = mascot_view(desk, STAGE_W, STAGE_Y + STAGE_H, 1.95f, true, C_BG);
    if (mascot) lv_obj_move_background(mascot);
    lv_obj_t *side = lv_obj_create(desk);
    lv_obj_remove_style_all(side);
    lv_obj_set_size(side, BOARD_SCREEN_W - STAGE_W, STAGE_H);
    lv_obj_set_pos(side, STAGE_W, STAGE_Y);
    lv_obj_remove_flag(side, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    desk_time = label(side, &clock_mid, C_TEXT, "");
    lv_obj_align(desk_time, LV_ALIGN_CENTER, 0, -26);
    desk_date = label(side, &lv_font_montserrat_28, C_DIM, "");
    lv_obj_set_width(desk_date, BOARD_SCREEN_W - STAGE_W - 24);   // a longer date goes on to a second line
    lv_obj_set_style_text_align(desk_date, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(desk_date, LV_LABEL_LONG_WRAP);
    lv_obj_align(desk_date, LV_ALIGN_CENTER, 0, 66);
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
    lv_obj_set_style_max_width(link_text, 560, 0);
    lv_label_set_long_mode(link_text, LV_LABEL_LONG_DOT);
    lv_obj_set_height(link_text, 24);
    connect = foot_button(foot, 150, "Connect", on_connect, NULL);
    show_button = foot_button(foot, 340, "", on_show, &show_text);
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
static void on_wear(lv_event_t *e) {
    int i = (int)lv_dropdown_get_selected(lv_event_get_target(e));
    mascot_wear_set(i == 0 ? "auto" : i == 1 ? "off" : mascot_wear_name(i - 2));
}
static void on_camera(lv_event_t *e) {
    lv_obj_t *s = lv_event_get_target_obj(e);
    bool on = lv_obj_has_state(s, LV_STATE_CHECKED);
    if (on && ui_touch_is_remote()) { lv_obj_remove_state(s, LV_STATE_CHECKED); return; }   // only a finger turns it on
    agent_look_set_allowed(on);
}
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
    lv_obj_t *r = settings_row2(list, MDI_VOLUME, "Notification sound", "For messages that ask for one.", NULL);
    lv_obj_t *dd = settings_dropdown(r, 220, on_sound);
    lv_dropdown_set_options(dd, "None\nChime\nBell\nSoft");
    lv_dropdown_set_selected(dd, agent_sound());
    if (mascot_wear_count()) {
        char t[200] = "Automatic\nOff";
        int now = !strcmp(mascot_wear_get(), "off");
        r = settings_row2(list, MDI_ROBOT, "The mascot wears", "Automatic: a hat on some holidays.", NULL);
        dd = settings_dropdown(r, 220, on_wear);
        for (int i = 0; i < mascot_wear_count(); i++) {
            size_t at = strlen(t);
            snprintf(t + at, sizeof(t) - at, "\n%s", mascot_wear_name(i));   // "santa_hat": Santa hat
            for (char *c = t + at; *c; c++) if (*c == '_') *c = ' ';
            if (t[at + 1] >= 'a' && t[at + 1] <= 'z') t[at + 1] -= 'a' - 'A';
            if (!strcmp(mascot_wear_get(), mascot_wear_name(i))) now = i + 2;
        }
        lv_dropdown_set_options(dd, t);
        lv_dropdown_set_selected(dd, now);
    }
    r = settings_row2(list, MDI_EYE, "Camera for assistants", "Each time, the panel asks first. Off: never.", NULL);
    lv_obj_t *s = lv_switch_create(r);
    lv_obj_set_size(s, 84, 44);
    lv_obj_align(s, LV_ALIGN_RIGHT_MID, -8, 0);
    if (agent_look_allowed()) lv_obj_add_state(s, LV_STATE_CHECKED);
    lv_obj_add_event_cb(s, on_camera, LV_EVENT_VALUE_CHANGED, NULL);
    if (n_keys > 1) settings_button(settings_row2(list, MDI_LINK_OFF, "Remove all", "Each one has to connect again.", NULL),
                                    "Remove all", 0x6b2b2b, on_remove_all, NULL);
}

static void settings_refresh(void) {
    char t[96];
    settings_set_text(conn_value, agent_clients(t, sizeof(t)) ? t : "Idle");
    for (int i = 0; i < n_keys; i++) { seen_words(i, t, sizeof(t)); settings_set_text(seen_value[i], t); }
}

const app_t dashboard_app = {APP_DASHBOARD, "Dashboard", "Dashboard", MDI_DASHBOARD, 0x2f6fb3, start, screen, state, settings, settings_refresh, NULL};
