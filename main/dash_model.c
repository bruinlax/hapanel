#include "dash_model.h"
#include "mdi_names.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

static void copy(char *dst, size_t size, const char *src) { snprintf(dst, size, "%s", src ? src : ""); }
static const char *str(const cJSON *o, const char *key) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}
static void domain_of(const char *id, char *out, size_t size) {
    const char *dot = id ? strchr(id, '.') : NULL;
    size_t n = dot ? (size_t)(dot - id) : 0;
    if (n >= size) n = size - 1;
    memcpy(out, id, n);
    out[n] = 0;
}

// ---------------------------------------------------------------- entities
void dash_store_init(dash_store_t *s, dash_entity_t *buf, int cap) {
    s->items = buf; s->cap = cap; s->count = 0; s->version = 0;
}

dash_entity_t *dash_store_find(dash_store_t *s, const char *id) {
    for (int i = 0; i < s->count; i++)
        if (!strcmp(s->items[i].id, id)) return &s->items[i];
    return NULL;
}

static dash_entity_t *find_or_add(dash_store_t *s, const char *id) {
    dash_entity_t *e = dash_store_find(s, id);
    if (e || s->count >= s->cap || strlen(id) >= sizeof(e->id)) return e;
    e = &s->items[s->count++];
    memset(e, 0, sizeof(*e));
    copy(e->id, sizeof(e->id), id);
    e->brightness = -1;
    e->cur_temp = e->temp = e->temp_lo = e->temp_hi = e->temp_step = e->temp_min = e->temp_max = NAN;
    e->humidity = e->wind = NAN;
    return e;
}

// The number attributes a thermostat or weather card shows.
typedef struct { const char *name; size_t offset; } num_attr_t;
static const num_attr_t NUMS[] = {
    {"current_temperature", offsetof(dash_entity_t, cur_temp)}, {"temperature", offsetof(dash_entity_t, temp)},
    {"target_temp_low", offsetof(dash_entity_t, temp_lo)}, {"target_temp_high", offsetof(dash_entity_t, temp_hi)},
    {"target_temp_step", offsetof(dash_entity_t, temp_step)}, {"min_temp", offsetof(dash_entity_t, temp_min)},
    {"max_temp", offsetof(dash_entity_t, temp_max)}, {"humidity", offsetof(dash_entity_t, humidity)},
    {"wind_speed", offsetof(dash_entity_t, wind)},
};
static float *num_field(dash_entity_t *e, size_t i) { return (float *)((char *)e + NUMS[i].offset); }

static void set_attributes(dash_entity_t *e, const cJSON *a) {
    const cJSON *v;
    for (size_t i = 0; i < sizeof(NUMS) / sizeof(NUMS[0]); i++)
        if ((v = cJSON_GetObjectItemCaseSensitive(a, NUMS[i].name))) *num_field(e, i) = cJSON_IsNumber(v) ? (float)v->valuedouble : NAN;
    if ((v = cJSON_GetObjectItemCaseSensitive(a, "temperature_unit")) && cJSON_IsString(v)) copy(e->temp_unit, sizeof(e->temp_unit), v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(a, "wind_speed_unit")) && cJSON_IsString(v)) copy(e->wind_unit, sizeof(e->wind_unit), v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(a, "hvac_action"))) copy(e->action, sizeof(e->action), cJSON_IsString(v) ? v->valuestring : "");
    if ((v = cJSON_GetObjectItemCaseSensitive(a, "friendly_name")) && cJSON_IsString(v)) copy(e->name, sizeof(e->name), v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(a, "unit_of_measurement")) && cJSON_IsString(v)) copy(e->unit, sizeof(e->unit), v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(a, "icon")) && cJSON_IsString(v)) copy(e->icon, sizeof(e->icon), v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(a, "device_class")) && cJSON_IsString(v)) copy(e->device_class, sizeof(e->device_class), v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(a, "brightness"))) e->brightness = cJSON_IsNumber(v) ? (int)v->valuedouble : -1;
    if ((v = cJSON_GetObjectItemCaseSensitive(a, "supported_color_modes")) && cJSON_IsArray(v)) {
        e->dimmable = false;
        const cJSON *m;
        cJSON_ArrayForEach(m, v) if (cJSON_IsString(m) && strcmp(m->valuestring, "onoff")) e->dimmable = true;
    }
}

static void remove_attributes(dash_entity_t *e, const cJSON *names) {
    const cJSON *n;
    cJSON_ArrayForEach(n, names) {
        if (!cJSON_IsString(n)) continue;
        const char *k = n->valuestring;
        if (!strcmp(k, "friendly_name")) e->name[0] = 0;
        else if (!strcmp(k, "unit_of_measurement")) e->unit[0] = 0;
        else if (!strcmp(k, "icon")) e->icon[0] = 0;
        else if (!strcmp(k, "device_class")) e->device_class[0] = 0;
        else if (!strcmp(k, "brightness")) e->brightness = -1;
        else if (!strcmp(k, "temperature_unit")) e->temp_unit[0] = 0;
        else if (!strcmp(k, "wind_speed_unit")) e->wind_unit[0] = 0;
        else if (!strcmp(k, "hvac_action")) e->action[0] = 0;
        else for (size_t i = 0; i < sizeof(NUMS) / sizeof(NUMS[0]); i++) if (!strcmp(k, NUMS[i].name)) *num_field(e, i) = NAN;
    }
}

