#include "tailnet.h"
#include "guard.h"
#include "parse.h"
#include <stdio.h>
#include <string.h>
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "microlink.h"
#include "nvs.h"

#if !CONFIG_ML_CTRL_TLS
#error "tailnet needs CONFIG_ML_CTRL_TLS=y (see sdkconfig.tailnet)"
#endif
#if ESP_IDF_VERSION_MAJOR >= 6 && !CONFIG_ESP_NETIF_BRIDGE_EN
#error "tailnet needs CONFIG_ESP_NETIF_BRIDGE_EN=y, or the device crashes when the tunnel comes up (see sdkconfig.tailnet)"
#endif

#define CLIENT_VERSION 131   // the protocol version MicroLink speaks; Headscale refuses old ones, here and when joining

static char device_name[64], ns[16];
static bool (*network_up)(void);
static SemaphoreHandle_t lock;    // held while the client is started or stopped (which can take seconds)
static microlink_t *ml;
static TaskHandle_t starter;      // the task that starts the client, while it runs
static volatile bool on;
static const char *volatile state = "off";
static volatile uint32_t address;
static char control[64];          // "" = Tailscale
static char auth_key[128];        // until registered
static uint8_t server_key[32];

// ---------------------------------------------------------------- settings
static bool save(const char *key, const char *str, const void *blob, size_t size) {   // both NULL: erase it
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = str ? nvs_set_str(h, key, str) : blob ? nvs_set_blob(h, key, blob, size) : nvs_erase_key(h, key);
    if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err == ESP_OK;
}
static bool save_on(bool value) {
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = nvs_set_i32(h, "ts_on", value);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err == ESP_OK;
}
static void load(void) {
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READONLY, &h) != ESP_OK) return;
    int32_t v = 0;
    size_t n = sizeof(control);
    esp_err_t err = nvs_get_str(h, "ts_ctrl", control, &n);
    if (err != ESP_OK) control[0] = 0;
    n = sizeof(auth_key);
    if (nvs_get_str(h, "ts_auth", auth_key, &n) != ESP_OK) auth_key[0] = 0;
    on = nvs_get_i32(h, "ts_on", &v) == ESP_OK && v == 1;
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) on = false;   // never Tailscale by mistake for a server of one's own
    nvs_close(h);
}

// ---------------------------------------------------------------- the client
static void on_state(microlink_t *m, microlink_state_t st, void *ctx) {
    (void)ctx;
    switch (st) {
    case ML_STATE_CONNECTED:
        address = microlink_get_vpn_ip(m);
        tailnet_guard(false);   // the tunnel comes first now; this ends the connections begun without it
        tailnet_guard(true);
        state = "connected";
        if (auth_key[0]) {   // registered: the device now has keys of its own
            save("ts_auth", NULL, NULL, 0);
            memset(auth_key, 0, sizeof(auth_key));
        }
        break;
    case ML_STATE_AUTH_FAILED:   // (also: waiting to be approved.) MicroLink tries on with the copy in memory.
        state = "key-refused";
        save("ts_auth", NULL, NULL, 0);
        break;
    case ML_STATE_NEEDS_LOGIN: state = "needs-login"; break;
    case ML_STATE_ERROR: state = "error"; break;
    case ML_STATE_IDLE: state = on ? "starting" : "off"; break;
    default: state = "joining"; break;
    }
    printf("TAILNET %s\n", state);
}

