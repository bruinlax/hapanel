#include "tailnet.h"
#include "net.h"
#include "store.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "microlink.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static microlink_t *ml;
static volatile bool on;
static const char *volatile state = "off";
static char control[96];          // "" = Tailscale
static char auth_key[128];        // until registered
static char device_name[32];
static uint8_t noise_key[32];
static TaskHandle_t task_handle;

bool tailnet_on(void) { return on; }
const char *tailnet_state(void) { return state; }
const char *tailnet_control(void) { return control[0] ? control : "Tailscale"; }

void tailnet_ip(char *out, size_t size) {
    out[0] = 0;
    if (ml && microlink_is_connected(ml)) {
        char ip[16];
        microlink_ip_to_str(microlink_get_vpn_ip(ml), ip);
        snprintf(out, size, "%s", ip);
    }
}

static void on_state(microlink_t *m, microlink_state_t st, void *ctx) {
    switch (st) {
    case ML_STATE_CONNECTED:
        state = "connected";
        if (auth_key[0]) {   // registered: the panel now holds its own keys; the auth key is not needed again
            store_erase("ts_auth");
            memset(auth_key, 0, sizeof(auth_key));
        }
        break;
    case ML_STATE_AUTH_FAILED: state = "key-refused"; break;
    case ML_STATE_NEEDS_LOGIN: state = "needs-login"; break;
    case ML_STATE_ERROR: state = "error"; break;
    case ML_STATE_IDLE: state = on ? "starting" : "off"; break;
    default: state = "joining"; break;
    }
    printf("TAILNET %s\n", state);
}

// A Headscale server's Noise public key, from https://<host>/key (checked with the certificate bundle).
static bool fetch_noise_key(void) {
    char url[160], body[512] = "";
    snprintf(url, sizeof(url), "https://%s/key?v=88", control);
    esp_http_client_config_t cfg = {.url = url, .timeout_ms = 15000,
#if CONFIG_ML_CTRL_TLS_VERIFY_CERT
                                    .crt_bundle_attach = esp_crt_bundle_attach,
#endif
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    int n = -1;
    if (c && esp_http_client_open(c, 0) == ESP_OK && esp_http_client_fetch_headers(c) >= 0 &&
        esp_http_client_get_status_code(c) == 200)
        n = esp_http_client_read(c, body, sizeof(body) - 1);
    if (c) esp_http_client_cleanup(c);
    if (n <= 0) return false;
    body[n] = 0;
    cJSON *j = cJSON_Parse(body);
    const cJSON *k = cJSON_GetObjectItem(j, "publicKey");
    bool ok = cJSON_IsString(k) && !strncmp(k->valuestring, "mkey:", 5) && strlen(k->valuestring) == 5 + 64;
    for (int i = 0; ok && i < 32; i++) ok = sscanf(k->valuestring + 5 + 2 * i, "%2hhx", &noise_key[i]) == 1;
    cJSON_Delete(j);
    return ok;
}

static void run(void *arg) {
    while (on && !net_has_ip()) vTaskDelay(pdMS_TO_TICKS(1000));
    while (on && control[0] && !fetch_noise_key()) {
        state = "error";
        printf("TAILNET cannot reach the control server; retrying\n");
        vTaskDelay(pdMS_TO_TICKS(30000));
    }
    if (on) {
        microlink_config_t c = {
            .auth_key = auth_key[0] ? auth_key : NULL,
            .device_name = device_name,
            .enable_derp = true, .enable_stun = true, .enable_disco = true,
            .max_peers = 8,
            .ctrl_host = control[0] ? control : NULL,
            .ctrl_noise_pubkey = control[0] ? noise_key : NULL,
        };
        ml = microlink_init(&c);
        if (ml) {
            microlink_set_state_callback(ml, on_state, NULL);
            state = "joining";
            if (microlink_start(ml) != ESP_OK) { state = "error"; microlink_destroy(ml); ml = NULL; }
        } else state = "error";
        printf("TAILNET %s\n", state);
    }
    task_handle = NULL;
    vTaskDelete(NULL);
}

static void start(void) {
    if (ml || task_handle) return;
    state = "starting";
    xTaskCreate(run, "tailnet", 6144, NULL, 4, &task_handle);
}

static void stop(void) {
    if (ml) { microlink_stop(ml); microlink_destroy(ml); ml = NULL; }
}

void tailnet_init(void) {
    static const char *const tags[] = {"microlink", "ml_coord", "ml_coord_tls", "ml_derp", "ml_filter", "ml_h2", "ml_net_io",
                                       "ml_noise", "ml_peer_nvs", "ml_stun", "ml_tcp", "ml_udp", "ml_wg_mgr", "ml_zc",
                                       "ml_routes", "ml_ota", "ml_config", "ml_net_sw"};
    for (size_t i = 0; i < sizeof(tags) / sizeof(tags[0]); i++) esp_log_level_set(tags[i], ESP_LOG_WARN);
    uint8_t mac[6];
    esp_efuse_mac_get_default(mac);
    snprintf(device_name, sizeof(device_name), "hapanel-%02x%02x%02x", mac[3], mac[4], mac[5]);
    store_get_str("ts_ctrl", control, sizeof(control));
    store_get_str("ts_auth", auth_key, sizeof(auth_key));
    on = store_get_int("ts_on", 0) == 1;
    if (on) start();
}

bool tailnet_enrol(const char *ctl, const char *key, const char **why) {
    // The control server: nothing for Tailscale, else a host name, with or without https:// and a trailing slash.
    char host[96] = "";
    if (ctl && ctl[0]) {
        const char *h = !strncmp(ctl, "https://", 8) ? ctl + 8 : ctl;
        if (!strncmp(ctl, "http://", 7)) { *why = "The control server must use https."; return false; }
        snprintf(host, sizeof(host), "%s", h);
        size_t n = strlen(host);
        while (n && host[n - 1] == '/') host[--n] = 0;
        if (!n || strpbrk(host, "/ ")) { *why = "Enter only the server's address, like https://headscale.example.com."; return false; }
        if (strchr(host, ':')) { *why = "The server must answer on the standard https port (443)."; return false; }
    }
    size_t n = strlen(key);
    bool chars_ok = n >= 16 && n < sizeof(auth_key);
    for (size_t i = 0; chars_ok && i < n; i++) chars_ok = key[i] > ' ' && key[i] < 127;
    if (!chars_ok) { *why = "That does not look like an auth key."; return false; }
    stop();
    if (strcmp(host, control)) microlink_factory_reset();   // a different tailnet: start with a new identity
    snprintf(control, sizeof(control), "%s", host);
    snprintf(auth_key, sizeof(auth_key), "%s", key);
    if (store_set_str("ts_ctrl", control) != ESP_OK || store_set_str("ts_auth", auth_key) != ESP_OK ||
        store_set_int("ts_on", 1) != ESP_OK) { *why = "Could not save the settings on the panel."; return false; }
    on = true;
    start();
    printf("TAILNET enrolling with %s\n", tailnet_control());
    return true;
}

void tailnet_off(void) {
    on = false;
    store_set_int("ts_on", 0);
    stop();
    state = "off";
    printf("TAILNET off\n");
}

void tailnet_forget(void) {
    tailnet_off();
    microlink_factory_reset();
    store_erase("ts_ctrl");
    store_erase("ts_auth");
    control[0] = 0;
    memset(auth_key, 0, sizeof(auth_key));
    printf("TAILNET identity forgotten\n");
}
