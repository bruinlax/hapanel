// Home Assistant dashboards, the parts with no hardware: reading a Lovelace configuration, laying out its views,
// keeping entity states from subscribe_entities, turning states into text and icons, and simple markdown.
// Everything here is plain C over cJSON, so it has host tests (test/host).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "cJSON.h"

// ---------------------------------------------------------------- entities
typedef struct {
    char id[72];
    char state[40];
    char name[64];          // friendly_name
    char unit[16];          // unit_of_measurement
    char icon[48];          // the icon attribute ("mdi:..."), if any
    char device_class[24];
    int brightness;         // 0..255 while a dimmable light is on, else -1
    bool dimmable;          // supported_color_modes has something other than onoff
    // Thermostats and weather (NAN when the entity does not have the attribute):
    float cur_temp;         // current_temperature (a thermostat)
    float temp;             // temperature: a thermostat's target, a weather entity's current temperature
    float temp_lo, temp_hi; // target_temp_low / target_temp_high (a thermostat with two set points)
    float temp_step, temp_min, temp_max;   // target_temp_step, min_temp, max_temp
    float humidity, wind;   // humidity, wind_speed (weather)
    char temp_unit[8];      // temperature_unit ("\u00b0C"), "" when not given
    char wind_unit[8];      // wind_speed_unit
    char action[16];        // hvac_action ("heating"), "" when not given
    uint32_t changed;       // the store's version when this entity last changed
} dash_entity_t;

typedef struct {
    dash_entity_t *items;
    int count, cap;
    uint32_t version;       // bumped on every change
} dash_store_t;

void dash_store_init(dash_store_t *s, dash_entity_t *buf, int cap);
dash_entity_t *dash_store_find(dash_store_t *s, const char *id);
// One subscribe_entities event: {"a": {id: {"s", "a", ...}}, "c": {id: {"+": {...}, "-": {"a": [...]}}}, "r": [id]}.
// Returns how many entities changed.
int dash_store_apply(dash_store_t *s, const cJSON *event);

// What the panel shows as an entity's state: "On", "21.5 °C", "Open", "Unavailable", ...
void dash_state_text(const dash_entity_t *e, char *out, size_t size);
// Is the entity "on" for colouring (on, open, home, playing, unlocked, ...)?
bool dash_state_active(const dash_entity_t *e);
bool dash_unavailable(const dash_entity_t *e);
// What a tap on the entity does: a service (domain/service) for toggles and buttons. False: nothing to do (sensors).
bool dash_tap_service(const char *entity_id, const char *state, char *domain, size_t dsize, char *service, size_t ssize);
// The control a row shows on its right: a switch, a button ("Run", "Press"), or the state text.
typedef enum { CTRL_TEXT, CTRL_SWITCH, CTRL_BUTTON } dash_control_t;
dash_control_t dash_control(const char *entity_id, const char **button_label);
// The icon to show, as an MDI name without "mdi:": the row's or card's own icon, else the entity's icon attribute,
// else Home Assistant's default for the domain, device class and state.
const char *dash_icon(const dash_entity_t *e, const char *entity_id, const char *override);
// The glyph for an MDI name in the dashboard icon font (fonts/mdi_28.c), as UTF-8 in out[5]. False if the font does
// not have it (the caller falls back to the domain's default icon).
bool dash_icon_glyph(const char *name, char out[5]);

// ---------------------------------------------------------------- thermostats and weather
// A thermostat's next target for a tap on - (dir -1) or + (dir +1), from the target shown now: by the entity's
// target_temp_step (else 1 for a unit in \u00b0F, 0.5 otherwise), kept between min_temp and max_temp. False when the
// entity has no single target to change (off, or two set points).
bool dash_climate_next(const dash_entity_t *e, float shown, int dir, float *out);
// A temperature as the panel shows it: "20.5 \u00b0C", "21 \u00b0C" (one decimal, none for whole numbers); "" for NAN.
void dash_temp_text(float v, const char *unit, char *out, size_t size);
// Words for a thermostat's state: its hvac_action when it has one ("Heating"), else its mode ("Heat cool"), "Off".
void dash_climate_words(const dash_entity_t *e, char *out, size_t size);
// A weather condition ("partlycloudy") in words ("Partly cloudy") and as an MDI icon name.
const char *dash_weather_words(const char *condition);
const char *dash_weather_icon(const char *condition);
// One day (or hour) of a forecast, from weather/subscribe_forecast.
typedef struct {
    int64_t when;           // seconds since 1970 (UTC)
    char condition[20];
    float hi, lo;           // temperature, templow (NAN when not given)
} dash_forecast_t;
// A weather/subscribe_forecast event ({"type": "daily", "forecast": [{"datetime", "condition", "temperature",
// "templow"}, ...]}) into out; returns how many (at most max).
int dash_forecast_parse(const cJSON *event, dash_forecast_t *out, int max);
// An ISO 8601 time ("2026-12-21T08:00:00+00:00", "...Z", fractions allowed) as seconds since 1970; false if not one.
bool dash_iso_time(const char *s, int64_t *out);

