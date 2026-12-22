// The Home Assistant app: its dashboard (dash_ui.c) once signed in; before that, the status screen (ui.c) with the
// sign-in QR code and what the voice assistant heard and answered.
#include "esp_attr.h"
#include "app.h"
#include "camera_view.h"
#include "dash.h"
#include "dash_ui.h"
#include "ha_auth.h"
#include "ha_ws.h"
#include "icons.h"
#include "settings.h"
#include "status.h"
#include <stdio.h>
#include <string.h>

static lv_obj_t *screen(void) { lv_obj_t *d = dash_ui_screen(); return d ? d : ui_status_screen(); }

static void state(char *out, size_t size) {
    status_t s;
    status_get(&s);
    const char *t = s.ha == HA_CONNECTED ? "Connected" : s.ha == HA_NOT_SET ? "Not set up" : s.ha == HA_UNREACHABLE ? "Cannot be reached"
                  : s.ha == HA_AUTH_FAILED ? "Sign in again" : s.ha == HA_SIGNING_IN ? "Waiting for sign-in" : NULL;
    if (!t) {
        ha_wait_t w = ha_ws_waiting();
        t = w == HA_WAIT_NETWORK ? "Waiting for the network" : w == HA_WAIT_VPN ? "Waiting for the VPN" : "Connecting";
    }
    snprintf(out, size, "%s", t);
}

// ---------------------------------------------------------------- its section in Settings
static lv_obj_t *sign_value;

// Which of Home Assistant's dashboards the panel shows (the list is the one read with the dashboard).
static EXT_RAM_BSS_ATTR dash_board_t boards[DASH_MAX_BOARDS];
static int n_boards;
static void on_board(lv_event_t *e) {
    int i = lv_dropdown_get_selected(lv_event_get_target(e));
    if (i >= 0 && i < n_boards) dash_choose(boards[i].url_path);
}
static void board_choice(lv_obj_t *r) {
    char chosen[48], opts[DASH_MAX_BOARDS * 50] = "";
    dash_chosen(chosen, sizeof(chosen));
    n_boards = dash_boards(boards, DASH_MAX_BOARDS);
    int sel = -1;
    for (int i = 0; i < n_boards; i++) {
        if (!strcmp(boards[i].url_path, chosen)) sel = i;
        // A title has no line breaks in the list (the dropdown separates options with them).
        size_t at = strlen(opts);
        snprintf(opts + at, sizeof(opts) - at, "%s%s", i ? "\n" : "", boards[i].title);
        for (char *p = opts + at + (i ? 1 : 0); *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
    }
    if (sel < 0 && chosen[0] && n_boards < DASH_MAX_BOARDS) {   // chosen, but not (yet) in Home Assistant's list
        snprintf(boards[n_boards].url_path, sizeof(boards[n_boards].url_path), "%s", chosen);
        snprintf(boards[n_boards].title, sizeof(boards[n_boards].title), "%s", chosen);
        size_t at = strlen(opts);
        snprintf(opts + at, sizeof(opts) - at, "%s%s", n_boards ? "\n" : "", chosen);
        sel = n_boards++;
    }
    if (!n_boards) { settings_set_text(settings_value(r, false), "Once it is connected"); return; }
    lv_obj_t *dd = settings_dropdown(r, 360, on_board);
    lv_dropdown_set_options(dd, opts);
    lv_dropdown_set_selected(dd, sel < 0 ? 0 : sel);
}

static const int KEEP_ON[] = {0, 10, 30, 60, 120};
static void on_keep_on(lv_event_t *e) { camera_set_keep_on(KEEP_ON[lv_dropdown_get_selected(lv_event_get_target(e))]); }

static void on_sign_in(lv_event_t *e) { (void)e; settings_show_phone(false); }
static void on_sign_out(lv_event_t *e) {
    (void)e;
    ha_auth_sign_out();
    ha_ws_reconnect();
    printf("HA signed out on the panel\n");
    settings_rebuild();
}

static void settings(lv_obj_t *list) {
    status_t s;
    status_get(&s);
    sign_value = settings_value(settings_link(list, MDI_HOME_ASSISTANT, "Sign-in", on_sign_in), true);
    board_choice(settings_row(list, MDI_DASHBOARD, "Shows"));
    lv_obj_t *dd = settings_dropdown(settings_row2(list, MDI_EYE, "Keep the screen on during live video",
                                                   "Until nobody has touched it for this long.", NULL), 220, on_keep_on);
    lv_dropdown_set_options_static(dd, "Off\n10 minutes\n30 minutes\n1 hour\n2 hours");
    int sel = 0;
    for (int i = 0; i < 5; i++) if (KEEP_ON[i] <= camera_keep_on()) sel = i;
    lv_dropdown_set_selected(dd, sel);
    if (s.ha != HA_NOT_SET)
        settings_button(settings_row2(list, MDI_LINK_OFF, "Sign out", "Forgets this Home Assistant and its token.", NULL),
                        "Sign out", 0x6b2b2b, on_sign_out, NULL);
}

static void settings_refresh(void) {
    char t[48];
    state(t, sizeof(t));
    settings_set_text(sign_value, t);
}

const app_t ha_app = {APP_HA, "Home Assistant", "Home Assistant", MDI_HOME_ASSISTANT, 0x1798c9, NULL, screen, state, settings, settings_refresh, NULL};
