#include "esp_attr.h"
#include "stacks.h"
#include "dash.h"
#include "camera_view.h"
#include "ha_ws.h"
#include "store.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define MAX_ENTITIES 400
#define CAMERA_EVERY_US (10 * 1000000LL)   // each camera on screen: a new picture every 10 s at most
#define CAMERA_GAP_MS 1500                 // and one fetch at a time, this far apart

static EXT_RAM_BSS_ATTR dash_shared_t shared;
static SemaphoreHandle_t lock;
static QueueHandle_t actions;
static volatile bool reload, links_lost;
static int subs[2 + DASH_MAX_MARKDOWN + DASH_MAX_WEATHER];   // lovelace_updated, subscribe_entities, templates, forecasts
static int n_subs;
static TaskHandle_t task;

dash_shared_t *dash_lock(void) { xSemaphoreTake(lock, portMAX_DELAY); return &shared; }
void dash_unlock(void) { xSemaphoreGive(lock); }

static void *psram(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }

void dash_call(const char *domain, const char *service, const char *entity_id, int brightness_pct) {
    cJSON *a = cJSON_CreateObject();
    char act[64];
    snprintf(act, sizeof(act), "%s.%s", domain, service);
    cJSON_AddStringToObject(a, "perform_action", act);
    cJSON_AddStringToObject(cJSON_AddObjectToObject(a, "target"), "entity_id", entity_id);
    if (brightness_pct >= 0) cJSON_AddNumberToObject(cJSON_AddObjectToObject(a, "data"), "brightness_pct", brightness_pct);
    dash_perform(a);
}

void dash_set_temperature(const char *entity_id, float value) {
    cJSON *a = cJSON_CreateObject();
    cJSON_AddStringToObject(a, "perform_action", "climate.set_temperature");
    cJSON_AddStringToObject(cJSON_AddObjectToObject(a, "target"), "entity_id", entity_id);
    cJSON_AddNumberToObject(cJSON_AddObjectToObject(a, "data"), "temperature", value);
    dash_perform(a);
}

// ---------------------------------------------------------------- which dashboard
void dash_choose(const char *url_path) {
    store_set_str("dash_url", url_path);
    dash_lock();
    snprintf(shared.board, sizeof(shared.board), "%s", url_path);
    shared.start_view[0] = 0;
    dash_unlock();
    printf("DASH chosen: %s\n", url_path[0] ? url_path : "the default dashboard");
    reload = true;
    if (task) xTaskNotifyGive(task);
}

bool dash_navigate(const char *url_path, const char *view) {
    dash_lock();
    bool known = !url_path[0];
    for (int i = 0; i < shared.n_boards && !known; i++) known = !strcmp(shared.boards[i].url_path, url_path);
    if (known) {
        snprintf(shared.board, sizeof(shared.board), "%s", url_path);
        snprintf(shared.start_view, sizeof(shared.start_view), "%s", view);
    }
    dash_unlock();
    if (!known) { printf("DASH navigate: /%s is not one of Home Assistant's dashboards\n", url_path); return false; }
    printf("DASH navigate to %s\n", url_path[0] ? url_path : "the default dashboard");
    reload = true;
    if (task) xTaskNotifyGive(task);
    return true;
}

void dash_chosen(char *out, size_t size) {
    if (!store_get_str("dash_url", out, size)) out[0] = 0;
}

int dash_boards(dash_board_t *out, int max) {
    dash_lock();
    int n = shared.n_boards < max ? shared.n_boards : max;
    memcpy(out, shared.boards, n * sizeof(*out));
    dash_unlock();
    return n;
}

void dash_perform(cJSON *action) {
    if (!actions || xQueueSend(actions, &action, 0) != pdTRUE) { cJSON_Delete(action); return; }
    if (task) xTaskNotifyGive(task);
}

int dash_camera_slot(dash_shared_t *d, const char *entity, int w, int h) {
    for (int i = 0; i < d->n_cameras; i++) {
        dash_camera_t *c = &d->cameras[i];
        if (!strcmp(c->entity, entity) && c->w == w && c->h == h) { c->wanted = true; return i; }
    }
    if (d->n_cameras >= DASH_MAX_CAMERAS) return -1;
    dash_camera_t *c = &d->cameras[d->n_cameras];
    memset(c, 0, sizeof(*c));
    snprintf(c->entity, sizeof(c->entity), "%s", entity);
    c->w = w; c->h = h; c->wanted = true;
    return d->n_cameras++;
}