// ---------------------------------------------------------------- navigation
// A navigation_path: "/<dashboard>/<view>" names a dashboard ("lovelace" is the default one, given as "") and a
// view in it (path or index; "" = the first); a path without a leading slash is a view of the dashboard shown.
// Anything after ? or # is ignored. False for an empty path.
typedef struct {
    bool has_dashboard;
    char dashboard[48];
    char view[48];
} dash_nav_t;
bool dash_nav_parse(const char *path, dash_nav_t *out);

// ---------------------------------------------------------------- configuration
typedef enum {
    CARD_UNKNOWN, CARD_HEADING, CARD_ENTITIES, CARD_GRID, CARD_PICTURE_GLANCE, CARD_MARKDOWN, CARD_VSTACK,
    CARD_HSTACK, CARD_TILE, CARD_BUTTON, CARD_GLANCE, CARD_LIGHT, CARD_SENSOR, CARD_GAUGE, CARD_THERMOSTAT,
    CARD_WEATHER, CARD_ENTITY, CARD_PICTURE_ENTITY, CARD_PICTURE, CARD_DIVIDER
} dash_card_kind_t;
dash_card_kind_t dash_card_kind(const cJSON *card);
const char *dash_card_type(const cJSON *card);   // the raw "type" ("custom:..." included), or "?"

typedef enum { VIEW_MASONRY, VIEW_SECTIONS, VIEW_PANEL, VIEW_SIDEBAR } dash_view_kind_t;
int dash_view_count(const cJSON *config);
const cJSON *dash_view(const cJSON *config, int i);
dash_view_kind_t dash_view_kind(const cJSON *view);
void dash_view_title(const cJSON *view, int i, char *out, size_t size);   // title, else path, else "View N"
int dash_view_find(const cJSON *config, const char *path);                // by path or index ("/x/path"); -1 if none
// The cards of a view in display order: masonry and panel views list "cards"; a sections view lists "sections",
// each with its own "cards". For a sections view, n_sections > 0 and *cards is NULL.
const cJSON *dash_view_cards(const cJSON *view);
const cJSON *dash_view_sections(const cJSON *view);

// How many columns a view gets at a width: sections views use sections of at least 320 px (up to max_columns,
// default 4); masonry views columns of at least 300 px (up to 4); panel views one.
int dash_columns(dash_view_kind_t kind, int max_columns, int width);
// A rough height for a card at a width, for masonry placement (the real height comes from LVGL).
int dash_card_height(const cJSON *card, int width);
// Masonry: each card goes to the column that is shortest so far, in order. col_out[i] gets card i's column.
void dash_masonry(const int *heights, int n, int cols, int *col_out);
// A card's share of a section's width in a sections view (Home Assistant's 12-column grid): 12 = full width.
int dash_section_span(const cJSON *card);
int dash_grid_columns(const cJSON *card);   // a grid card's columns (default 3)
bool dash_grid_square(const cJSON *card);   // a grid card's square cells (default true)

// The rows of an entities card (strings or objects).
typedef enum { ROW_ENTITY, ROW_DIVIDER, ROW_SECTION, ROW_UNKNOWN } dash_row_kind_t;
typedef struct {
    dash_row_kind_t kind;
    const char *entity;    // ROW_ENTITY
    const char *name;      // an override, or NULL
    const char *icon;      // an override ("mdi:..."), or NULL
    const char *label;     // ROW_SECTION
    const char *type;      // ROW_UNKNOWN: its type
} dash_row_t;
bool dash_row(const cJSON *row, dash_row_t *out);

// Every entity a configuration refers to (rows, cards, camera images, headings' entities), once each, in order.
// Calls fn for each; returns the count.
int dash_entities(const cJSON *config, void (*fn)(const char *entity_id, void *ctx), void *ctx);

// Every card of a configuration, depth first in display order (views, sections, cards, then the cards inside grids
// and stacks). Both sides number markdown cards this way. Returns how many cards there were.
int dash_each_card(const cJSON *config, void (*fn)(const cJSON *card, void *ctx), void *ctx);

// ---------------------------------------------------------------- markdown
// Markdown reduced to what a panel shows: headings, bullets, bold, plain text; HTML tags dropped, <br> kept as a
// line break. fn is called for each piece of text with its line style; a new line starts with first = true.
typedef enum { MD_TEXT, MD_H1, MD_H2, MD_H3, MD_BULLET } dash_md_style_t;
typedef void (*dash_md_fn)(dash_md_style_t style, bool first, bool bold, const char *text, size_t len, void *ctx);
void dash_markdown(const char *md, dash_md_fn fn, void *ctx);
bool dash_has_template(const char *md);   // {{ or {% : render it with Home Assistant first