static void set_state(dash_entity_t *e, const cJSON *s) {
    if (cJSON_IsString(s)) copy(e->state, sizeof(e->state), s->valuestring);
}

int dash_store_apply(dash_store_t *s, const cJSON *event) {
    int changed = 0;
    s->version++;
    const cJSON *item;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(event, "a")) {   // added: the full state
        dash_entity_t *e = find_or_add(s, item->string);
        if (!e) continue;
        set_state(e, cJSON_GetObjectItemCaseSensitive(item, "s"));
        set_attributes(e, cJSON_GetObjectItemCaseSensitive(item, "a"));
        e->changed = s->version; changed++;
    }
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(event, "c")) {   // changed: a difference
        dash_entity_t *e = dash_store_find(s, item->string);
        if (!e) continue;
        const cJSON *plus = cJSON_GetObjectItemCaseSensitive(item, "+"), *minus = cJSON_GetObjectItemCaseSensitive(item, "-");
        set_state(e, cJSON_GetObjectItemCaseSensitive(plus, "s"));
        set_attributes(e, cJSON_GetObjectItemCaseSensitive(plus, "a"));
        remove_attributes(e, cJSON_GetObjectItemCaseSensitive(minus, "a"));
        e->changed = s->version; changed++;
    }
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(event, "r")) {   // removed: shown as unavailable
        dash_entity_t *e = cJSON_IsString(item) ? dash_store_find(s, item->valuestring) : NULL;
        if (!e) continue;
        copy(e->state, sizeof(e->state), "unavailable");
        e->changed = s->version; changed++;
    }
    if (!changed) s->version--;
    return changed;
}

bool dash_unavailable(const dash_entity_t *e) {
    return !e || !e->state[0] || !strcmp(e->state, "unavailable") || !strcmp(e->state, "unknown");
}

bool dash_state_active(const dash_entity_t *e) {
    if (dash_unavailable(e)) return false;
    static const char *const on[] = {"on", "open", "opening", "closing", "home", "playing", "unlocked", "heat", "cool",
                                     "heat_cool", "auto", "dry", "fan_only", "active", "cleaning", "triggered", "armed_home",
                                     "armed_away", "armed_night", "detected", "problem"};
    for (size_t i = 0; i < sizeof(on) / sizeof(on[0]); i++) if (!strcmp(e->state, on[i])) return true;
    return false;
}

static bool is_number(const char *s) {
    if (!*s) return false;
    char *end;
    strtod(s, &end);
    return *end == 0;
}

// Binary sensors say what they mean: a door is Open or Closed, motion is Detected or Clear.
static const char *binary_words(const char *device_class, bool on) {
    static const struct { const char *dc, *on, *off; } w[] = {
        {"door", "Open", "Closed"}, {"window", "Open", "Closed"}, {"garage_door", "Open", "Closed"},
        {"opening", "Open", "Closed"}, {"motion", "Detected", "Clear"}, {"occupancy", "Detected", "Clear"},
        {"presence", "Home", "Away"}, {"moisture", "Wet", "Dry"}, {"smoke", "Detected", "Clear"},
        {"gas", "Detected", "Clear"}, {"connectivity", "Connected", "Disconnected"}, {"plug", "Plugged in", "Unplugged"},
        {"lock", "Unlocked", "Locked"}, {"battery", "Low", "Normal"}, {"problem", "Problem", "OK"},
        {"safety", "Unsafe", "Safe"}, {"tamper", "Tampering", "Clear"}, {"vibration", "Detected", "Clear"},
        {"sound", "Detected", "Clear"}, {"running", "Running", "Not running"}, {"update", "Update available", "Up to date"},
    };
    for (size_t i = 0; device_class && i < sizeof(w) / sizeof(w[0]); i++)
        if (!strcmp(device_class, w[i].dc)) return on ? w[i].on : w[i].off;
    return on ? "On" : "Off";
}

void dash_state_text(const dash_entity_t *e, char *out, size_t size) {
    if (!e) { copy(out, size, "Not found"); return; }     // no such entity in Home Assistant
    if (!e->state[0]) { copy(out, size, "Unknown"); return; }
    if (!strcmp(e->state, "unavailable")) { copy(out, size, "Unavailable"); return; }
    if (!strcmp(e->state, "unknown")) { copy(out, size, "Unknown"); return; }
    char domain[32];
    domain_of(e->id, domain, sizeof(domain));
    if (!strcmp(domain, "binary_sensor")) { copy(out, size, binary_words(e->device_class, !strcmp(e->state, "on"))); return; }
    if (!strcmp(domain, "device_tracker") || !strcmp(domain, "person")) {
        copy(out, size, !strcmp(e->state, "home") ? "Home" : !strcmp(e->state, "not_home") ? "Away" : e->state);
        if (strcmp(e->state, "home") && strcmp(e->state, "not_home") && out[0]) out[0] = (char)toupper((unsigned char)out[0]);
        return;
    }
    if (is_number(e->state)) {
        // Numbers as Home Assistant shows them: up to two decimals, the unit after a space ("%" without one).
        double v = strtod(e->state, NULL);
        char num[24];
        const char *dot = strchr(e->state, '.');
        int decimals = dot ? (int)strlen(dot + 1) : 0;
        if (decimals > 2) decimals = 2;
        snprintf(num, sizeof(num), "%.*f", decimals, v);
        if (e->unit[0]) snprintf(out, size, "%s%s%s", num, !strcmp(e->unit, "%") ? "" : " ", e->unit);
        else copy(out, size, num);
        return;
    }
    // Words: on/off and other states with a capital and spaces ("not_home" -> "Not home", "heat_cool" -> "Heat cool").
    // A timestamp (input_datetime, sensors) stays as it is.
    copy(out, size, e->state);
    if (isdigit((unsigned char)out[0])) return;
    for (char *p = out; *p; p++) if (*p == '_') *p = ' ';
    out[0] = (char)toupper((unsigned char)out[0]);
    if (e->unit[0] && strlen(out) + strlen(e->unit) + 2 < size) { strcat(out, " "); strcat(out, e->unit); }
}

