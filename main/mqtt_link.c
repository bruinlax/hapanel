// The panel on the owner's MQTT broker (see mqtt_link.h): connects with the stored broker settings, announces the
// panel to Home Assistant (discovery, built by ha_mqtt.c), keeps its state topic current, and hands commands to the
// firmware through the hooks. Off until a broker is configured. The password is never logged.
#include "mqtt_link.h"
#include <stdlib.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mqtt_client.h"
#include "mqtt_via_ha.h"
#include "store.h"

static const char *TAG = "mqtt";

// Store keys (NVS: at most 15 characters).
#define K_URI "mq_uri"
#define K_USER "mq_user"
#define K_PASS "mq_pass"
#define K_NAME "mq_name"
#define K_CAMERA "mq_camera"
#define K_VIA "mq_via"         // 1: through Home Assistant's own connection, no broker login

static mqtt_link_hooks_t s_hooks;
static bool s_started;
static SemaphoreHandle_t s_lock;
static esp_mqtt_client_handle_t s_client;
static char s_id[HA_MQTT_ID_LEN];
static const char *s_status = "off";
static bool s_connected, s_camera_live;
static bool s_via;                      // the current link goes through Home Assistant
static char s_cmd_topic[HA_MQTT_TOPIC_MAX];
static const char *s_via_topics[1];

static void lock(void) { xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_lock); }

bool mqtt_link_camera_allowed(void) { return store_get_int(K_CAMERA, 0) == 1; }
const char *mqtt_link_status(void) { return s_status; }

bool mqtt_link_has_password(void)
{
    char p[2];
    return store_get_str(K_PASS, p, sizeof(p)) && p[0];
}

void mqtt_link_settings(char *uri, size_t uri_size, char *username, size_t user_size, char *name, size_t name_size)
{
    if (!store_get_str(K_URI, uri, uri_size)) uri[0] = 0;
    if (!store_get_str(K_USER, username, user_size)) username[0] = 0;
    if (!store_get_str(K_NAME, name, name_size)) name[0] = 0;
}

// Lock order: the hooks may take the display lock, and the dashboard may call mqtt_link_state_changed() while it
// holds the display lock. So no hook is ever called with s_lock held.

// Whether a picture can leave the panel; tells the screen when that changes. Takes the lock itself.
static void refresh_camera(void)
{
    lock();
    bool live = s_connected && s_hooks.snapshot && mqtt_link_camera_allowed();
    bool changed = live != s_camera_live;
    s_camera_live = live;
    unlock();
    if (changed && s_hooks.camera_indicator) s_hooks.camera_indicator(live, s_hooks.ctx);
}

// Called with the lock held. Queued, sent by the MQTT task: a caller on the screen's task never waits for the network.
static void publish_locked(const char *topic, const char *data, int len, bool retain)
{
    if (!s_connected) return;
    if (s_via) via_ha_publish(topic, data, len ? (size_t)len : strlen(data), retain);   // only queues
    else if (s_client) esp_mqtt_client_enqueue(s_client, topic, data, len, 1, retain, true);
}

static void publish(const char *topic, const char *data, int len, bool retain)
{
    lock();
    publish_locked(topic, data, len, retain);
    unlock();
}

static void announce(void)
{
    if (!s_connected) return;
    static char titles[MQTT_LINK_MAX_VIEWS][HA_MQTT_VIEW_MAX];   // only the MQTT task and the caller of
    const char *views[MQTT_LINK_MAX_VIEWS];                     // mqtt_link_views_changed() get here
    int n = s_hooks.views ? s_hooks.views(titles, MQTT_LINK_MAX_VIEWS, s_hooks.ctx) : 0;
    if (n < 0) n = 0;
    if (n > MQTT_LINK_MAX_VIEWS) n = MQTT_LINK_MAX_VIEWS;
    for (int i = 0; i < n; i++) {
        titles[i][HA_MQTT_VIEW_MAX - 1] = 0;
        views[i] = titles[i];
    }
    char name[48];
    if (!store_get_str(K_NAME, name, sizeof(name)) || !ha_mqtt_valid_name(name)) strcpy(name, "Panel");
    ha_mqtt_device_t dev = {.id = s_id, .name = name, .sw_version = esp_app_get_description()->version,
                            .views = views, .n_views = n, .camera = s_hooks.snapshot && mqtt_link_camera_allowed(),
                            .no_availability = s_via};
    char topic[HA_MQTT_TOPIC_MAX];
    char *json = ha_mqtt_discovery(&dev);
    if (json && ha_mqtt_discovery_topic(s_id, topic, sizeof(topic))) publish(topic, json, 0, true);
    free(json);
}

static void publish_state(void)
{
    if (!s_connected) return;
    panel_state_t st = {0};
    s_hooks.state(&st, s_hooks.ctx);
    st.camera_live = s_camera_live;
    char topic[HA_MQTT_TOPIC_MAX];
    char *json = ha_mqtt_state(&st);
    if (json && ha_mqtt_topic(s_id, "state", topic, sizeof(topic))) publish(topic, json, 0, true);
    free(json);
}

