// Home Assistant dashboards: the data side. Over the websocket the panel already has, it reads the chosen dashboard
// (lovelace/config; Home Assistant's default unless one is chosen in Settings or on the setup page), lists the others
// (lovelace/dashboards/list), keeps the states of the entities it shows (subscribe_entities), renders markdown templates
// (render_template), weather forecasts (weather/subscribe_forecast), fetches camera pictures (/api/camera_proxy) and carries out taps (call_service).
// The screen (dash_ui.c) reads all of it under dash_lock(); handlers never touch LVGL.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
#include "dash_model.h"

#define DASH_MAX_CAMERAS 12
#define DASH_MAX_MARKDOWN 16
#define DASH_MAX_WEATHER 2      // weather cards with a forecast (by entity)
#define DASH_FORECAST_N 5       // days (or hours) shown
#define DASH_MAX_BOARDS 12      // dashboards listed for choosing

typedef struct {
    char entity[72];
    bool hourly;
    dash_forecast_t f[DASH_FORECAST_N];
    int n;
} dash_weather_t;

typedef struct {
    char url_path[48];      // "" is Home Assistant's default dashboard
    char title[48];
} dash_board_t;

typedef struct {
    char entity[72];
    int w, h;               // the size the screen shows it at (the picture is cropped and scaled to exactly this)
    bool wanted;            // on the current view
    uint16_t *ready;        // a new picture (RGB565, w x h) for the screen to take; NULL when none
    int64_t fetched_us;     // when it was last fetched (0 never)
    bool failed;            // the last fetch failed
} dash_camera_t;

typedef struct {
    cJSON *pending;         // a new configuration for the screen to take (it then owns and frees it)
    uint32_t config_gen;
    dash_store_t store;
    char *markdown[DASH_MAX_MARKDOWN];   // rendered templates, by the order of markdown cards in the configuration
    uint32_t markdown_gen;
    dash_camera_t cameras[DASH_MAX_CAMERAS];
    int n_cameras;
    uint32_t camera_gen;
    dash_weather_t weather[DASH_MAX_WEATHER];
    int n_weather;
    uint32_t weather_gen;
    char board[48];         // the dashboard shown now ("" = the default)
    char start_view[48];    // the view the screen starts the next configuration on ("" = the first)
    char pending_board[48]; // the dashboard the pending configuration is
    dash_board_t boards[DASH_MAX_BOARDS];   // the dashboards Home Assistant has, the default first
    int n_boards;
    char problem[96];       // why there is no dashboard (shown on the status screen), "" when fine
} dash_shared_t;

void dash_start(void);
int64_t dash_config_answered_us(void);   // when Home Assistant first answered for the dashboard, 0 if not yet
dash_shared_t *dash_lock(void);
void dash_unlock(void);

// From the screen: run a service on an entity (brightness_pct >= 0 adds it, for lights), or a card's own action
// ({"perform_action": "domain.service", "target": ..., "data": ...}: the screen passes a copy, which is freed here).
void dash_call(const char *domain, const char *service, const char *entity_id, int brightness_pct);
void dash_perform(cJSON *action);
// The cameras the screen shows now: the screen sets wanted/size under the lock (dash_camera_slot), then wakes us.
int dash_camera_slot(dash_shared_t *d, const char *entity, int w, int h);
void dash_cameras_changed(void);
// Which dashboard: chosen (kept, shown from now and after a restart; "" is the default) or navigated to from a card
// (shown now, not kept). Both load it again; navigating returns false for a path that is not one of the dashboards.
void dash_choose(const char *url_path);
bool dash_navigate(const char *url_path, const char *view);
void dash_chosen(char *out, size_t size);
int dash_boards(dash_board_t *out, int max);   // a copy of the list (the default first); 0 until it has been read
// A thermostat's target (climate.set_temperature).
void dash_set_temperature(const char *entity_id, float value);