bool dash_tap_service(const char *entity_id, const char *state, char *domain, size_t dsize, char *service, size_t ssize) {
    char d[32];
    domain_of(entity_id, d, sizeof(d));
    static const char *const toggles[] = {"light", "switch", "fan", "input_boolean", "automation", "siren", "humidifier",
                                          "media_player", "remote", "cover", "valve", "climate", "water_heater"};
    for (size_t i = 0; i < sizeof(toggles) / sizeof(toggles[0]); i++)
        if (!strcmp(d, toggles[i])) {
            // Climate and water heaters have no toggle of their own; Home Assistant's turns them on or off.
            copy(domain, dsize, !strcmp(d, "climate") || !strcmp(d, "water_heater") ? "homeassistant" : d);
            copy(service, ssize, "toggle");
            return true;
        }
    if (!strcmp(d, "lock")) { copy(domain, dsize, d); copy(service, ssize, state && !strcmp(state, "locked") ? "unlock" : "lock"); return true; }
    if (!strcmp(d, "script") || !strcmp(d, "scene")) { copy(domain, dsize, d); copy(service, ssize, "turn_on"); return true; }
    if (!strcmp(d, "button") || !strcmp(d, "input_button")) { copy(domain, dsize, d); copy(service, ssize, "press"); return true; }
    return false;
}

dash_control_t dash_control(const char *entity_id, const char **button_label) {
    char d[32];
    domain_of(entity_id, d, sizeof(d));
    static const char *const switches[] = {"light", "switch", "fan", "input_boolean", "automation", "siren", "humidifier"};
    for (size_t i = 0; i < sizeof(switches) / sizeof(switches[0]); i++) if (!strcmp(d, switches[i])) return CTRL_SWITCH;
    if (!strcmp(d, "script")) { if (button_label) *button_label = "Run"; return CTRL_BUTTON; }
    if (!strcmp(d, "scene")) { if (button_label) *button_label = "Activate"; return CTRL_BUTTON; }
    if (!strcmp(d, "button") || !strcmp(d, "input_button")) { if (button_label) *button_label = "Press"; return CTRL_BUTTON; }
    return CTRL_TEXT;
}