void dash_cameras_changed(void) { if (task) xTaskNotifyGive(task); }

// ---------------------------------------------------------------- websocket handlers (on the websocket task)
// The link went down: every subscription has ended (ha_ws sends this to each).
static bool lost(const ha_msg_t *m) {
    if (m->type == HA_MSG_RESULT && !m->success) printf("DASH subscription refused: %s\n", m->error_message);
    if (m->type != HA_MSG_EVENT) return false;
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(m->event, "type");
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(m->event, "data");
    const cJSON *code = cJSON_GetObjectItemCaseSensitive(data, "code");
    return cJSON_IsString(t) && !strcmp(t->valuestring, "error") && cJSON_IsString(code) &&
           !strcmp(code->valuestring, "disconnected");
}

static void on_entities(const ha_msg_t *m, void *ctx) {
    if (lost(m)) { links_lost = true; return; }
    if (m->type != HA_MSG_EVENT) return;
    dash_lock();
    dash_store_apply(&shared.store, m->event);
    dash_unlock();
}

static void on_lovelace(const ha_msg_t *m, void *ctx) {
    if (lost(m)) { links_lost = true; return; }
    if (m->type == HA_MSG_EVENT) { reload = true; if (task) xTaskNotifyGive(task); }
}

static void on_template(const ha_msg_t *m, void *ctx) {
    int i = (int)(intptr_t)ctx;
    if (lost(m)) { links_lost = true; return; }   // a template error is just not shown
    if (m->type != HA_MSG_EVENT) return;
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(m->event, "result");
    char *text = cJSON_IsString(r) ? r->valuestring : NULL;
    char num[32];
    if (!text && cJSON_IsNumber(r)) { snprintf(num, sizeof(num), "%g", r->valuedouble); text = num; }
    if (!text) return;
    char *copy = psram(strlen(text) + 1);
    if (!copy) return;
    strcpy(copy, text);
    dash_lock();
    free(shared.markdown[i]);
    shared.markdown[i] = copy;
    shared.markdown_gen++;
    dash_unlock();
}

static void on_forecast(const ha_msg_t *m, void *ctx) {
    int i = (int)(intptr_t)ctx;
    if (lost(m)) { links_lost = true; return; }
    if (m->type == HA_MSG_RESULT && !m->success) return;   // this weather entity has no such forecast: none is shown
    if (m->type != HA_MSG_EVENT) return;
    dash_forecast_t f[DASH_FORECAST_N];
    int n = dash_forecast_parse(m->event, f, DASH_FORECAST_N);
    dash_lock();
    if (i < shared.n_weather) {
        memcpy(shared.weather[i].f, f, sizeof(f));
        if (shared.weather[i].n != n) printf("DASH forecast %s: %d %s\n", shared.weather[i].entity, n, shared.weather[i].hourly ? "hours" : "days");
        shared.weather[i].n = n;
        shared.weather_gen++;
    }
    dash_unlock();
}

// ---------------------------------------------------------------- loading a dashboard
static void unsubscribe_all(void) {
    for (int i = 0; i < n_subs; i++) {
        if (!subs[i]) continue;
        ha_ws_forget(subs[i]);
        if (ha_ws_ready()) {
            cJSON *u = cJSON_CreateObject();
            cJSON_AddStringToObject(u, "type", "unsubscribe_events");
            cJSON_AddNumberToObject(u, "subscription", subs[i]);
            ha_msg_t m;
            ha_ws_request_obj(u, &m, 3000);
            ha_msg_free(&m);
            cJSON_Delete(u);
        }
    }
    n_subs = 0;
}

static void problem(const char *why) {
    dash_lock();
    snprintf(shared.problem, sizeof(shared.problem), "%s", why);
    dash_unlock();
    if (why[0]) printf("DASH %s\n", why);
}

static volatile int64_t answered_us;   // when Home Assistant first answered lovelace/config (0: not yet)
int64_t dash_config_answered_us(void) { return answered_us; }