void mqtt_link_state_changed(void)
{
    if (s_started) publish_state();
}

void mqtt_link_views_changed(void)
{
    if (s_started) announce();
}

static void snapshot(void)
{
    if (!s_camera_live) {
        ESP_LOGI(TAG, "snapshot refused: the camera is not allowed");
        return;
    }
    uint8_t *jpeg = NULL;
    size_t len = 0;
    if (!s_hooks.snapshot(&jpeg, &len, s_hooks.ctx) || !jpeg || !len) {
        free(jpeg);
        return;
    }
    char topic[HA_MQTT_TOPIC_MAX];
    if (ha_mqtt_topic(s_id, "camera", topic, sizeof(topic))) publish(topic, (const char *)jpeg, (int)len, false);
    free(jpeg);
}

// Runs on the MQTT task (or the through-Home-Assistant task), without the lock.
static void on_message(const char *topic, size_t topic_len, const char *data, size_t data_len)
{
    if (topic_len == strlen(HA_MQTT_DISCOVERY_PREFIX "/status") &&
        !strncmp(topic, HA_MQTT_DISCOVERY_PREFIX "/status", topic_len)) {
        if (data_len == 6 && !strncmp(data, "online", 6)) {   // Home Assistant restarted: announce again
            announce();
            publish_state();
        }
        return;
    }
    char name[24];
    panel_cmd_t cmd;
    if (!ha_mqtt_command_of(s_id, topic, (int)topic_len, name, sizeof(name))) return;
    if (!panel_cmd_parse(name, data, (int)data_len, &cmd)) {
        ESP_LOGW(TAG, "ignored command %s (%u bytes)", name, (unsigned)data_len);   // never the payload: it may be private
        return;
    }
    ESP_LOGI(TAG, "command %s", name);
    if (cmd.kind == PANEL_CMD_SNAPSHOT) snapshot();
    else s_hooks.apply(&cmd, s_hooks.ctx);
    publish_state();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_mqtt_event_handle_t ev = data;
    char topic[HA_MQTT_TOPIC_MAX];
    lock();
    if (!s_client || ev->client != s_client) {         // a client being replaced
        unlock();
        return;
    }
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        s_connected = true;
        s_status = "connected";
        if (ha_mqtt_topic(s_id, "status", topic, sizeof(topic))) publish_locked(topic, "online", 0, true);
        if (ha_mqtt_topic(s_id, "cmd/+", topic, sizeof(topic))) esp_mqtt_client_subscribe(s_client, topic, 1);
        esp_mqtt_client_subscribe(s_client, HA_MQTT_DISCOVERY_PREFIX "/status", 1);
        unlock();
        ESP_LOGI(TAG, "connected");
        refresh_camera();
        announce();
        publish_state();
        return;
    case MQTT_EVENT_DISCONNECTED:
        s_connected = false;
        if (strcmp(s_status, "off") && strncmp(s_status, "refused", 7)) s_status = "connecting";
        unlock();
        refresh_camera();
        return;
    case MQTT_EVENT_ERROR:
        if (ev->error_handle && ev->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
            s_status = "refused (user name or password)";
            ESP_LOGW(TAG, "broker refused the login (code %d)", ev->error_handle->connect_return_code);
        } else if (ev->error_handle && ev->error_handle->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT) {
            s_status = "unreachable";
        }
        unlock();
        return;
    case MQTT_EVENT_DATA:
        unlock();
        if (ev->current_data_offset == 0 && ev->data_len == ev->total_data_len)   // no command is that long
            on_message(ev->topic, (size_t)ev->topic_len, ev->data, (size_t)ev->data_len);
        return;
    default:
        unlock();
        return;
    }
}

// Through Home Assistant: the bridge task reports here, without the lock.
static void on_via_up(bool up, const char *why)
{
    lock();
    if (!s_via) {                                      // a bridge being stopped
        unlock();
        return;
    }
    s_connected = up;
    s_status = up ? "connected (through Home Assistant)" : why;
    unlock();
    if (up) ESP_LOGI(TAG, "connected through Home Assistant");
    else ESP_LOGW(TAG, "through Home Assistant: %s", why);
    refresh_camera();
    if (up) {
        announce();
        publish_state();
    }
}