// Home Assistant's default icons (its frontend's domain and device-class icons), by state where it matters.
const char *dash_icon(const dash_entity_t *e, const char *entity_id, const char *override) {
    if (override && !strncmp(override, "mdi:", 4)) return override + 4;
    if (e && !strncmp(e->icon, "mdi:", 4)) return e->icon + 4;
    char d[32];
    domain_of(entity_id, d, sizeof(d));
    bool on = e && dash_state_active(e);
    const char *dc = e ? e->device_class : "";
    if (!strcmp(d, "light")) return on ? "lightbulb" : "lightbulb-off";
    if (!strcmp(d, "switch")) return dc && !strcmp(dc, "outlet") ? (on ? "power-plug" : "power-plug-off") : (on ? "toggle-switch-variant" : "toggle-switch-variant-off");
    if (!strcmp(d, "fan")) return on ? "fan" : "fan-off";
    if (!strcmp(d, "input_boolean")) return on ? "check-circle-outline" : "close-circle-outline";
    if (!strcmp(d, "automation")) return on ? "robot" : "robot-off";
    if (!strcmp(d, "script")) return "script-text";
    if (!strcmp(d, "scene")) return "palette";
    if (!strcmp(d, "button") || !strcmp(d, "input_button")) return "gesture-tap-button";
    if (!strcmp(d, "remote")) return on ? "remote" : "remote-off";
    if (!strcmp(d, "media_player")) return dc && !strcmp(dc, "tv") ? "television" : dc && !strcmp(dc, "speaker") ? "speaker" : on ? "cast-connected" : "cast";
    if (!strcmp(d, "lock")) return e && !strcmp(e->state, "locked") ? "lock" : "lock-open-variant";
    if (!strcmp(d, "climate")) return "thermostat";
    if (!strcmp(d, "camera")) return "video";
    if (!strcmp(d, "device_tracker") || !strcmp(d, "person")) return on ? "account" : "account-arrow-right";
    if (!strcmp(d, "input_datetime")) return "calendar-clock";
    if (!strcmp(d, "input_number") || !strcmp(d, "number")) return "ray-vertex";
    if (!strcmp(d, "input_select") || !strcmp(d, "select")) return "format-list-bulleted";
    if (!strcmp(d, "input_text") || !strcmp(d, "text")) return "form-textbox";
    if (!strcmp(d, "sun")) return on ? "white-balance-sunny" : "weather-night";
    if (!strcmp(d, "weather")) return "weather-partly-cloudy";
    if (!strcmp(d, "update")) return on ? "package-up" : "package";
    if (!strcmp(d, "timer")) return "timer-outline";
    if (!strcmp(d, "counter")) return "counter";
    if (!strcmp(d, "vacuum")) return "robot-vacuum";
    if (!strcmp(d, "siren")) return "bullhorn";
    if (!strcmp(d, "alarm_control_panel")) return "shield-home";
    if (!strcmp(d, "water_heater")) return "water-boiler";
    if (!strcmp(d, "humidifier")) return "air-humidifier";
    if (!strcmp(d, "valve")) return on ? "valve-open" : "valve-closed";
    if (!strcmp(d, "zone")) return "map-marker-radius";
    if (!strcmp(d, "calendar")) return "calendar";
    if (!strcmp(d, "todo")) return "clipboard-list";
    if (!strcmp(d, "image")) return "image";
    if (!strcmp(d, "event")) return "eye-check";
    if (!strcmp(d, "cover")) {
        if (dc && !strcmp(dc, "garage")) return on ? "garage-open" : "garage";
        if (dc && !strcmp(dc, "door")) return on ? "door-open" : "door-closed";
        if (dc && !strcmp(dc, "gate")) return on ? "gate-open" : "gate";
        if (dc && (!strcmp(dc, "blind") || !strcmp(dc, "shade") || !strcmp(dc, "curtain"))) return on ? "blinds-open" : "blinds";
        if (dc && !strcmp(dc, "window")) return on ? "window-open" : "window-closed";
        return on ? "window-shutter-open" : "window-shutter";
    }
    if (!strcmp(d, "binary_sensor")) {
        static const struct { const char *dc, *on, *off; } b[] = {
            {"door", "door-open", "door-closed"}, {"garage_door", "garage-open", "garage"},
            {"window", "window-open", "window-closed"}, {"opening", "square-outline", "square"},
            {"motion", "motion-sensor", "motion-sensor-off"}, {"occupancy", "home", "home-outline"},
            {"presence", "home", "home-outline"}, {"moisture", "water", "water-off"},
            {"smoke", "smoke-detector-alert", "smoke-detector"}, {"gas", "alert-circle", "check-circle"},
            {"connectivity", "check-network-outline", "close-network-outline"}, {"plug", "power-plug", "power-plug-off"},
            {"lock", "lock-open-variant", "lock"}, {"battery", "battery-outline", "battery"},
            {"problem", "alert-circle", "check-circle"}, {"safety", "alert-circle", "check-circle"},
            {"running", "play", "stop"}, {"light", "brightness-7", "brightness-5"}, {"heat", "fire", "thermometer"},
            {"cold", "snowflake", "thermometer"}, {"sound", "music-note", "music-note-off"},
            {"vibration", "vibrate", "crop-portrait"}, {"tamper", "alert-circle", "check-circle"},
            {"update", "package-up", "package"},
        };
        for (size_t i = 0; dc && i < sizeof(b) / sizeof(b[0]); i++) if (!strcmp(dc, b[i].dc)) return on ? b[i].on : b[i].off;
        return on ? "checkbox-marked-circle" : "radiobox-blank";
    }
    if (!strcmp(d, "sensor")) {
        static const struct { const char *dc, *icon; } s[] = {
            {"temperature", "thermometer"}, {"humidity", "water-percent"}, {"power", "flash"},
            {"energy", "lightning-bolt"}, {"battery", "battery"}, {"illuminance", "brightness-5"},
            {"pressure", "gauge"}, {"atmospheric_pressure", "gauge"}, {"timestamp", "clock"}, {"date", "calendar"},
            {"voltage", "sine-wave"}, {"current", "current-ac"}, {"signal_strength", "wifi"},
            {"carbon_dioxide", "molecule-co2"}, {"carbon_monoxide", "molecule-co"}, {"pm25", "air-filter"},
            {"pm10", "air-filter"}, {"duration", "progress-clock"}, {"distance", "arrow-left-right"},
            {"speed", "speedometer"}, {"wind_speed", "weather-windy"}, {"precipitation", "weather-rainy"},
            {"monetary", "cash"}, {"data_size", "database"}, {"data_rate", "transmission-tower"},
            {"frequency", "sine-wave"}, {"gas", "meter-gas"}, {"water", "water"}, {"weight", "weight"},
            {"volume", "car-coolant-level"}, {"enum", "eye"}, {"moisture", "water-percent"},
            {"power_factor", "angle-acute"}, {"irradiance", "sun-wireless"},
        };
        for (size_t i = 0; dc && i < sizeof(s) / sizeof(s[0]); i++) if (!strcmp(dc, s[i].dc)) return s[i].icon;
        return "eye";
    }
    return "bookmark";
}

static int by_name(const void *key, const void *item) {
    return strcmp((const char *)key, *(const char *const *)item);
}

bool dash_icon_glyph(const char *name, char out[5]) {
    if (!name) return false;
    if (!strncmp(name, "mdi:", 4)) name += 4;
    const void *hit = bsearch(name, MDI_NAMES, sizeof(MDI_NAMES) / sizeof(MDI_NAMES[0]), sizeof(MDI_NAMES[0]), by_name);
    if (!hit) return false;
    uint32_t cp = ((const typeof(MDI_NAMES[0]) *)hit)->cp;   // all are in the supplementary planes: 4 bytes of UTF-8
    out[0] = (char)(0xF0 | (cp >> 18)); out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (char)(0x80 | (cp & 0x3F)); out[4] = 0;
    return true;
}

