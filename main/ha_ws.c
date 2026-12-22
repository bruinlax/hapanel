#include "stacks.h"
#include "ha_ws.h"
#include "tailnet.h"
#include "ha_ws_table.h"
#include "ha_auth.h"
#include "oauth.h"
#include "status.h"
#include "net.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_websocket_client.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#define MAX_MESSAGE (256 * 1024)   // a dashboard configuration can be large

// Two locks. `lock` (recursive) guards the handler table and is held while a handler runs: once ha_ws_forget(id)
// returns, that handler is not running and never will be, so a caller may free what ctx points to. `client_lock`
// guards the client pointer and the count of sends in progress: close_client() takes the pointer away, waits for
// those sends to finish, and only then stops and destroys the client.
static esp_websocket_client_handle_t client;
static SemaphoreHandle_t lock, client_lock;
static int client_users;
static EventGroupHandle_t events;
#define EV_CONNECTED BIT0
#define EV_AUTH_OK BIT1
#define EV_CLOSED BIT2
#define EV_AUTH_BAD BIT3
#define EV_RECONNECT BIT4
#define EV_PONG BIT5
static volatile bool ready;
static int next_id = 1;
static ws_table_t table;
static char *rx;            // one text message being assembled (PSRAM)
static size_t rx_len;
static bool rx_skip;

bool ha_ws_ready(void) { return ready; }
static volatile unsigned attempts;   // connection attempts finished (either way), for the phone page's result
unsigned ha_ws_attempts(void) { return attempts; }
void ha_ws_reconnect(void) { xEventGroupSetBits(events, EV_RECONNECT); }

#define LOCK() xSemaphoreTakeRecursive(lock, portMAX_DELAY)
#define UNLOCK() xSemaphoreGiveRecursive(lock)

int ha_ws_next_id(void) {
    LOCK();
    int id = next_id++;
    UNLOCK();
    return id;
}

// The client for one send, counted so close_client() waits for it; NULL when there is none.
static esp_websocket_client_handle_t use_client(void) {
    xSemaphoreTake(client_lock, portMAX_DELAY);
    esp_websocket_client_handle_t c = client;
    if (c) client_users++;
    xSemaphoreGive(client_lock);
    return c;
}

static void release_client(void) {
    xSemaphoreTake(client_lock, portMAX_DELAY);
    client_users--;
    xSemaphoreGive(client_lock);
}

static bool send_frame(bool text, const char *data, size_t len) {
    esp_websocket_client_handle_t c = use_client();
    if (!c) return false;
    bool ok = esp_websocket_client_is_connected(c) &&
              (text ? esp_websocket_client_send_text(c, data, len, pdMS_TO_TICKS(5000))
                    : esp_websocket_client_send_bin(c, data, len, pdMS_TO_TICKS(5000))) >= 0;
    release_client();
    return ok;
}

static bool send_text(const char *json) { return send_frame(true, json, strlen(json)); }

bool ha_ws_send_binary(const uint8_t *data, size_t len) { return ready && send_frame(false, (const char *)data, len); }

bool ha_ws_call(int id, const char *json, ha_ws_handler_t handler, void *ctx) {
    if (!ready) return false;
    LOCK();
    bool added = ws_table_add(&table, id, handler, ctx);
    UNLOCK();
    if (!added) { printf("HA call not sent: every handler slot is in use\n"); return false; }
    if (!send_text(json)) { ha_ws_forget(id); return false; }
    return true;
}

void ha_ws_forget(int id) {
    LOCK();   // waits for a handler of this id that is running now
    ws_table_remove(&table, id);
    UNLOCK();
}

unsigned ha_ws_handlers_in_use(void) {
    LOCK();
    int n = ws_table_count(&table);
    UNLOCK();
    return (unsigned)n;
}

