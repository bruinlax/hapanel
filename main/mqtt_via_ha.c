// MQTT through Home Assistant's own connection (see mqtt_via_ha.h). One task: it (re)subscribes whenever the
// websocket comes up, sends queued publishes as mqtt.publish actions one at a time, and hands received messages to
// the caller. Websocket handlers only copy and queue: they run on the websocket task.
#include "mqtt_via_ha.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "cJSON.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "ha_ws.h"

static const char *TAG = "mqtt_via_ha";
#define MAX_TOPICS 4
#define QUEUE_LEN 16
#define MAX_PAYLOAD 8192

typedef enum { ITEM_PUBLISH, ITEM_MESSAGE, ITEM_STOP } item_kind_t;
typedef struct { item_kind_t kind; bool retain; char *topic; char *payload; size_t len; } item_t;

static QueueHandle_t s_queue;
static SemaphoreHandle_t s_done;              // given when the task has ended
static EventGroupHandle_t s_events;
#define EV_RESULT_OK BIT0
#define EV_RESULT_ERR BIT1
#define EV_LOST BIT2
static const char *const *s_topics;
static int s_n_topics;
static int s_sub_ids[MAX_TOPICS];
static via_ha_message_fn s_on_message;
static via_ha_up_fn s_on_up;
static volatile bool s_up, s_running, s_alive;   // s_alive: a task exists (it may still be ending)
static volatile int s_result_id;               // whose result set the event bits
static char s_err[48];

static void free_item(item_t *it) { free(it->topic); free(it->payload); }

static bool queue_copy(item_kind_t kind, const char *topic, size_t tlen, const char *payload, size_t len, bool retain)
{
    if (!s_queue || len > MAX_PAYLOAD) return false;
    item_t it = {.kind = kind, .retain = retain, .len = len};
    it.topic = malloc(tlen + 1);
    it.payload = malloc(len + 1);
    if (!it.topic || !it.payload) { free_item(&it); return false; }
    memcpy(it.topic, topic, tlen); it.topic[tlen] = 0;
    if (len) memcpy(it.payload, payload, len);
    it.payload[len] = 0;
    if (xQueueSend(s_queue, &it, 0) != pdTRUE) { free_item(&it); return false; }
    return true;
}

bool via_ha_publish(const char *topic, const char *payload, size_t len, bool retain)
{
    if (!s_up || !topic || (!payload && len)) return false;
    return queue_copy(ITEM_PUBLISH, topic, strlen(topic), payload ? payload : "", len, retain);
}

// Results of our own requests (subscribe, publish): wake the task.
static void result_handler(const ha_msg_t *m, void *ctx)
{
    if (m->type != HA_MSG_RESULT) return;
    s_result_id = (int)(intptr_t)ctx;
    if (!m->success) snprintf(s_err, sizeof(s_err), "%s", m->error_code[0] ? m->error_code : "refused");
    xEventGroupSetBits(s_events, m->success ? EV_RESULT_OK : EV_RESULT_ERR);
}

// A subscription: its result once, then one event per message, or a synthetic error when the link drops.
static void sub_handler(const ha_msg_t *m, void *ctx)
{
    if (m->type == HA_MSG_RESULT) { result_handler(m, ctx); return; }
    if (m->type != HA_MSG_EVENT || !m->event) return;
    const cJSON *type = cJSON_GetObjectItem(m->event, "type");
    if (cJSON_IsString(type) && !strcmp(type->valuestring, "error")) {
        xEventGroupSetBits(s_events, EV_LOST);
        return;
    }
    const char *topic = cJSON_GetStringValue(cJSON_GetObjectItem(m->event, "topic"));
    const char *payload = cJSON_GetStringValue(cJSON_GetObjectItem(m->event, "payload"));
    if (topic && payload) queue_copy(ITEM_MESSAGE, topic, strlen(topic), payload, strlen(payload), false);
}

// Send json with id and wait for its result.
static bool call_and_wait(int id, const char *json, ha_ws_handler_t fn, bool keep)
{
    xEventGroupClearBits(s_events, EV_RESULT_OK | EV_RESULT_ERR);
    s_result_id = 0;
    if (!ha_ws_call(id, json, fn, (void *)(intptr_t)id)) { snprintf(s_err, sizeof(s_err), "not connected"); return false; }
    EventBits_t b = 0;
    TickType_t until = xTaskGetTickCount() + pdMS_TO_TICKS(8000);
    do {   // only this request's result counts
        TickType_t now = xTaskGetTickCount();
        b = xEventGroupWaitBits(s_events, EV_RESULT_OK | EV_RESULT_ERR, pdTRUE, pdFALSE, until > now ? until - now : 0);
    } while (b && s_result_id != id && xTaskGetTickCount() < until);
    if (s_result_id != id) b = 0;
    if (!(b & EV_RESULT_OK)) {
        if (!(b & EV_RESULT_ERR)) snprintf(s_err, sizeof(s_err), "no answer");
        ha_ws_forget(id);
        return false;
    }
    if (!keep) ha_ws_forget(id);
    return true;
}

static void ignore_result(const ha_msg_t *m, void *ctx) { (void)m; (void)ctx; }

// Forget our subscriptions, and end them in Home Assistant while the socket is up (unsubscribe_events ends any
// subscription by its id). The answer is not awaited.
static void unsubscribe_all(void)
{
    for (int i = 0; i < s_n_topics; i++) {
        if (!s_sub_ids[i]) continue;
        ha_ws_forget(s_sub_ids[i]);
        if (ha_ws_ready()) {
            char json[96];
            int id = ha_ws_next_id();
            snprintf(json, sizeof(json), "{\"id\":%d,\"type\":\"unsubscribe_events\",\"subscription\":%d}", id, s_sub_ids[i]);
            if (ha_ws_call(id, json, ignore_result, NULL)) ha_ws_forget(id);
        }
        s_sub_ids[i] = 0;
    }
}