// ---------------------------------------------------------------- thermostats and weather
static bool fahrenheit(const char *unit) { return unit && strstr(unit, "F"); }

bool dash_climate_next(const dash_entity_t *e, float shown, int dir, float *out) {
    if (!e || dash_unavailable(e) || !strcmp(e->state, "off") || isnan(e->temp)) return false;
    float step = !isnan(e->temp_step) && e->temp_step > 0 ? e->temp_step : fahrenheit(e->temp_unit) ? 1.0f : 0.5f;
    float v = (isnan(shown) ? e->temp : shown) + (dir < 0 ? -step : step);
    v = roundf(v / step) * step;   // stay on the step's grid
    if (!isnan(e->temp_min) && v < e->temp_min) v = e->temp_min;
    if (!isnan(e->temp_max) && v > e->temp_max) v = e->temp_max;
    *out = v;
    return true;
}

void dash_temp_text(float v, const char *unit, char *out, size_t size) {
    if (isnan(v)) { copy(out, size, ""); return; }
    float r = roundf(v * 10) / 10;
    char num[16];
    if (fabsf(r - roundf(r)) < 0.05f) snprintf(num, sizeof(num), "%.0f", roundf(r));
    else snprintf(num, sizeof(num), "%.1f", r);
    if (!strcmp(num, "-0")) copy(num, sizeof(num), "0");
    snprintf(out, size, "%s%s%s", num, unit && unit[0] ? " " : "", unit ? unit : "");
}

static void words(const char *s, char *out, size_t size) {
    copy(out, size, s);
    for (char *p = out; *p; p++) if (*p == '_') *p = ' ';
    out[0] = (char)toupper((unsigned char)out[0]);
}

void dash_climate_words(const dash_entity_t *e, char *out, size_t size) {
    if (!e || dash_unavailable(e)) { dash_state_text(e, out, size); return; }
    if (e->action[0] && strcmp(e->action, "off")) words(e->action, out, size);
    else words(e->state, out, size);
}

static const struct { const char *condition, *words, *icon; } WEATHER[] = {
    {"clear-night", "Clear, night", "weather-night"}, {"cloudy", "Cloudy", "weather-cloudy"},
    {"exceptional", "Exceptional", "alert-circle-outline"}, {"fog", "Fog", "weather-fog"}, {"hail", "Hail", "weather-hail"},
    {"lightning", "Lightning", "weather-lightning"}, {"lightning-rainy", "Lightning, rainy", "weather-lightning-rainy"},
    {"partlycloudy", "Partly cloudy", "weather-partly-cloudy"}, {"pouring", "Pouring", "weather-pouring"},
    {"rainy", "Rainy", "weather-rainy"}, {"snowy", "Snowy", "weather-snowy"}, {"snowy-rainy", "Snowy, rainy", "weather-snowy-rainy"},
    {"sunny", "Sunny", "weather-sunny"}, {"windy", "Windy", "weather-windy"}, {"windy-variant", "Windy", "weather-windy-variant"},
};

const char *dash_weather_words(const char *condition) {
    for (size_t i = 0; condition && i < sizeof(WEATHER) / sizeof(WEATHER[0]); i++)
        if (!strcmp(condition, WEATHER[i].condition)) return WEATHER[i].words;
    return condition && !strcmp(condition, "unavailable") ? "Unavailable" : "Unknown";
}

const char *dash_weather_icon(const char *condition) {
    for (size_t i = 0; condition && i < sizeof(WEATHER) / sizeof(WEATHER[0]); i++)
        if (!strcmp(condition, WEATHER[i].condition)) return WEATHER[i].icon;
    return "weather-partly-cloudy";
}

// Days since 1970-01-01 for a date in the proleptic Gregorian calendar (H. Hinnant's days_from_civil).
static int64_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int yoe = (int)(y - era * 400);
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

bool dash_iso_time(const char *s, int64_t *out) {
    int y, mo, d, h, mi, sec, n = 0;
    if (!s || sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d%n", &y, &mo, &d, &h, &mi, &sec, &n) != 6 || n != 19) return false;
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || sec > 60) return false;
    const char *p = s + n;
    if (*p == '.') { p++; while (isdigit((unsigned char)*p)) p++; }
    int off = 0;
    if (*p == 'Z') p++;
    else if (*p == '+' || *p == '-') {
        int oh, om;
        if (sscanf(p + 1, "%2d:%2d", &oh, &om) != 2) return false;
        off = (oh * 60 + om) * 60 * (*p == '-' ? -1 : 1);
        p += 6;
    }
    if (*p) return false;
    *out = days_from_civil(y, mo, d) * 86400 + h * 3600 + mi * 60 + sec - off;
    return true;
}

