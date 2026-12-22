#include "store.h"
#include <string.h>
#include <stdio.h>
#include "nvs_flash.h"
#include "nvs.h"
#include "sdkconfig.h"

#define NS "hapanel"

esp_err_t store_init(void) {
    // Never erase the NVS partition automatically: it can hold other firmware's settings (the way back).
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) printf("STORE nvs init failed: %s\n", esp_err_to_name(err));
    return err;
}

bool store_get_str(const char *key, char *out, size_t size) {
    nvs_handle_t h;
    out[0] = 0;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t n = size;
    bool ok = nvs_get_str(h, key, out, &n) == ESP_OK;
    nvs_close(h);
    if (!ok) out[0] = 0;
    return ok && out[0];
}

esp_err_t store_set_str(const char *key, const char *value) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, key, value);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

bool store_get_blob(const char *key, void *out, size_t size) {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t n = size;
    bool ok = nvs_get_blob(h, key, out, &n) == ESP_OK && n == size;
    nvs_close(h);
    return ok;
}

esp_err_t store_set_blob(const char *key, const void *value, size_t size) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_blob(h, key, value, size);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

int store_get_int(const char *key, int fallback) {
    nvs_handle_t h;
    int32_t v = fallback;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return fallback;
    if (nvs_get_i32(h, key, &v) != ESP_OK) v = fallback;
    nvs_close(h);
    return v;
}

esp_err_t store_set_int(const char *key, int value) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_i32(h, key, value);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t store_erase(const char *key) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_erase_key(h, key);
    if (err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

esp_err_t store_erase_all(void) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_erase_all(h);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

bool store_import_str(const char *key, char *out, size_t size) {
    out[0] = 0;
    const char *ns = CONFIG_HAPANEL_IMPORT_NVS_NAMESPACE;
    if (!ns[0]) return false;
    nvs_handle_t h;
    if (nvs_open(ns, NVS_READONLY, &h) != ESP_OK) return false;
    size_t n = size;
    bool ok = nvs_get_str(h, key, out, &n) == ESP_OK;
    nvs_close(h);
    if (!ok) out[0] = 0;
    return ok && out[0];
}