static cJSON *fetch_config(const char *board) {
    ha_msg_t m;
    cJSON *cmd = cJSON_CreateObject();
    cJSON_AddStringToObject(cmd, "type", "lovelace/config");
    if (board[0]) cJSON_AddStringToObject(cmd, "url_path", board);
    bool ok = ha_ws_request_obj(cmd, &m, 20000);
    cJSON_Delete(cmd);
    cJSON *config = NULL;
    if (!answered_us && (ok || m.error_code[0])) answered_us = esp_timer_get_time();
    if (ok && cJSON_IsObject(m.result) && !cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(m.result, "views")) &&
        cJSON_GetObjectItemCaseSensitive(m.result, "strategy"))
        problem("This dashboard is made by Home Assistant itself: take control of it to show it here");
    else if (ok && cJSON_IsObject(m.result)) config = cJSON_DetachItemFromObject(m.root, "result");
    else if (m.error_code[0] && !strcmp(m.error_code, "config_not_found"))
        problem(board[0] ? "That dashboard is made by Home Assistant itself (or is gone): choose another in Settings"
                         : "Home Assistant's default dashboard is the automatic one: take control of it to show it here");
    else problem(m.error_code[0] ? m.error_message : "Could not read the dashboard");
    ha_msg_free(&m);
    return config;
}

typedef struct { cJSON *ids; } ids_t;
static void add_id(const char *id, void *ctx) {
    cJSON_AddItemToArray(((ids_t *)ctx)->ids, cJSON_CreateString(id));
    if (strncmp(id, "camera.", 7)) return;
    // A camera's copies for this screen, if there are any (camera_view.h): Home Assistant sends only those it has.
    char copy[96];
    snprintf(copy, sizeof(copy), "%s_panel", id);
    cJSON_AddItemToArray(((ids_t *)ctx)->ids, cJSON_CreateString(copy));
    snprintf(copy, sizeof(copy), "%s_panel_small", id);
    cJSON_AddItemToArray(((ids_t *)ctx)->ids, cJSON_CreateString(copy));
}

typedef struct { const char *templates[DASH_MAX_MARKDOWN]; int n; } md_list_t;
static void add_markdown(const cJSON *card, void *ctx) {
    md_list_t *l = ctx;
    if (dash_card_kind(card) != CARD_MARKDOWN || l->n >= DASH_MAX_MARKDOWN) return;
    const cJSON *c = cJSON_GetObjectItemCaseSensitive(card, "content");
    l->templates[l->n++] = cJSON_IsString(c) && dash_has_template(c->valuestring) ? c->valuestring : NULL;
}

typedef struct { dash_weather_t *w; int n; } weather_list_t;
static void add_weather(const cJSON *card, void *ctx) {
    weather_list_t *l = ctx;
    const char *e = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(card, "entity"));
    if (dash_card_kind(card) != CARD_WEATHER || !e || cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(card, "show_forecast"))) return;
    for (int i = 0; i < l->n; i++) if (!strcmp(l->w[i].entity, e)) return;
    if (l->n >= DASH_MAX_WEATHER || strlen(e) >= sizeof(l->w[0].entity)) return;
    dash_weather_t *w = &l->w[l->n++];
    memset(w, 0, sizeof(*w));
    snprintf(w->entity, sizeof(w->entity), "%s", e);
    const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(card, "forecast_type"));
    w->hourly = type && !strcmp(type, "hourly");
}

// The dashboards Home Assistant has (any user may list them): the default first, then the others by their order.
static void list_boards(void) {
    ha_msg_t m;
    cJSON *cmd = cJSON_CreateObject();
    cJSON_AddStringToObject(cmd, "type", "lovelace/dashboards/list");
    bool ok = ha_ws_request_obj(cmd, &m, 10000);
    cJSON_Delete(cmd);
    dash_board_t b[DASH_MAX_BOARDS] = {{"", "Default"}};
    int n = 1;
    const cJSON *d;
    if (ok) cJSON_ArrayForEach(d, m.result) {
        const char *url = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "url_path"));
        const char *title = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "title"));
        if (!url || !url[0] || strlen(url) >= sizeof(b[0].url_path) || n >= DASH_MAX_BOARDS) continue;
        snprintf(b[n].url_path, sizeof(b[n].url_path), "%s", url);
        snprintf(b[n].title, sizeof(b[n].title), "%s", title && title[0] ? title : url);
        n++;
    }
    ha_msg_free(&m);
    dash_lock();
    memcpy(shared.boards, b, sizeof(b));
    shared.n_boards = n;
    dash_unlock();
}