int dash_forecast_parse(const cJSON *event, dash_forecast_t *out, int max) {
    int n = 0;
    const cJSON *day;
    cJSON_ArrayForEach(day, cJSON_GetObjectItemCaseSensitive(event, "forecast")) {
        if (n >= max) break;
        dash_forecast_t *f = &out[n];
        if (!dash_iso_time(str(day, "datetime"), &f->when)) continue;
        copy(f->condition, sizeof(f->condition), str(day, "condition"));
        const cJSON *hi = cJSON_GetObjectItemCaseSensitive(day, "temperature"), *lo = cJSON_GetObjectItemCaseSensitive(day, "templow");
        f->hi = cJSON_IsNumber(hi) ? (float)hi->valuedouble : NAN;
        f->lo = cJSON_IsNumber(lo) ? (float)lo->valuedouble : NAN;
        n++;
    }
    return n;
}

// ---------------------------------------------------------------- navigation
bool dash_nav_parse(const char *path, dash_nav_t *out) {
    memset(out, 0, sizeof(*out));
    if (!path) return false;
    size_t len = strcspn(path, "?#");
    if (!len) return false;
    char p[100];
    snprintf(p, sizeof(p), "%.*s", (int)(len < sizeof(p) ? len : sizeof(p) - 1), path);
    if (p[0] != '/') { copy(out->view, sizeof(out->view), p); return true; }
    char *board = p + 1, *slash = strchr(board, '/');
    if (slash) { *slash = 0; copy(out->view, sizeof(out->view), slash + 1); }
    char *more = strchr(out->view, '/');   // "/dash/view/extra": only the view
    if (more) *more = 0;
    if (!board[0]) return false;
    out->has_dashboard = true;
    copy(out->dashboard, sizeof(out->dashboard), strcmp(board, "lovelace") ? board : "");
    return true;
}

// ---------------------------------------------------------------- configuration
const char *dash_card_type(const cJSON *card) {
    const char *t = str(card, "type");
    return t ? t : "?";
}

dash_card_kind_t dash_card_kind(const cJSON *card) {
    static const struct { const char *type; dash_card_kind_t kind; } k[] = {
        {"heading", CARD_HEADING}, {"entities", CARD_ENTITIES}, {"grid", CARD_GRID},
        {"picture-glance", CARD_PICTURE_GLANCE}, {"markdown", CARD_MARKDOWN}, {"vertical-stack", CARD_VSTACK},
        {"horizontal-stack", CARD_HSTACK}, {"tile", CARD_TILE}, {"button", CARD_BUTTON}, {"glance", CARD_GLANCE},
        {"light", CARD_LIGHT}, {"sensor", CARD_SENSOR}, {"gauge", CARD_GAUGE}, {"thermostat", CARD_THERMOSTAT},
        {"weather-forecast", CARD_WEATHER}, {"entity", CARD_ENTITY}, {"picture-entity", CARD_PICTURE_ENTITY},
        {"picture", CARD_PICTURE}, {"divider", CARD_DIVIDER},
    };
    const char *t = str(card, "type");
    for (size_t i = 0; t && i < sizeof(k) / sizeof(k[0]); i++) if (!strcmp(t, k[i].type)) return k[i].kind;
    return CARD_UNKNOWN;
}

int dash_view_count(const cJSON *config) {
    return cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(config, "views"));
}

const cJSON *dash_view(const cJSON *config, int i) {
    return cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(config, "views"), i);
}

dash_view_kind_t dash_view_kind(const cJSON *view) {
    const char *t = str(view, "type");
    if (t && !strcmp(t, "sections")) return VIEW_SECTIONS;
    if (t && !strcmp(t, "panel")) return VIEW_PANEL;
    if (t && !strcmp(t, "sidebar")) return VIEW_SIDEBAR;
    if (!t && cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(view, "sections"))) return VIEW_SECTIONS;
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(view, "panel"))) return VIEW_PANEL;
    return VIEW_MASONRY;
}

void dash_view_title(const cJSON *view, int i, char *out, size_t size) {
    const char *t = str(view, "title");
    if (!t || !*t) t = str(view, "path");
    if (t && *t) copy(out, size, t);
    else snprintf(out, size, "View %d", i + 1);
}

int dash_view_find(const cJSON *config, const char *path) {
    if (!path) return -1;
    const char *last = strrchr(path, '/');
    const char *p = last ? last + 1 : path;
    int n = dash_view_count(config);
    for (int i = 0; i < n; i++) {
        const char *vp = str(dash_view(config, i), "path");
        if (vp && !strcmp(vp, p)) return i;
    }
    char *end;
    long idx = strtol(p, &end, 10);
    return *p && !*end && idx >= 0 && idx < n ? (int)idx : -1;
}

const cJSON *dash_view_cards(const cJSON *view) {
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(view, "cards");
    return cJSON_IsArray(c) ? c : NULL;
}

const cJSON *dash_view_sections(const cJSON *view) {
    const cJSON *s = cJSON_GetObjectItemCaseSensitive(view, "sections");
    return cJSON_IsArray(s) ? s : NULL;
}

int dash_columns(dash_view_kind_t kind, int max_columns, int width) {
    if (kind == VIEW_PANEL) return 1;
    int min_w = kind == VIEW_SECTIONS ? 320 : 300;
    int max = max_columns > 0 ? max_columns : 4;
    int n = width / min_w;
    if (n > max) n = max;
    return n < 1 ? 1 : n;
}

static int rows_height(const cJSON *card) {
    int rows = cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(card, "entities"));
    return (str(card, "title") ? 48 : 8) + rows * 44 + 8;
}