static bool subscribe_all(void)
{
    for (int i = 0; i < s_n_topics; i++) {
        int id = ha_ws_next_id();
        cJSON *o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "id", id);
        cJSON_AddStringToObject(o, "type", "mqtt/subscribe");
        cJSON_AddStringToObject(o, "topic", s_topics[i]);
        cJSON_AddNumberToObject(o, "qos", 1);
        char *json = cJSON_PrintUnformatted(o);
        cJSON_Delete(o);
        bool ok = json && call_and_wait(id, json, sub_handler, true);
        free(json);
        if (!ok) { unsubscribe_all(); return false; }
        s_sub_ids[i] = id;
    }
    return true;
}

static void publish_now(const item_t *it)
{
    int id = ha_ws_next_id();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "id", id);
    cJSON_AddStringToObject(o, "type", "call_service");
    cJSON_AddStringToObject(o, "domain", "mqtt");
    cJSON_AddStringToObject(o, "service", "publish");
    cJSON *d = cJSON_AddObjectToObject(o, "service_data");
    cJSON_AddStringToObject(d, "topic", it->topic);
    cJSON_AddStringToObject(d, "payload", it->payload);
    cJSON_AddNumberToObject(d, "qos", 1);
    cJSON_AddBoolToObject(d, "retain", it->retain);
    char *json = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (!json || !call_and_wait(id, json, result_handler, false)) ESP_LOGW(TAG, "publish failed: %s", s_err);
    free(json);
}

static void set_up(bool up, const char *why)
{
    if (up == s_up) return;
    s_up = up;
    if (s_on_up) s_on_up(up, why);
}

static void task(void *arg)
{
    (void)arg;
    unsigned seen_attempts = ~0u;
    TickType_t retry_at = 0;
    while (s_running) {
        if (xEventGroupGetBits(s_events) & EV_LOST) {
            xEventGroupClearBits(s_events, EV_LOST);
            unsubscribe_all();
            set_up(false, "Home Assistant connection lost");
        }
        if (!ha_ws_ready()) {
            if (s_up) { unsubscribe_all(); set_up(false, "Home Assistant not connected"); }
        } else if (!s_up && (ha_ws_attempts() != seen_attempts || xTaskGetTickCount() >= retry_at)) {
            seen_attempts = ha_ws_attempts();
            if (subscribe_all()) {
                set_up(true, NULL);
            } else {
                retry_at = xTaskGetTickCount() + pdMS_TO_TICKS(60000);
                // "unauthorized": the sign-in is not an administrator; "not_found"/"unknown_command": no MQTT in HA
                ESP_LOGW(TAG, "cannot subscribe through Home Assistant: %s", s_err);
                const char *why = !strcmp(s_err, "unauthorized")  ? "needs an administrator sign-in"
                                  : !strcmp(s_err, "not connected") ? "Home Assistant not connected"
                                  : !strcmp(s_err, "no answer")     ? "Home Assistant did not answer"
                                                                    : "Home Assistant has no MQTT set up";
                if (s_on_up) s_on_up(false, why);
            }
        }
        item_t it;
        if (xQueueReceive(s_queue, &it, pdMS_TO_TICKS(1000)) != pdTRUE) continue;
        if (it.kind == ITEM_PUBLISH && s_up) publish_now(&it);
        else if (it.kind == ITEM_MESSAGE && s_on_message) s_on_message(it.topic, strlen(it.topic), it.payload, it.len);
        free_item(&it);
    }
    unsubscribe_all();
    set_up(false, "off");
    item_t it;
    while (xQueueReceive(s_queue, &it, 0) == pdTRUE) free_item(&it);
    s_alive = false;
    xSemaphoreGive(s_done);
    vTaskDelete(NULL);
}

void via_ha_start(const char *const *topics, int n_topics, via_ha_message_fn on_message, via_ha_up_fn on_up)
{
    if (s_running) return;
    if (!s_queue) s_queue = xQueueCreate(QUEUE_LEN, sizeof(item_t));
    if (!s_events) s_events = xEventGroupCreate();
    if (!s_done) s_done = xSemaphoreCreateBinary();
    if (!s_queue || !s_events || !s_done) { ESP_LOGE(TAG, "no memory"); return; }
    // A task told to stop may still be finishing a request: never run two.
    if (s_alive && xSemaphoreTake(s_done, pdMS_TO_TICKS(60000)) != pdTRUE) {
        ESP_LOGE(TAG, "the previous task has not ended; not starting another");
        return;
    }
    s_alive = true;
    xEventGroupClearBits(s_events, EV_LOST);
    s_topics = topics;
    s_n_topics = n_topics > MAX_TOPICS ? MAX_TOPICS : n_topics;
    s_on_message = on_message;
    s_on_up = on_up;
    s_running = true;
    if (xTaskCreate(task, "mqtt_via_ha", 6144, NULL, 4, NULL) != pdPASS) { s_running = s_alive = false; ESP_LOGE(TAG, "no memory"); }
}

void via_ha_stop(void)
{
    if (!s_running) return;
    s_running = false;            // the task notices within a second (or after a request's 8 s limit) and ends
    if (xSemaphoreTake(s_done, pdMS_TO_TICKS(60000)) != pdTRUE) ESP_LOGW(TAG, "still ending; a new start waits for it");
}