static bool load(void) {
    unsubscribe_all();
    list_boards();
    char board[48];
    dash_lock();
    snprintf(board, sizeof(board), "%s", shared.board);
    dash_unlock();
    cJSON *config = fetch_config(board);
    if (!config) return false;
    // Lovelace updates (an edit in Home Assistant) reload everything.
    cJSON *cmd = cJSON_CreateObject();
    cJSON_AddStringToObject(cmd, "type", "subscribe_events");
    cJSON_AddStringToObject(cmd, "event_type", "lovelace_updated");
    subs[n_subs++] = ha_ws_subscribe(cmd, on_lovelace, NULL);
    cJSON_Delete(cmd);

    // States: only the entities the dashboard shows.
    cmd = cJSON_CreateObject();
    cJSON_AddStringToObject(cmd, "type", "subscribe_entities");
    ids_t ids = {cJSON_AddArrayToObject(cmd, "entity_ids")};
    int n = dash_entities(config, add_id, &ids);
    dash_lock();
    shared.store.count = 0;   // every entity comes again in the first event
    shared.store.version++;
    for (int i = 0; i < DASH_MAX_MARKDOWN; i++) { free(shared.markdown[i]); shared.markdown[i] = NULL; }
    shared.markdown_gen++;
    dash_unlock();
    if (n) subs[n_subs++] = ha_ws_subscribe(cmd, on_entities, NULL);
    cJSON_Delete(cmd);

    // Markdown templates, rendered by Home Assistant and re-sent when what they read changes.
    md_list_t md = {0};
    dash_each_card(config, add_markdown, &md);
    for (int i = 0; i < md.n; i++) {
        if (!md.templates[i]) continue;
        cmd = cJSON_CreateObject();
        cJSON_AddStringToObject(cmd, "type", "render_template");
        cJSON_AddStringToObject(cmd, "template", md.templates[i]);
        cJSON_AddBoolToObject(cmd, "strict", false);
        subs[n_subs++] = ha_ws_subscribe(cmd, on_template, (void *)(intptr_t)i);
        cJSON_Delete(cmd);
    }
    // Forecasts: no longer an attribute, each weather card's entity is subscribed to.
    weather_list_t wl = {calloc(DASH_MAX_WEATHER, sizeof(dash_weather_t)), 0};
    if (wl.w) dash_each_card(config, add_weather, &wl);
    dash_lock();
    if (wl.w) memcpy(shared.weather, wl.w, sizeof(shared.weather));
    shared.n_weather = wl.n;
    shared.weather_gen++;
    dash_unlock();
    for (int i = 0; i < wl.n; i++) {
        cmd = cJSON_CreateObject();
        cJSON_AddStringToObject(cmd, "type", "weather/subscribe_forecast");
        cJSON_AddStringToObject(cmd, "entity_id", wl.w[i].entity);
        cJSON_AddStringToObject(cmd, "forecast_type", wl.w[i].hourly ? "hourly" : "daily");
        subs[n_subs++] = ha_ws_subscribe(cmd, on_forecast, (void *)(intptr_t)i);
        cJSON_Delete(cmd);
    }
    free(wl.w);
    printf("DASH loaded%s%s: %d views, %d entities, %d markdown cards\n", board[0] ? " " : "", board, dash_view_count(config), n, md.n);
    dash_lock();
    cJSON_Delete(shared.pending);   // a configuration the screen never took
    shared.pending = config;
    snprintf(shared.pending_board, sizeof(shared.pending_board), "%s", board);
    shared.config_gen++;
    shared.problem[0] = 0;
    dash_unlock();
    return true;
}

// ---------------------------------------------------------------- actions
static void perform(cJSON *a) {
    const cJSON *act = cJSON_GetObjectItemCaseSensitive(a, "perform_action");
    if (!cJSON_IsString(act)) act = cJSON_GetObjectItemCaseSensitive(a, "service");
    const char *dot = cJSON_IsString(act) ? strchr(act->valuestring, '.') : NULL;
    if (!dot) return;
    cJSON *cmd = cJSON_CreateObject();
    cJSON_AddStringToObject(cmd, "type", "call_service");
    char domain[48];
    snprintf(domain, sizeof(domain), "%.*s", (int)(dot - act->valuestring), act->valuestring);
    cJSON_AddStringToObject(cmd, "domain", domain);
    cJSON_AddStringToObject(cmd, "service", dot + 1);
    const cJSON *target = cJSON_GetObjectItemCaseSensitive(a, "target");
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(a, "data");
    if (!data) data = cJSON_GetObjectItemCaseSensitive(a, "service_data");
    if (cJSON_IsObject(target)) cJSON_AddItemToObject(cmd, "target", cJSON_Duplicate(target, true));
    if (cJSON_IsObject(data)) cJSON_AddItemToObject(cmd, "service_data", cJSON_Duplicate(data, true));
    ha_msg_t m;
    bool ok = ha_ws_request_obj(cmd, &m, 10000);
    printf("DASH %s.%s %s%s%s\n", domain, dot + 1, ok ? "done" : "failed", ok ? "" : ": ", ok ? "" : m.error_message);
    ha_msg_free(&m);
    cJSON_Delete(cmd);
}

