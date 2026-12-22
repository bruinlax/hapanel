// Connects the MQTT link (mqtt_link.c) to this firmware: what each Home Assistant command does on this panel, and
// what the panel reports back. main.c calls panel_mqtt_start() once, after the store, the network and the screen.
//
// The dashboard is the dashboard module's business, so the view functions below are WEAK defaults (no views): the
// dashboard module provides the real ones with the same names. The camera stays out until the firmware has a
// capture function; it would be a snapshot hook plus the on-screen indicator, both required by mqtt_link.
#include "panel_mqtt.h"
#include <stdio.h>
#include <string.h>
#include "assist.h"
#include "audio.h"
#include "clock.h"
#include "esp_log.h"
#include "mqtt_link.h"
#include "player.h"

static const char *TAG = "panel_mqtt";

// ---------------------------------------------------------------- weak defaults for the dashboard module
__attribute__((weak)) int panel_view_titles(char titles[][HA_MQTT_VIEW_MAX], int max) { (void)titles; (void)max; return 0; }
__attribute__((weak)) bool panel_view_show(const char *title) { (void)title; return false; }
__attribute__((weak)) void panel_view_current(char *title, size_t size) { if (size) title[0] = 0; }

// ---------------------------------------------------------------- the hooks
static bool apply(const panel_cmd_t *cmd, void *ctx)
{
    (void)ctx;
    switch (cmd->kind) {
    case PANEL_CMD_VIEW:
        return panel_view_show(cmd->text);
    case PANEL_CMD_SCREEN:
        screen_set_on(cmd->value);
        return true;
    case PANEL_CMD_BRIGHTNESS:
        screen_set_brightness(cmd->value);
        return true;
    case PANEL_CMD_WAKE:
        screen_wake();
        return true;
    case PANEL_CMD_VOLUME:
        audio_set_volume(cmd->value);
        return true;
    case PANEL_CMD_SAY:
        return assist_say(cmd->text);
    case PANEL_CMD_PLAY:
        return player_queue_url(cmd->text);
    case PANEL_CMD_STOP:
        player_stop();
        return true;
    default:
        ESP_LOGW(TAG, "%s is not handled here", panel_cmd_name(cmd->kind));
        return false;
    }
}

static void state(panel_state_t *st, void *ctx)
{
    (void)ctx;
    static char view[HA_MQTT_VIEW_MAX];
    panel_view_current(view, sizeof(view));
    st->view = view;
    st->screen_on = screen_on();
    st->brightness = screen_brightness();
    st->volume = audio_volume();
}

static int views(char titles[][HA_MQTT_VIEW_MAX], int max, void *ctx)
{
    (void)ctx;
    return panel_view_titles(titles, max);
}

void panel_mqtt_start(void)
{
    static const mqtt_link_hooks_t hooks = {.apply = apply, .state = state, .views = views};
    mqtt_link_start(&hooks);
}