// Called WITHOUT the lock (stopping a client waits for its task, which may be waiting for the lock). Stops any
// client, then starts one if a broker (or Home Assistant) is chosen. Never called from the MQTT or bridge task.
static void restart_client(void)
{
    lock();
    esp_mqtt_client_handle_t old = s_client;
    bool was_via = s_via;
    if (old && s_connected) {
        // A clean stop sends DISCONNECT, which cancels the last will: say "offline" ourselves, or Home Assistant
        // would keep showing the panel as available.
        char topic[HA_MQTT_TOPIC_MAX];
        ha_mqtt_topic(s_id, "status", topic, sizeof(topic));
        esp_mqtt_client_publish(old, topic, "offline", 7, 1, 1);
    }
    s_client = NULL;                                   // events from the old client are ignored from here on
    s_via = false;
    s_connected = false;
    unlock();
    refresh_camera();
    if (old) {
        esp_mqtt_client_stop(old);
        esp_mqtt_client_destroy(old);
    }
    if (was_via) via_ha_stop();
    if (store_get_int(K_VIA, 0) == 1) {
        lock();
        s_via = true;
        s_status = "connecting (through Home Assistant)";
        unlock();
        ha_mqtt_topic(s_id, "cmd/+", s_cmd_topic, sizeof(s_cmd_topic));
        s_via_topics[0] = s_cmd_topic;                 // Home Assistant restarting drops the socket: we re-announce
        via_ha_start(s_via_topics, 1, on_message, on_via_up);
        return;
    }
    lock();
    static char uri[160], user[64], pass[128], will_topic[HA_MQTT_TOPIC_MAX], client_id[32];
    if (!store_get_str(K_URI, uri, sizeof(uri)) || !ha_mqtt_valid_uri(uri)) {
        s_status = "off";
        unlock();
        return;
    }
    if (!store_get_str(K_USER, user, sizeof(user))) user[0] = 0;
    if (!store_get_str(K_PASS, pass, sizeof(pass))) pass[0] = 0;
    ha_mqtt_topic(s_id, "status", will_topic, sizeof(will_topic));
    snprintf(client_id, sizeof(client_id), HA_MQTT_TOPIC_ROOT "_%s", s_id);
    esp_mqtt_client_config_t cfg = {
        .broker.address.uri = uri,
        .credentials.client_id = client_id,
        .credentials.username = user[0] ? user : NULL,
        .credentials.authentication.password = pass[0] ? pass : NULL,
        .session.last_will = {.topic = will_topic, .msg = "offline", .msg_len = 7, .qos = 1, .retain = 1},
        .session.keepalive = 60,
    };
    if (!strncmp(uri, "mqtts://", 8)) cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
    s_client = esp_mqtt_client_init(&cfg);
    if (!s_client) {
        s_status = "unreachable";
        unlock();
        return;
    }
    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, on_event, NULL);
    s_status = "connecting";
    esp_mqtt_client_start(s_client);
    unlock();
    ESP_LOGI(TAG, "connecting to the broker");   // never the address with credentials, never the password
}

void mqtt_link_start(const mqtt_link_hooks_t *hooks)
{
    if (s_started || !hooks || !hooks->apply || !hooks->state) return;
    if (hooks->snapshot && !hooks->camera_indicator) {
        ESP_LOGE(TAG, "a snapshot hook needs a camera indicator: camera left out");
    }
    s_lock = xSemaphoreCreateMutex();
    s_hooks = *hooks;
    if (s_hooks.snapshot && !s_hooks.camera_indicator) s_hooks.snapshot = NULL;
    uint8_t mac[6] = {0};
    esp_efuse_mac_get_default(mac);
    ha_mqtt_id_from_mac(mac, s_id);
    s_started = true;
    restart_client();
}

const char *mqtt_link_configure(const char *uri, const char *username, const char *password, const char *device_name)
{
    store_erase(K_VIA);
    if (!uri || !uri[0]) {
        store_erase(K_URI);
        store_erase(K_USER);
        store_erase(K_PASS);
    } else {
        if (!ha_mqtt_valid_uri(uri)) return "The broker address must look like mqtt://192.168.1.50:1883";
        if (device_name && device_name[0] && !ha_mqtt_valid_name(device_name)) return "The name can be 1 to 40 characters";
        if (username && strlen(username) > 63) return "The user name is too long";
        if (password && strlen(password) > 127) return "The password is too long";
        store_set_str(K_URI, uri);
        if (username) store_set_str(K_USER, username);
        if (password) store_set_str(K_PASS, password);
        if (device_name && device_name[0]) store_set_str(K_NAME, device_name);
    }
    if (s_started) restart_client();
    return NULL;
}

const char *mqtt_link_use_home_assistant(const char *device_name)
{
    if (device_name && device_name[0] && !ha_mqtt_valid_name(device_name)) return "The name can be 1 to 40 characters";
    store_erase(K_URI);                                // one way at a time: forget the broker and its login
    store_erase(K_USER);
    store_erase(K_PASS);
    if (device_name && device_name[0]) store_set_str(K_NAME, device_name);
    store_set_int(K_VIA, 1);
    if (s_started) restart_client();
    return NULL;
}

void mqtt_link_reconnect(void)
{
    if (!s_started) return;
    lock();
    bool direct = s_client != NULL;   // through Home Assistant, ha_ws.c's connection is the only one
    unlock();
    if (direct) restart_client();
}

bool mqtt_link_via_home_assistant(void) { return store_get_int(K_VIA, 0) == 1; }

void mqtt_link_set_camera_allowed(bool allowed)
{
    store_set_int(K_CAMERA, allowed ? 1 : 0);
    if (!s_started) return;
    refresh_camera();
    announce();
    publish_state();
}