typedef struct { SemaphoreHandle_t done; ha_msg_t *out; } waiter_t;
static void request_done(const ha_msg_t *m, void *ctx) {
    waiter_t *w = ctx;
    if (m->type != HA_MSG_RESULT) return;
    // Hand the caller its own copy (the message is freed when the handler returns).
    w->out->type = m->type; w->out->id = m->id; w->out->success = m->success;
    memcpy(w->out->error_code, m->error_code, sizeof(m->error_code));
    memcpy(w->out->error_message, m->error_message, sizeof(m->error_message));
    w->out->root = cJSON_Duplicate(m->root, true);
    w->out->result = cJSON_GetObjectItemCaseSensitive(w->out->root, "result");
    xSemaphoreGive(w->done);
}

bool ha_ws_request(const char *type, ha_msg_t *out, int timeout_ms) {
    memset(out, 0, sizeof(*out));
    int id = ha_ws_next_id();
    char *json = ha_msg_simple(id, type);
    waiter_t w = {.done = xSemaphoreCreateBinary(), .out = out};
    bool ok = json && w.done && ha_ws_call(id, json, request_done, &w) &&
              xSemaphoreTake(w.done, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
    ha_ws_forget(id);
    free(json);
    if (w.done) vSemaphoreDelete(w.done);
    if (!ok) ha_msg_free(out);
    return ok && out->success;
}

bool ha_ws_request_obj(cJSON *cmd, ha_msg_t *out, int timeout_ms) {
    memset(out, 0, sizeof(*out));
    int id = ha_ws_next_id();
    cJSON_DeleteItemFromObject(cmd, "id");
    cJSON_AddNumberToObject(cmd, "id", id);
    char *json = cJSON_PrintUnformatted(cmd);
    waiter_t w = {.done = xSemaphoreCreateBinary(), .out = out};
    bool ok = json && w.done && ha_ws_call(id, json, request_done, &w) &&
              xSemaphoreTake(w.done, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
    ha_ws_forget(id);
    cJSON_free(json);
    if (w.done) vSemaphoreDelete(w.done);
    if (!ok) ha_msg_free(out);
    return ok && out->success;
}

int ha_ws_subscribe(cJSON *cmd, ha_ws_handler_t handler, void *ctx) {
    int id = ha_ws_next_id();
    cJSON_DeleteItemFromObject(cmd, "id");
    cJSON_AddNumberToObject(cmd, "id", id);
    char *json = cJSON_PrintUnformatted(cmd);
    bool ok = json && ha_ws_call(id, json, handler, ctx);
    cJSON_free(json);
    return ok ? id : 0;
}

static void dispatch(const char *text, size_t len) {
    ha_msg_t m;
    if (!ha_msg_parse(text, len, &m)) return;
    switch (m.type) {
    case HA_MSG_AUTH_OK: xEventGroupSetBits(events, EV_AUTH_OK); break;
    case HA_MSG_AUTH_INVALID: xEventGroupSetBits(events, EV_AUTH_BAD); break;
    case HA_MSG_PONG: xEventGroupSetBits(events, EV_PONG); break;
    case HA_MSG_RESULT:
    case HA_MSG_EVENT: {
        ha_ws_handler_t fn; void *ctx;
        LOCK();   // held while the handler runs: see the locks above
        if (ws_table_find(&table, m.id, &fn, &ctx)) fn(&m, ctx);
        UNLOCK();
        break;
    }
    default: break;
    }
    ha_msg_free(&m);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    esp_websocket_event_data_t *d = data;
    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED: xEventGroupSetBits(events, EV_CONNECTED); break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
    case WEBSOCKET_EVENT_ERROR: xEventGroupSetBits(events, EV_CLOSED); break;
    case WEBSOCKET_EVENT_DATA:
        // Text frames may arrive in pieces (payload_offset / payload_len); a continuation keeps op_code 0.
        if (d->op_code == 0x1 || (d->op_code == 0x0 && rx_len)) {
            if (d->payload_offset == 0) { rx_len = 0; rx_skip = d->payload_len >= MAX_MESSAGE; }
            if (!rx_skip && rx_len + d->data_len < MAX_MESSAGE) {
                memcpy(rx + rx_len, d->data_ptr, d->data_len);
                rx_len += d->data_len;
            }
            if (d->payload_offset + d->data_len >= d->payload_len) {
                if (!rx_skip) dispatch(rx, rx_len);
                else printf("HA message of %d bytes ignored (too large)\n", d->payload_len);
                rx_len = 0;
            }
        } else if (d->op_code == 0x8) xEventGroupSetBits(events, EV_CLOSED);
        break;
    default: break;
    }
}

static void fail_handlers(void) {
    // Every id belonged to the connection that is gone: empty the table, then tell each module with a synthetic
    // error event for its id (under the lock, so a waiter that gives up meanwhile cannot free its ctx under us).
    static ws_slot_t gone[WS_TABLE_SLOTS];   // only the websocket task gets here
    LOCK();
    int n = ws_table_take_all(&table, gone);
    for (int i = 0; i < n; i++) {
        char json[160];
        snprintf(json, sizeof(json), "{\"id\":%d,\"type\":\"event\",\"event\":{\"type\":\"error\",\"data\":"
                 "{\"code\":\"disconnected\",\"message\":\"Connection to Home Assistant lost\"}}}", gone[i].id);
        ha_msg_t m;
        if (ha_msg_parse(json, strlen(json), &m)) { gone[i].fn(&m, gone[i].ctx); ha_msg_free(&m); }
    }
    UNLOCK();
}

static void set_state(ha_state_t st, const char *err) {
    status_t *s = status_edit();
    s->ha = st;
    snprintf(s->ha_error, sizeof(s->ha_error), "%s", err ? err : "");
    status_done();
}

static void close_client(void) {
    ready = false;
    xSemaphoreTake(client_lock, portMAX_DELAY);
    esp_websocket_client_handle_t c = client;
    client = NULL;   // no new send can start
    xSemaphoreGive(client_lock);
    for (int i = 0; i < 1500; i++) {   // sends time out after 5 s; give them 15
        xSemaphoreTake(client_lock, portMAX_DELAY);
        int users = client_users;
        xSemaphoreGive(client_lock);
        if (!users) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (c) {
        esp_websocket_client_stop(c);
        esp_websocket_client_destroy(c);
    }
    fail_handlers();
}

// Connect, authenticate, then keep the link alive with a ping every 30 s until it drops or a new sign-in arrives.
#define VPN_WAIT_S 60
static int64_t net_since;   // when the network came up (0: it is down)
ha_wait_t ha_ws_waiting(void) {
    if (!net_has_ip()) { net_since = 0; return HA_WAIT_NETWORK; }
    if (!net_since) net_since = esp_timer_get_time();
    if (tailnet_on() && strcmp(tailnet_state(), "connected") && esp_timer_get_time() - net_since < VPN_WAIT_S * 1000000LL)
        return HA_WAIT_VPN;
    return HA_WAIT_NONE;
}

static void ws_task(void *arg) {
    int backoff = 2;
    char *token = malloc(1024);
    if (!token) { printf("HA websocket: no memory\n"); vTaskSuspend(NULL); }
    for (;;) {
        xEventGroupClearBits(events, EV_RECONNECT);
        char base_url[128], uri[160];
        if (!ha_auth_base(base_url, sizeof(base_url)) || ha_ws_waiting() != HA_WAIT_NONE) {   // nothing to sign in to, or not yet
            xEventGroupWaitBits(events, EV_RECONNECT, pdTRUE, pdFALSE, pdMS_TO_TICKS(2000));
            continue;
        }
        status_t st; status_get(&st);
        if (!ha_auth_token(token, 1024)) {
            status_get(&st);
            // Refused sign-in: wait for a new one (or retry rarely). Unreachable: back off.
            int wait = st.ha == HA_AUTH_FAILED ? 300 : backoff;
            attempts++;
            backoff = backoff * 2 > 60 ? 60 : backoff * 2;
            xEventGroupWaitBits(events, EV_RECONNECT, pdTRUE, pdFALSE, pdMS_TO_TICKS(wait * 1000));
            continue;
        }
        ha_ws_url(base_url, uri, sizeof(uri));
        set_state(HA_CONNECTING, NULL);
        esp_websocket_client_config_t cfg = {.uri = uri, .buffer_size = 4096, .task_stack = 8192,
                                             .disable_auto_reconnect = true, .network_timeout_ms = 10000,
                                             .crt_bundle_attach = esp_crt_bundle_attach};
        esp_websocket_client_handle_t c = esp_websocket_client_init(&cfg);
        xEventGroupClearBits(events, EV_CONNECTED | EV_AUTH_OK | EV_CLOSED | EV_AUTH_BAD | EV_PONG);
        if (!c) { vTaskDelay(pdMS_TO_TICKS(5000)); continue; }
        esp_websocket_register_events(c, WEBSOCKET_EVENT_ANY, on_event, NULL);
        xSemaphoreTake(client_lock, portMAX_DELAY);
        client = c;
        xSemaphoreGive(client_lock);
        esp_websocket_client_start(c);
        EventBits_t b = xEventGroupWaitBits(events, EV_CONNECTED | EV_CLOSED, pdFALSE, pdFALSE, pdMS_TO_TICKS(15000));
        bool ok = false, refused = false;
        if (b & EV_CONNECTED && !(b & EV_CLOSED)) {
            char *auth = ha_msg_auth(token);
            ok = auth && send_text(auth);
            if (auth) { memset(auth, 0, strlen(auth)); free(auth); }
            b = ok ? xEventGroupWaitBits(events, EV_AUTH_OK | EV_AUTH_BAD | EV_CLOSED, pdFALSE, pdFALSE, pdMS_TO_TICKS(10000)) : 0;
            ok = (b & EV_AUTH_OK) != 0;
            if (b & EV_AUTH_BAD) { refused = true; ha_auth_token_rejected(); printf("HA websocket: token refused\n"); }
        }
        memset(token, 0, 1024);
        if (!ok) {
            printf("HA websocket: could not connect to %s\n", base_url);
            close_client();
            if (!refused) set_state(HA_UNREACHABLE, "unreachable");   // a refused token keeps its own state
            attempts++;
            xEventGroupWaitBits(events, EV_RECONNECT, pdFALSE, pdFALSE, pdMS_TO_TICKS(backoff * 1000));   // or a new sign-in
            backoff = backoff * 2 > 60 ? 60 : backoff * 2;
            continue;
        }
        backoff = 2;
        ready = true;
        {   // who the panel is signed in as, for the phone page ("Connected ... as <name>")
            ha_msg_t m;
            const cJSON *name = ha_ws_request("auth/current_user", &m, 5000) ? cJSON_GetObjectItem(m.result, "name") : NULL;
            status_t *s = status_edit();
            snprintf(s->ha_user, sizeof(s->ha_user), "%s", cJSON_IsString(name) ? name->valuestring : "");
            status_done();
            ha_msg_free(&m);
        }
        set_state(HA_CONNECTED, NULL);
        attempts++;
        printf("HA connected to %s\n", base_url);
        for (;;) {
            b = xEventGroupWaitBits(events, EV_CLOSED | EV_RECONNECT, pdFALSE, pdFALSE, pdMS_TO_TICKS(30000));
            if (b & (EV_CLOSED | EV_RECONNECT)) break;
            xEventGroupClearBits(events, EV_PONG);
            char *ping = ha_msg_simple(ha_ws_next_id(), "ping");
            bool sent = ping && send_text(ping);
            free(ping);
            if (!sent || !(xEventGroupWaitBits(events, EV_PONG | EV_CLOSED, pdFALSE, pdFALSE, pdMS_TO_TICKS(10000)) & EV_PONG))
                break;
        }
        printf("HA disconnected\n");
        close_client();
        set_state(HA_CONNECTING, NULL);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void ha_ws_start(void) {
    lock = xSemaphoreCreateRecursiveMutex();
    client_lock = xSemaphoreCreateMutex();
    events = xEventGroupCreate();
    rx = heap_caps_malloc(MAX_MESSAGE, MALLOC_CAP_SPIRAM);
    if (!lock || !client_lock || !events || !rx) { printf("HA websocket: no memory, not started\n"); return; }
    task_in_lp(ws_task, "ha_ws", 6144, 5, NULL, tskNO_AFFINITY);
}