int dash_card_height(const cJSON *card, int width) {
    const cJSON *cards = cJSON_GetObjectItemCaseSensitive(card, "cards");
    switch (dash_card_kind(card)) {
    case CARD_HEADING: return 40;
    case CARD_DIVIDER: return 16;
    case CARD_ENTITIES: return rows_height(card);
    case CARD_GLANCE: return 120;
    case CARD_TILE: case CARD_ENTITY: return 72;
    case CARD_BUTTON: return 120;
    case CARD_MARKDOWN: {
        const char *c = str(card, "content");
        int lines = 1;
        for (const char *p = c; p && *p; p++) if (*p == '\n') lines++;
        return (str(card, "title") ? 48 : 8) + lines * 26 + 16;
    }
    case CARD_PICTURE_GLANCE: case CARD_PICTURE_ENTITY: case CARD_PICTURE: return width * 9 / 16;
    case CARD_GAUGE: case CARD_LIGHT: return 200;
    case CARD_THERMOSTAT: return 300;
    case CARD_SENSOR: return 150;
    case CARD_WEATHER: return cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(card, "show_forecast")) ? 150 : 260;
    case CARD_VSTACK: {
        int h = 0; const cJSON *c;
        cJSON_ArrayForEach(c, cards) h += dash_card_height(c, width) + 8;
        return h;
    }
    case CARD_HSTACK: {
        int n = cJSON_GetArraySize(cards), h = 0; const cJSON *c;
        cJSON_ArrayForEach(c, cards) { int ch = dash_card_height(c, n ? width / n : width); if (ch > h) h = ch; }
        return h;
    }
    case CARD_GRID: {
        int cols = dash_grid_columns(card), n = cJSON_GetArraySize(cards), cell = width / cols;
        int rows = (n + cols - 1) / cols;
        if (dash_grid_square(card)) return rows * (cell + 8);
        int h = 0; const cJSON *c;
        cJSON_ArrayForEach(c, cards) { int ch = dash_card_height(c, cell); if (ch > h) h = ch; }
        return rows * (h + 8);
    }
    default: return 80;
    }
}

void dash_masonry(const int *heights, int n, int cols, int *col_out) {
    int sum[8] = {0};
    if (cols > 8) cols = 8;
    if (cols < 1) cols = 1;
    for (int i = 0; i < n; i++) {
        int best = 0;
        for (int c = 1; c < cols; c++) if (sum[c] < sum[best]) best = c;
        col_out[i] = best;
        sum[best] += heights[i];
    }
}

int dash_section_span(const cJSON *card) {
    const cJSON *opts = cJSON_GetObjectItemCaseSensitive(card, "grid_options");
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(opts, "columns");
    if (cJSON_IsNumber(c) && c->valueint > 0) return c->valueint > 12 ? 12 : c->valueint;
    if (cJSON_IsString(c) && !strcmp(c->valuestring, "full")) return 12;
    switch (dash_card_kind(card)) {   // Home Assistant's defaults: small cards take half a section
    case CARD_TILE: case CARD_BUTTON: case CARD_SENSOR: case CARD_GAUGE: case CARD_ENTITY: return 6;
    default: return 12;
    }
}

int dash_grid_columns(const cJSON *card) {
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(card, "columns");
    int n = cJSON_IsNumber(c) ? c->valueint : 3;
    return n < 1 ? 1 : n > 8 ? 8 : n;
}

bool dash_grid_square(const cJSON *card) {
    const cJSON *s = cJSON_GetObjectItemCaseSensitive(card, "square");
    return !cJSON_IsFalse(s);
}

bool dash_row(const cJSON *row, dash_row_t *out) {
    memset(out, 0, sizeof(*out));
    if (cJSON_IsString(row)) { out->kind = ROW_ENTITY; out->entity = row->valuestring; return true; }
    if (!cJSON_IsObject(row)) return false;
    const char *type = str(row, "type");
    out->entity = str(row, "entity");
    out->name = str(row, "name");
    out->icon = str(row, "icon");
    if (!type && out->entity) { out->kind = ROW_ENTITY; return true; }
    if (type && !strcmp(type, "divider")) { out->kind = ROW_DIVIDER; return true; }
    if (type && !strcmp(type, "section")) { out->kind = ROW_SECTION; out->label = str(row, "label"); return true; }
    if (type && out->entity && (!strcmp(type, "simple-entity") || !strcmp(type, "toggle") || !strcmp(type, "entity") ||
                                !strcmp(type, "button"))) { out->kind = ROW_ENTITY; return true; }
    out->kind = ROW_UNKNOWN;
    out->type = type ? type : "?";
    return true;
}

static bool looks_like_entity(const char *s) {
    const char *dot = s ? strchr(s, '.') : NULL;
    if (!dot || dot == s || !dot[1]) return false;
    for (const char *p = s; *p; p++)
        if (!(islower((unsigned char)*p) || isdigit((unsigned char)*p) || *p == '_' || *p == '.')) return false;
    return true;
}

typedef struct { void (*fn)(const char *, void *); void *ctx; const char *seen[256]; int n; } collect_t;

static void add(collect_t *c, const char *id) {
    if (!looks_like_entity(id)) return;
    for (int i = 0; i < c->n; i++) if (!strcmp(c->seen[i], id)) return;
    if (c->n < (int)(sizeof(c->seen) / sizeof(c->seen[0]))) c->seen[c->n++] = id;
    c->fn(id, c->ctx);
}