// ---------------------------------------------------------------- cameras
// One camera that is due, if any: the one on screen fetched longest ago.
static void fetch_camera(void) {
    char entity[72] = "";
    int w = 0, h = 0, slot = -1;
    int64_t now = esp_timer_get_time(), oldest = INT64_MAX;
    dash_lock();
    for (int i = 0; i < shared.n_cameras; i++) {
        dash_camera_t *c = &shared.cameras[i];
        if (!c->wanted || c->ready || (c->fetched_us && now - c->fetched_us < CAMERA_EVERY_US)) continue;
        if (c->fetched_us < oldest) { oldest = c->fetched_us; slot = i; }
    }
    if (slot >= 0) {
        dash_camera_t *c = &shared.cameras[slot];
        c->fetched_us = now;
        snprintf(entity, sizeof(entity), "%s", c->entity); w = c->w; h = c->h;
    }
    dash_unlock();
    if (slot < 0) return;
    size_t len;
    int status;
    uint8_t *jpg = camera_still(entity, w, h, &len, &status, false);
    if (!jpg && camera_view_wanted()) {   // a live view was opened: it goes first
        dash_lock();
        shared.cameras[slot].fetched_us = 0;
        dash_unlock();
        return;
    }
    int64_t t0 = esp_timer_get_time();
    uint16_t *px = jpg ? camera_decode_cover(jpg, len, w, h) : NULL;
    if (jpg) printf("DASH picture %d: %u bytes, %s %dx%d in %d ms\n", slot, (unsigned)len, px ? "shown at" : "could not decode",
                    w, h, (int)((esp_timer_get_time() - t0) / 1000));
    free(jpg);
    dash_lock();
    dash_camera_t *c = &shared.cameras[slot];
    if (!strcmp(c->entity, entity) && c->w == w && c->h == h) {
        c->failed = !px;
        if (px) { free(c->ready); c->ready = px; px = NULL; }
        shared.camera_gen++;
    }
    dash_unlock();
    free(px);
    if (!jpg) printf("DASH picture %d: HTTP %d\n", slot, status);
}

// ---------------------------------------------------------------- the task
static void dash_task(void *arg) {
    unsigned seen_attempts = 0;
    bool loaded = false;
    for (;;) {
        camera_view_run();   // a live view, until it closes
        if (!ha_ws_ready()) {
            loaded = false;
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
            continue;
        }
        // A new connection (or a lost subscription, or an edit in Home Assistant): load it all again.
        if (!loaded || ha_ws_attempts() != seen_attempts || links_lost || reload) {
            seen_attempts = ha_ws_attempts();
            links_lost = reload = false;
            loaded = load();
            if (!loaded) { ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(30000)); continue; }
        }
        cJSON *a = NULL;
        while (xQueueReceive(actions, &a, 0) == pdTRUE) { perform(a); cJSON_Delete(a); }
        static int64_t last_camera;
        if (esp_timer_get_time() - last_camera >= CAMERA_GAP_MS * 1000LL) {
            fetch_camera();
            last_camera = esp_timer_get_time();
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(200));   // or a tap / a new camera on screen
    }
}

void dash_start(void) {
    lock = xSemaphoreCreateMutex();
    dash_chosen(shared.board, sizeof(shared.board));
    actions = xQueueCreate(8, sizeof(cJSON *));
    dash_entity_t *buf = heap_caps_calloc(MAX_ENTITIES, sizeof(dash_entity_t), MALLOC_CAP_SPIRAM);
    dash_store_init(&shared.store, buf, buf ? MAX_ENTITIES : 0);
    task_in_lp(dash_task, "dash", 8192, 4, &task, tskNO_AFFINITY);
}