// A Headscale server's own key, from https://<host>/key. If it does not give it, the one it gave before will do.
static bool get_server_key(void) {
    char url[112], body[512] = "";
    snprintf(url, sizeof(url), "https://%s/key?v=%d", control, CLIENT_VERSION);
    esp_http_client_config_t cfg = {.url = url, .timeout_ms = 15000,
#if CONFIG_ML_CTRL_TLS_VERIFY_CERT
                                    .crt_bundle_attach = esp_crt_bundle_attach,
#endif
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    int status = 0;
    if (c && esp_http_client_open(c, 0) == ESP_OK && esp_http_client_fetch_headers(c) >= 0) {
        status = esp_http_client_get_status_code(c);
        esp_http_client_read_response(c, body, sizeof(body) - 1);
    }
    if (c) esp_http_client_cleanup(c);

    uint8_t saved[32];
    size_t n = sizeof(saved);
    nvs_handle_t h;
    bool have = false;
    if (nvs_open(ns, NVS_READONLY, &h) == ESP_OK) {
        have = nvs_get_blob(h, "ts_srvkey", saved, &n) == ESP_OK && n == sizeof(saved);
        nvs_close(h);
    }
    if (status == 200 && tailnet_parse_server_key(body, server_key)) {
        if (!have || memcmp(saved, server_key, sizeof(saved))) save("ts_srvkey", NULL, server_key, sizeof(server_key));
        return true;
    }
    if (status) printf("TAILNET the control server does not give its key (http %d)\n", status);
    if (have) memcpy(server_key, saved, sizeof(saved));
    return have;
}

static bool client_start(void) {
    microlink_config_t c = {
        .auth_key = auth_key[0] ? auth_key : NULL,
        .device_name = device_name,
        .enable_derp = true, .enable_stun = true, .enable_disco = true,
        .max_peers = CONFIG_ML_MAX_PEERS,
        .ctrl_host = control[0] ? control : NULL,
        .ctrl_noise_pubkey = control[0] ? server_key : NULL,
    };
    ml = microlink_init(&c);
    if (!ml) return false;
    microlink_set_state_callback(ml, on_state, NULL);
    state = "joining";
    if (microlink_start(ml) == ESP_OK) return true;
    microlink_destroy(ml);
    ml = NULL;
    return false;
}

static void wait_s(int seconds) {   // or until stop() wants the task gone
    for (int i = 0; on && i < seconds * 5; i++) vTaskDelay(pdMS_TO_TICKS(200));
}

static void run(void *arg) {
    (void)arg;
    while (on && !network_up()) wait_s(1);
    while (on && control[0] && !get_server_key()) {
        state = "error";
        printf("TAILNET cannot reach the control server; retrying\n");
        wait_s(30);
    }
    if (on) {
        if (!client_start()) state = "error";
        printf("TAILNET %s\n", state);
    }
    starter = NULL;
    vTaskDelete(NULL);
}

// Both with the lock held.
static void start(void) {
    if (ml || starter) return;
    tailnet_guard(true);
    state = "starting";
    if (xTaskCreate(run, "tailnet", 6144, NULL, 4, &starter) != pdPASS) { starter = NULL; state = "error"; }
}
static void stop(void) {
    on = false;
    while (starter) vTaskDelay(pdMS_TO_TICKS(50));
    if (ml) { microlink_stop(ml); microlink_destroy(ml); ml = NULL; }
    tailnet_guard(false);
    address = 0;
    state = "off";
}

// ---------------------------------------------------------------- the interface
void tailnet_start(const tailnet_config_t *config) {
    static const char *const tags[] = {"microlink", "ml_coord", "ml_coord_tls", "ml_derp", "ml_filter", "ml_h2", "ml_net_io",
                                       "ml_noise", "ml_peer_nvs", "ml_stun", "ml_tcp", "ml_udp", "ml_wg_mgr", "ml_zc",
                                       "ml_routes", "ml_ota", "ml_config", "ml_net_sw"};
    for (size_t i = 0; i < sizeof(tags) / sizeof(tags[0]); i++) esp_log_level_set(tags[i], ESP_LOG_WARN);
    snprintf(device_name, sizeof(device_name), "%s", config->device_name);
    snprintf(ns, sizeof(ns), "%s", config->nvs_namespace);
    network_up = config->network_up;
    lock = xSemaphoreCreateMutex();
    load();
    if (on) start();
}

bool tailnet_join(const char *ctl, const char *key, const char **why) {
    char host[sizeof(control)];
    if (!tailnet_parse_control(ctl, host, sizeof(host), why)) return false;
    if (!tailnet_key_ok(key, sizeof(auth_key))) { *why = "That does not look like an auth key."; return false; }
    xSemaphoreTake(lock, portMAX_DELAY);
    stop();
    if (strcmp(host, control)) {   // a different network: start with a new identity
        microlink_factory_reset();
        save("ts_srvkey", NULL, NULL, 0);
    }
    snprintf(control, sizeof(control), "%s", host);
    snprintf(auth_key, sizeof(auth_key), "%s", key);
    bool ok = save("ts_ctrl", control, NULL, 0) && save("ts_auth", auth_key, NULL, 0) && save_on(true);
    if (ok) {
        printf("TAILNET joining %s\n", tailnet_control());
        on = true;
        start();
    } else *why = "Could not save the settings.";
    xSemaphoreGive(lock);
    return ok;
}

void tailnet_off(void) {
    xSemaphoreTake(lock, portMAX_DELAY);
    save_on(false);
    stop();
    xSemaphoreGive(lock);
    printf("TAILNET off\n");
}

bool tailnet_resume(void) {
    xSemaphoreTake(lock, portMAX_DELAY);
    bool ok = save_on(true);
    if (ok) { on = true; start(); }
    xSemaphoreGive(lock);
    return ok;
}

void tailnet_forget(void) {
    xSemaphoreTake(lock, portMAX_DELAY);
    save_on(false);
    stop();
    microlink_factory_reset();
    save("ts_ctrl", NULL, NULL, 0);
    save("ts_auth", NULL, NULL, 0);
    save("ts_srvkey", NULL, NULL, 0);
    control[0] = 0;
    memset(auth_key, 0, sizeof(auth_key));
    xSemaphoreGive(lock);
    printf("TAILNET identity forgotten\n");
}

bool tailnet_on(void) { return on; }
const char *tailnet_state(void) { return state; }
const char *tailnet_control(void) { return control[0] ? control : "Tailscale"; }

static void ip_text(uint32_t ip, char *out, size_t size) {
    char s[16];
    microlink_ip_to_str(ip, s);
    snprintf(out, size, "%s", ip ? s : "");
}
void tailnet_ip(char *out, size_t size) {
    ip_text(!strcmp(state, "connected") ? address : 0, out, size);
}
bool tailnet_find(const char *name, char *ip, size_t size) {
    uint32_t a = 0;
    if (xSemaphoreTake(lock, 0) == pdTRUE) {   // busy: it is starting or stopping, nothing can be reached now
        if (ml) a = microlink_resolve(ml, name);
        xSemaphoreGive(lock);
    }
    ip_text(a, ip, size);
    return a != 0;
}