// Depth-limited: a configuration is parsed at most JSON_MAX_DEPTH deep, and cards nest far less than that.
#define WALK_MAX_DEPTH 16
static void walk(collect_t *c, const cJSON *o, int depth) {
    if (depth > WALK_MAX_DEPTH) return;
    if (cJSON_IsArray(o)) { const cJSON *i; cJSON_ArrayForEach(i, o) walk(c, i, depth + 1); return; }
    if (!cJSON_IsObject(o)) return;
    static const char *const keys[] = {"entity", "camera_image", "image_entity"};
    for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) add(c, str(o, keys[k]));
    const cJSON *ents = cJSON_GetObjectItemCaseSensitive(o, "entities"), *e;
    cJSON_ArrayForEach(e, ents) { if (cJSON_IsString(e)) add(c, e->valuestring); else walk(c, e, depth + 1); }
    static const char *const nested[] = {"views", "sections", "cards", "card", "badges", "elements"};
    for (size_t k = 0; k < sizeof(nested) / sizeof(nested[0]); k++) walk(c, cJSON_GetObjectItemCaseSensitive(o, nested[k]), depth + 1);
}

int dash_entities(const cJSON *config, void (*fn)(const char *entity_id, void *ctx), void *ctx) {
    collect_t *c = calloc(1, sizeof(*c));
    if (!c) return 0;
    c->fn = fn; c->ctx = ctx;
    walk(c, config, 0);
    int n = c->n;
    free(c);
    return n;
}

static int each_card(const cJSON *cards, void (*fn)(const cJSON *, void *), void *ctx) {
    int n = 0;
    const cJSON *c;
    cJSON_ArrayForEach(c, cards) {
        if (!cJSON_IsObject(c)) continue;
        fn(c, ctx); n++;
        n += each_card(cJSON_GetObjectItemCaseSensitive(c, "cards"), fn, ctx);
        const cJSON *one = cJSON_GetObjectItemCaseSensitive(c, "card");
        if (cJSON_IsObject(one)) { fn(one, ctx); n++; }
    }
    return n;
}

int dash_each_card(const cJSON *config, void (*fn)(const cJSON *card, void *ctx), void *ctx) {
    int n = 0;
    for (int v = 0; v < dash_view_count(config); v++) {
        const cJSON *view = dash_view(config, v), *sec;
        n += each_card(cJSON_GetObjectItemCaseSensitive(view, "cards"), fn, ctx);
        cJSON_ArrayForEach(sec, dash_view_sections(view)) n += each_card(cJSON_GetObjectItemCaseSensitive(sec, "cards"), fn, ctx);
    }
    return n;
}

// ---------------------------------------------------------------- markdown
bool dash_has_template(const char *md) { return md && (strstr(md, "{{") || strstr(md, "{%")); }

// Emits the text of one line, splitting at ** / __ (bold on and off), dropping HTML tags.
static void emit_line(const char *p, const char *end, dash_md_style_t style, bool *bold, dash_md_fn fn, void *ctx) {
    bool first = true;
    const char *run = p;
    while (p < end) {
        bool marker = p + 1 < end && ((p[0] == '*' && p[1] == '*') || (p[0] == '_' && p[1] == '_'));
        const char *tag_end = *p == '<' ? memchr(p, '>', end - p) : NULL;
        if (marker || tag_end) {
            if (p > run) { fn(style, first, *bold, run, p - run, ctx); first = false; }
            if (marker) { *bold = !*bold; p += 2; }
            else p = tag_end + 1;
            run = p;
        } else p++;
    }
    if (p > run || first) fn(style, first, *bold, run, p - run, ctx);
}

void dash_markdown(const char *md, dash_md_fn fn, void *ctx) {
    if (!md) return;
    bool bold = false;
    const char *p = md;
    while (*p) {
        const char *nl = strchr(p, '\n');
        const char *end = nl ? nl : p + strlen(p);
        // <br> inside a line ends it too
        const char *br = NULL;
        for (const char *q = p; q + 3 < end; q++)
            if (q[0] == '<' && (q[1] == 'b' || q[1] == 'B') && (q[2] == 'r' || q[2] == 'R') && (q[3] == '>' || q[3] == '/' || q[3] == ' ')) { br = q; break; }
        const char *line_end = br ? br : end;
        const char *s = p;
        while (s < line_end && (*s == ' ' || *s == '\t')) s++;
        dash_md_style_t style = MD_TEXT;
        int hashes = 0;
        while (s + hashes < line_end && s[hashes] == '#') hashes++;
        if (hashes && s + hashes < line_end && s[hashes] == ' ') { style = hashes == 1 ? MD_H1 : hashes == 2 ? MD_H2 : MD_H3; s += hashes + 1; }
        else if (s + 1 < line_end && (*s == '-' || *s == '*' || *s == '+') && s[1] == ' ') { style = MD_BULLET; s += 2; }
        const char *e = line_end;
        if (e > s && e[-1] == '\r') e--;
        emit_line(s, e, style, &bold, fn, ctx);
        if (style != MD_TEXT) bold = false;   // a heading or bullet does not carry bold over
        if (br) { const char *gt = memchr(br, '>', end - br); p = gt ? gt + 1 : end; }
        else p = nl ? nl + 1 : end;
    }
}
