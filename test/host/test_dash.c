// Host tests for dash_model.c: the fixture dashboard (test/fixtures/dashboard.json, invented names), its layout,
// entity states from subscribe_entities, state text, icons, taps and markdown.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "dash_model.h"
#include "camera_src.h"
#include "cJSON.h"

extern int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_STR(a, b) do { checks++; if (strcmp((a), (b))) { failures++; printf("FAIL %s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, (a), (b)); } } while (0)

static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = malloc(n + 1);
    if (fread(b, 1, n, f) != (size_t)n) { free(b); fclose(f); return NULL; }
    b[n] = 0; fclose(f);
    return b;
}

static char seen[40][72]; static int nseen;
static void collect(const char *id, void *ctx) { (void)ctx; if (nseen < 40) snprintf(seen[nseen++], 72, "%s", id); }

static void count_md(const cJSON *card, void *ctx) { (void)ctx; if (dash_card_kind(card) == CARD_MARKDOWN) nseen++; }

typedef struct { char out[512]; } md_t;
static void md(dash_md_style_t style, bool first, bool bold, const char *text, size_t len, void *ctx) {
    md_t *m = ctx;
    char piece[200];
    snprintf(piece, sizeof(piece), "%s%s%s%.*s%s", first && m->out[0] ? "|" : "",
             first ? (style == MD_H1 ? "H1:" : style == MD_H2 ? "H2:" : style == MD_H3 ? "H3:" : style == MD_BULLET ? "*:" : "")
                   : "", bold ? "[" : "", (int)len, text, bold ? "]" : "");
    strncat(m->out, piece, sizeof(m->out) - strlen(m->out) - 1);
}

static void test_config(void) {
    char *text = slurp("/repo/test/fixtures/dashboard.json");
    CHECK(text != NULL);
    cJSON *cfg = cJSON_Parse(text);
    free(text);
    CHECK(cfg != NULL);
    CHECK(dash_view_count(cfg) == 2);
    const cJSON *home = dash_view(cfg, 0), *more = dash_view(cfg, 1);
    char title[32];
    dash_view_title(home, 0, title, sizeof(title)); CHECK_STR(title, "Home");
    CHECK(dash_view_kind(home) == VIEW_SECTIONS && dash_view_kind(more) == VIEW_MASONRY);
    CHECK(dash_view_find(cfg, "/lovelace/more") == 1 && dash_view_find(cfg, "home") == 0 && dash_view_find(cfg, "1") == 1);
    CHECK(dash_view_find(cfg, "nope") == -1);
    const cJSON *sections = dash_view_sections(home);
    CHECK(cJSON_GetArraySize(sections) == 3 && dash_view_cards(home) == NULL);
    CHECK(cJSON_GetArraySize(dash_view_cards(more)) == 4);

    // 1024 px: three sections of at least 320 px; masonry three columns; a panel one.
    CHECK(dash_columns(VIEW_SECTIONS, 4, 1024) == 3);
    CHECK(dash_columns(VIEW_SECTIONS, 2, 1024) == 2);
    CHECK(dash_columns(VIEW_MASONRY, 0, 1024) == 3);
    CHECK(dash_columns(VIEW_MASONRY, 0, 200) == 1);
    CHECK(dash_columns(VIEW_PANEL, 4, 1024) == 1);

    // The cards of the first section, in order; the entities card's rows.
    const cJSON *cards = cJSON_GetObjectItem(cJSON_GetArrayItem(sections, 0), "cards");
    CHECK(dash_card_kind(cJSON_GetArrayItem(cards, 0)) == CARD_HEADING);
    const cJSON *ents = cJSON_GetArrayItem(cards, 1);
    CHECK(dash_card_kind(ents) == CARD_ENTITIES);
    const cJSON *rows = cJSON_GetObjectItem(ents, "entities");
    dash_row_t r;
    CHECK(dash_row(cJSON_GetArrayItem(rows, 1), &r) && r.kind == ROW_ENTITY && !strcmp(r.entity, "light.ceiling_lights"));
    CHECK(dash_row(cJSON_GetArrayItem(rows, 6), &r) && r.kind == ROW_DIVIDER);
    CHECK(dash_row(cJSON_GetArrayItem(rows, 8), &r) && r.kind == ROW_ENTITY && !strcmp(r.name, "Guests"));
    CHECK(dash_row(cJSON_GetArrayItem(rows, 9), &r) && r.kind == ROW_SECTION && !strcmp(r.label, "More"));
    CHECK(dash_row(cJSON_GetArrayItem(rows, 12), &r) && r.kind == ROW_UNKNOWN && !strcmp(r.type, "weblink"));

    // Second section: markdown with a template, a square 3-column grid of picture-glance cards.
    const cJSON *c2 = cJSON_GetObjectItem(cJSON_GetArrayItem(sections, 1), "cards");
    const cJSON *mdcard = cJSON_GetArrayItem(c2, 1), *grid = cJSON_GetArrayItem(c2, 2);
    CHECK(dash_card_kind(mdcard) == CARD_MARKDOWN && dash_has_template(cJSON_GetObjectItem(mdcard, "content")->valuestring));
    CHECK(!dash_has_template("plain **text**"));
    CHECK(dash_card_kind(grid) == CARD_GRID && dash_grid_columns(grid) == 3 && dash_grid_square(grid));
    CHECK(dash_card_kind(cJSON_GetArrayItem(cJSON_GetObjectItem(grid, "cards"), 0)) == CARD_PICTURE_GLANCE);
    CHECK(dash_card_height(grid, 300) == 108);   // one row of 100 px squares, plus the gap

    // Third: tiles take half a section; an unknown custom card keeps its type for the placeholder.
    const cJSON *c3 = cJSON_GetObjectItem(cJSON_GetArrayItem(sections, 2), "cards");
    CHECK(dash_section_span(cJSON_GetArrayItem(c3, 1)) == 6 && dash_section_span(cJSON_GetArrayItem(c3, 0)) == 12);
    CHECK(dash_card_kind(cJSON_GetArrayItem(c3, 3)) == CARD_UNKNOWN);
    CHECK_STR(dash_card_type(cJSON_GetArrayItem(c3, 3)), "custom:example-card");

    // Masonry: each card to the shortest column so far.
    int heights[] = {300, 100, 100, 50, 400}, col[5];
    dash_masonry(heights, 5, 3, col);
    CHECK(col[0] == 0 && col[1] == 1 && col[2] == 2 && col[3] == 1 && col[4] == 2);
    const cJSON *stack = cJSON_GetArrayItem(dash_view_cards(more), 1);
    CHECK(dash_card_kind(stack) == CARD_VSTACK && dash_card_height(stack, 300) == 40 + 8 + (8 + 44 + 8) + 8);

    // Every entity, once, in order: rows, the camera, tiles, the custom card's, the second view's.
    nseen = 0;
    int n = dash_entities(cfg, collect, NULL);
    CHECK(n == nseen && n == 18);
    CHECK_STR(seen[0], "light.bed_light");
    CHECK_STR(seen[10], "camera.demo_camera");
    CHECK_STR(seen[n - 1], "switch.ac");
    for (int i = 0; i < n; i++) CHECK(strchr(seen[i], '.') != NULL && !strstr(seen[i], "http"));
    // Every card in display order: 12 in the first view (with the 3 cameras in the grid), 8 in the second.
    nseen = 0;
    CHECK(dash_each_card(cfg, count_md, NULL) == 20);
    CHECK(nseen == 1);
    cJSON_Delete(cfg);
}

static void test_states(void) {
    static dash_entity_t buf[8];
    dash_store_t s;
    dash_store_init(&s, buf, 8);
    const char *a = "{\"a\":{\"light.kitchen\":{\"s\":\"on\",\"a\":{\"friendly_name\":\"Kitchen\",\"brightness\":128,"
                    "\"supported_color_modes\":[\"brightness\"]},\"c\":\"x\",\"lc\":1.0},"
                    "\"sensor.temp\":{\"s\":\"21.456\",\"a\":{\"friendly_name\":\"Temperature\",\"unit_of_measurement\":\"°C\","
                    "\"device_class\":\"temperature\"}},"
                    "\"binary_sensor.door\":{\"s\":\"on\",\"a\":{\"device_class\":\"door\"}},"
                    "\"switch.plug\":{\"s\":\"off\",\"a\":{\"icon\":\"mdi:power-socket-us\"}}}}";
    cJSON *ev = cJSON_Parse(a);
    CHECK(dash_store_apply(&s, ev) == 4 && s.count == 4);
    cJSON_Delete(ev);
    uint32_t v1 = s.version;
    dash_entity_t *k = dash_store_find(&s, "light.kitchen");
    CHECK(k && !strcmp(k->state, "on") && k->brightness == 128 && k->dimmable && !strcmp(k->name, "Kitchen"));
    char t[48];
    dash_state_text(dash_store_find(&s, "sensor.temp"), t, sizeof(t)); CHECK_STR(t, "21.46 °C");
    dash_state_text(dash_store_find(&s, "binary_sensor.door"), t, sizeof(t)); CHECK_STR(t, "Open");
    dash_state_text(k, t, sizeof(t)); CHECK_STR(t, "On");
    // A change: off, brightness removed; only that entity is marked changed.
    ev = cJSON_Parse("{\"c\":{\"light.kitchen\":{\"+\":{\"s\":\"off\",\"lc\":2.0},\"-\":{\"a\":[\"brightness\"]}}}}");
    CHECK(dash_store_apply(&s, ev) == 1);
    cJSON_Delete(ev);
    CHECK(!strcmp(k->state, "off") && k->brightness == -1 && k->changed == s.version && s.version == v1 + 1);
    CHECK(dash_store_find(&s, "sensor.temp")->changed == v1);
    // An unknown entity in "c" changes nothing; a removal shows as unavailable.
    ev = cJSON_Parse("{\"c\":{\"light.nope\":{\"+\":{\"s\":\"on\"}}}}");
    CHECK(dash_store_apply(&s, ev) == 0 && s.version == v1 + 1);
    cJSON_Delete(ev);
    ev = cJSON_Parse("{\"r\":[\"switch.plug\"]}");
    CHECK(dash_store_apply(&s, ev) == 1);
    cJSON_Delete(ev);
    dash_state_text(dash_store_find(&s, "switch.plug"), t, sizeof(t)); CHECK_STR(t, "Unavailable");
    dash_state_text(dash_store_find(&s, "light.no_such_light"), t, sizeof(t)); CHECK_STR(t, "Not found");
    CHECK(dash_unavailable(dash_store_find(&s, "switch.plug")));
    // The store is full at 8: more entities are dropped, never written past the end.
    ev = cJSON_Parse("{\"a\":{\"a.a1\":{\"s\":\"1\"},\"a.a2\":{\"s\":\"1\"},\"a.a3\":{\"s\":\"1\"},\"a.a4\":{\"s\":\"1\"},"
                     "\"a.a5\":{\"s\":\"1\"},\"a.a6\":{\"s\":\"1\"}}}");
    CHECK(dash_store_apply(&s, ev) == 4 && s.count == 8);
    cJSON_Delete(ev);

    // Icons: the entity's own, else the default for domain, device class and state; all in the icon font.
    char g[5];
    CHECK_STR(dash_icon(dash_store_find(&s, "switch.plug"), "switch.plug", NULL), "power-socket-us");
    CHECK_STR(dash_icon(k, "light.kitchen", NULL), "lightbulb-off");
    CHECK_STR(dash_icon(dash_store_find(&s, "binary_sensor.door"), "binary_sensor.door", NULL), "door-open");
    CHECK_STR(dash_icon(k, "light.kitchen", "mdi:lamp"), "lamp");
    CHECK_STR(dash_icon(NULL, "weather.home", NULL), "weather-partly-cloudy");
    static const char *const ids[] = {"light.a", "switch.a", "fan.a", "input_boolean.a", "automation.a", "script.a",
        "scene.a", "button.a", "remote.a", "media_player.a", "lock.a", "climate.a", "camera.a", "device_tracker.a",
        "input_datetime.a", "sensor.a", "binary_sensor.a", "cover.a", "sun.sun", "update.a", "vacuum.a", "unknown.a"};
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) CHECK(dash_icon_glyph(dash_icon(NULL, ids[i], NULL), g));
    CHECK(dash_icon_glyph("mdi:lightbulb", g) && !strcmp(g, "\xF3\xB0\x8C\xB5"));
    CHECK(!dash_icon_glyph("not-an-icon", g));

    // Taps and controls.
    char d[24], sv[24];
    CHECK(dash_tap_service("light.a", "on", d, sizeof(d), sv, sizeof(sv)) && !strcmp(d, "light") && !strcmp(sv, "toggle"));
    CHECK(dash_tap_service("lock.a", "locked", d, sizeof(d), sv, sizeof(sv)) && !strcmp(sv, "unlock"));
    CHECK(dash_tap_service("script.a", "off", d, sizeof(d), sv, sizeof(sv)) && !strcmp(sv, "turn_on"));
    CHECK(dash_tap_service("button.a", "", d, sizeof(d), sv, sizeof(sv)) && !strcmp(sv, "press"));
    CHECK(!dash_tap_service("sensor.a", "1", d, sizeof(d), sv, sizeof(sv)));
    const char *label = NULL;
    CHECK(dash_control("switch.a", NULL) == CTRL_SWITCH && dash_control("sensor.a", NULL) == CTRL_TEXT);
    CHECK(dash_control("script.a", &label) == CTRL_BUTTON && !strcmp(label, "Run"));
}

static void test_markdown(void) {
    md_t m = {""};
    dash_markdown("Outside it is **21 °C**.\n## Notes\n- Bins out\n- <b>Water</b> plants<br>next line\n\nend", md, &m);
    CHECK_STR(m.out, "Outside it is [21 °C].|H2:Notes|*:Bins out|*:Water plants|next line||end");
    m.out[0] = 0;
    dash_markdown("**open bold\nstill bold** done", md, &m);
    CHECK_STR(m.out, "[open bold]|[still bold] done");
}

// Thermostats and weather: the attributes kept, the - and + taps, words, icons, temperatures and forecasts.
static void test_climate_weather(void) {
    static dash_entity_t buf[4];
    dash_store_t s;
    dash_store_init(&s, buf, 4);
    cJSON *ev = cJSON_Parse("{\"a\":{"
        "\"climate.one\":{\"s\":\"heat\",\"a\":{\"temperature_unit\":\"°C\",\"min_temp\":7,\"max_temp\":35,"
            "\"current_temperature\":25.0,\"temperature\":20.0,\"hvac_action\":\"heating\"}},"
        "\"climate.two\":{\"s\":\"heat_cool\",\"a\":{\"min_temp\":45,\"max_temp\":95,\"temperature_unit\":\"°F\","
            "\"target_temp_low\":68,\"target_temp_high\":75,\"temperature\":null,\"current_temperature\":70}},"
        "\"climate.three\":{\"s\":\"cool\",\"a\":{\"temperature\":34.6,\"max_temp\":35,\"target_temp_step\":0.2}},"
        "\"weather.home\":{\"s\":\"partlycloudy\",\"a\":{\"temperature\":-2.04,\"temperature_unit\":\"°C\","
            "\"humidity\":92,\"wind_speed\":1.8,\"wind_speed_unit\":\"km/h\"}}}}");
    CHECK(dash_store_apply(&s, ev) == 4);
    cJSON_Delete(ev);
    dash_entity_t *one = dash_store_find(&s, "climate.one"), *two = dash_store_find(&s, "climate.two");
    dash_entity_t *three = dash_store_find(&s, "climate.three"), *w = dash_store_find(&s, "weather.home");
    CHECK(one->temp == 20 && one->cur_temp == 25 && one->temp_min == 7 && isnan(one->temp_step) && !strcmp(one->action, "heating"));
    CHECK(isnan(two->temp) && two->temp_lo == 68 && two->temp_hi == 75);
    CHECK(w->humidity == 92 && !strcmp(w->wind_unit, "km/h") && isnan(w->cur_temp));
    float v;
    // 0.5 steps in Celsius, from the target shown (taps add up before Home Assistant answers), clamped at the ends.
    CHECK(dash_climate_next(one, NAN, +1, &v) && v == 20.5f);
    CHECK(dash_climate_next(one, 21.0f, -1, &v) && v == 20.5f);
    CHECK(dash_climate_next(one, 35.0f, +1, &v) && v == 35.0f);
    CHECK(dash_climate_next(one, 7.0f, -1, &v) && v == 7.0f);
    CHECK(dash_climate_next(three, NAN, +1, &v) && fabsf(v - 34.8f) < 0.001f);   // its own step, on its grid
    CHECK(dash_climate_next(three, 34.8f, +1, &v) && v == 35.0f);
    CHECK(!dash_climate_next(two, NAN, +1, &v));   // two set points: not changed from the card
    char t[32];
    // A change that removes the target and turns it off: no single target any more.
    ev = cJSON_Parse("{\"c\":{\"climate.one\":{\"+\":{\"s\":\"off\",\"a\":{\"hvac_action\":\"off\"}},\"-\":{\"a\":[\"temperature\"]}}}}");
    CHECK(dash_store_apply(&s, ev) == 1);
    cJSON_Delete(ev);
    CHECK(isnan(one->temp) && !dash_climate_next(one, NAN, +1, &v));
    dash_climate_words(one, t, sizeof(t)); CHECK_STR(t, "Off");
    dash_climate_words(two, t, sizeof(t)); CHECK_STR(t, "Heat cool");
    strcpy(three->action, "cooling");
    dash_climate_words(three, t, sizeof(t)); CHECK_STR(t, "Cooling");
    dash_temp_text(20.0f, "°C", t, sizeof(t)); CHECK_STR(t, "20 °C");
    dash_temp_text(20.46f, "°C", t, sizeof(t)); CHECK_STR(t, "20.5 °C");
    dash_temp_text(w->temp, w->temp_unit, t, sizeof(t)); CHECK_STR(t, "-2 °C");
    dash_temp_text(-0.02f, "", t, sizeof(t)); CHECK_STR(t, "0");
    dash_temp_text(NAN, "°C", t, sizeof(t)); CHECK_STR(t, "");
    CHECK_STR(dash_weather_words("partlycloudy"), "Partly cloudy");
    CHECK_STR(dash_weather_words("clear-night"), "Clear, night");
    CHECK_STR(dash_weather_words("nonsense"), "Unknown");
    static const char *const conds[] = {"clear-night", "cloudy", "exceptional", "fog", "hail", "lightning", "lightning-rainy",
        "partlycloudy", "pouring", "rainy", "snowy", "snowy-rainy", "sunny", "windy", "windy-variant", "nonsense"};
    char g[5];
    for (size_t i = 0; i < sizeof(conds) / sizeof(conds[0]); i++) CHECK(dash_icon_glyph(dash_weather_icon(conds[i]), g));
    CHECK(dash_icon_glyph("thermostat", g) && dash_icon_glyph("minus", g) && dash_icon_glyph("plus", g) &&
          dash_icon_glyph("access-point", g));

    // Times: offsets, Z, fractions; nonsense refused.
    int64_t when;
    CHECK(dash_iso_time("1970-01-01T00:00:00Z", &when) && when == 0);
    CHECK(dash_iso_time("2026-12-21T08:00:00+00:00", &when) && when == 1797840000);
    CHECK(dash_iso_time("2026-12-21T09:30:00.123456+01:30", &when) && when == 1797840000);
    CHECK(dash_iso_time("2024-02-29T23:59:59-08:00", &when) && when == 1709279999);
    CHECK(!dash_iso_time("2026-13-01T00:00:00Z", &when) && !dash_iso_time("yesterday", &when) && !dash_iso_time(NULL, &when));
    CHECK(!dash_iso_time("2026-12-21T08:00:00+00:00trailing", &when));
    // A forecast: days in order, a missing low is NAN, a bad time skipped, never more than asked for.
    ev = cJSON_Parse("{\"type\":\"daily\",\"forecast\":["
        "{\"datetime\":\"2026-12-21T08:00:00+00:00\",\"condition\":\"sunny\",\"temperature\":12.4,\"templow\":3},"
        "{\"datetime\":\"bad\",\"condition\":\"rainy\",\"temperature\":1},"
        "{\"datetime\":\"2026-12-22T08:00:00+00:00\",\"condition\":\"rainy\",\"temperature\":9},"
        "{\"datetime\":\"2026-12-23T08:00:00+00:00\",\"condition\":\"snowy\",\"temperature\":-1,\"templow\":-6}]}");
    dash_forecast_t f[2];
    CHECK(dash_forecast_parse(ev, f, 2) == 2);
    CHECK(f[0].when == 1797840000 && !strcmp(f[0].condition, "sunny") && fabsf(f[0].hi - 12.4f) < 0.001f && f[0].lo == 3);
    CHECK(f[1].when == 1797840000 + 86400 && !strcmp(f[1].condition, "rainy") && isnan(f[1].lo));
    cJSON_Delete(ev);
    ev = cJSON_Parse("{\"type\":\"daily\"}");
    CHECK(dash_forecast_parse(ev, f, 2) == 0);
    cJSON_Delete(ev);
}

// navigation_path: which dashboard and which view.
static void test_nav(void) {
    dash_nav_t n;
    CHECK(dash_nav_parse("/lovelace/more", &n) && n.has_dashboard && !strcmp(n.dashboard, "") && !strcmp(n.view, "more"));
    CHECK(dash_nav_parse("/dashboard-extras/1?x=1#pop", &n) && !strcmp(n.dashboard, "dashboard-extras") && !strcmp(n.view, "1"));
    CHECK(dash_nav_parse("/dashboard-extras", &n) && n.has_dashboard && !strcmp(n.view, ""));
    CHECK(dash_nav_parse("/lovelace/more/extra", &n) && !strcmp(n.view, "more"));
    CHECK(dash_nav_parse("more", &n) && !n.has_dashboard && !strcmp(n.view, "more"));
    CHECK(!dash_nav_parse("", &n) && !dash_nav_parse("/", &n) && !dash_nav_parse("#popup", &n) && !dash_nav_parse(NULL, &n));
    char longp[300];
    memset(longp, 'a', sizeof(longp) - 1); longp[0] = '/'; longp[sizeof(longp) - 1] = 0;
    CHECK(dash_nav_parse(longp, &n) && strlen(n.dashboard) == sizeof(n.dashboard) - 1);   // cut, never overrun
}

// Where a camera's live video comes from.
static void test_camera_src(void) {
    char o[64];
    const char *m = " camera.a=camera.b\r\n*=http://h:1984/x?src={camera}&y\ncamera.c=https://h/c \n";
    CHECK(camera_src_valid(m) && camera_src_valid("") && camera_src_valid("\n \n"));
    CHECK(camera_src_find(m, "camera.a", o, sizeof(o)) && !strcmp(o, "camera.b"));
    CHECK(camera_src_find(m, "camera.c", o, sizeof(o)) && !strcmp(o, "https://h/c"));   // its own line, also after *
    CHECK(camera_src_find(m, "camera.yard", o, sizeof(o)) && !strcmp(o, "http://h:1984/x?src=yard&y"));
    CHECK(!camera_src_find(m, "camera.a_much_longer_name_than_the_buffer_has_room_for_in_it", o, sizeof(o)));
    CHECK(!camera_src_find("camera.a=camera.b", "camera.ab", o, sizeof(o)) && !camera_src_find("", "camera.a", o, sizeof(o)));
    CHECK(!camera_src_valid("camera.a") && !camera_src_valid("light.a=camera.b") && !camera_src_valid("camera.a=ftp://x/y") &&
          !camera_src_valid("camera.a=http://x/a b"));
    CHECK(camera_retry_s(0, -1) == 10 && camera_retry_s(1, -1) == 20 && camera_retry_s(2, 200) == 40 && camera_retry_s(9, -1) == 60 &&
          camera_retry_s(9, 0) == 5 && camera_retry_s(0, 90) == 5);
    CHECK(camera_part_length("Content-length: 25442") == 25442 && camera_part_length("Content-Type: image/jpeg") == -1 &&
          camera_part_length("Content-Length: x") == -1 && camera_part_length("Content-Length: -5") == -1);
}

// JPEG headers: the size is rounded up to whole blocks for the hardware decoder.
static void test_camera_jpeg(void) {
    uint8_t j[] = {0xFF, 0xD8, 0xFF, 0xE0, 0, 4, 1, 2, 0xFF, 0xC0, 0, 17, 8, 1, 1, 1, 119, 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1, 0xFF, 0xDA};
    camera_jpeg_t o;
    CHECK(camera_jpeg_fit(j, sizeof(j), &o) && o.w == 375 && o.h == 257 && o.sw == 384 && o.sh == 272 && !o.gray);
    CHECK(j[13] == 1 && j[14] == 16 && j[15] == 1 && j[16] == 128);
    j[19] = 0x21; j[14] = 1;
    CHECK(camera_jpeg_fit(j, sizeof(j), &o) && o.sw == 384 && o.sh == 264);
    j[19] = 0x12;
    CHECK(!camera_jpeg_fit(j, sizeof(j), &o));                       // 4:4:0
    j[19] = 0x22; j[9] = 0xC2;
    CHECK(!camera_jpeg_fit(j, sizeof(j), &o));                       // progressive
    j[9] = 0xC0; j[17] = 1; j[14] = 1;
    CHECK(camera_jpeg_fit(j, sizeof(j), &o) && o.gray && o.sh == 264);
    for (size_t n = 0; n < 27; n++) CHECK(!camera_jpeg_fit(j, n, &o));   // cut short
}

void test_dash(void) {
    test_camera_src();
    test_camera_jpeg();
    test_config();
    test_states();
    test_markdown();
    test_climate_weather();
    test_nav();
}
