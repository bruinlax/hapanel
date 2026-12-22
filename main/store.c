#include "store.h"
#include <string.h>
#include <stdio.h>
#include "nvs_flash.h"
#include "nvs.h"
#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#define NS "hapanel"

// Flash cannot be read or written by a task whose stack is in PSRAM (stacks.h). Its calls run on a short-lived task with
// its stack in internal RAM, and it waits for them.
typedef struct { void (*fn)(void *); void *arg; SemaphoreHandle_t done; } hop_t;

static void hop_task(void *p) {
    hop_t *h = p;
    h->fn(h->arg);
    xSemaphoreGive(h->done);
    vTaskSuspend(NULL);   // the caller deletes it
}

static bool hop(void (*fn)(void *), void *arg) {
    hop_t h = {.fn = fn, .arg = arg};
    if (!esp_ptr_external_ram(&h)) { fn(arg); return true; }
    TaskHandle_t t = NULL;
    h.done = xSemaphoreCreateBinary();
    bool ok = h.done && (xTaskCreateWithCaps(hop_task, "store", 3072, &h, uxTaskPriorityGet(NULL), &t, MALLOC_CAP_RTCRAM | MALLOC_CAP_8BIT) == pdPASS ||
                         xTaskCreateWithCaps(hop_task, "store", 3072, &h, uxTaskPriorityGet(NULL), &t, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) == pdPASS);
    if (ok) {
        xSemaphoreTake(h.done, portMAX_DELAY);
        vTaskDeleteWithCaps(t);
    } else printf("STORE no memory\n");
    if (h.done) vSemaphoreDelete(h.done);
    return ok;
}

bool store_run(void (*fn)(void *), void *arg) { return hop(fn, arg); }

esp_err_t store_init(void) {
    // Never erase the NVS partition automatically: it can hold other firmware's settings (the way back).
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) printf("STORE nvs init failed: %s\n", esp_err_to_name(err));
    return err;
}

typedef enum { GET_STR, GET_BLOB, GET_INT, SET_STR, SET_BLOB, SET_INT, ERASE, ERASE_ALL } what_t;
typedef struct { what_t what; const char *ns, *key; void *out; const void *in; size_t size; int32_t value; esp_err_t err; } op_t;

static void run(void *arg) {
    op_t *o = arg;
    nvs_handle_t h;
    size_t n = o->size;
    if ((o->err = nvs_open(o->ns, o->what <= GET_INT ? NVS_READONLY : NVS_READWRITE, &h)) != ESP_OK) return;
    switch (o->what) {
    case GET_STR: o->err = nvs_get_str(h, o->key, o->out, &n); break;
    case GET_BLOB: o->err = nvs_get_blob(h, o->key, o->out, &n); if (n != o->size && o->err == ESP_OK) o->err = ESP_ERR_INVALID_SIZE; break;
    case GET_INT: o->err = nvs_get_i32(h, o->key, &o->value); break;
    case SET_STR: o->err = nvs_set_str(h, o->key, o->in); break;
    case SET_BLOB: o->err = nvs_set_blob(h, o->key, o->in, o->size); break;
    case SET_INT: o->err = nvs_set_i32(h, o->key, o->value); break;
    case ERASE: o->err = nvs_erase_key(h, o->key); if (o->err == ESP_ERR_NVS_NOT_FOUND) o->err = ESP_OK; break;
    case ERASE_ALL: o->err = nvs_erase_all(h); break;
    }
    if (o->what > GET_INT && o->err == ESP_OK) o->err = nvs_commit(h);
    nvs_close(h);
}

static esp_err_t go(op_t *o) { return hop(run, o) ? o->err : ESP_ERR_NO_MEM; }

static bool get_str(const char *ns, const char *key, char *out, size_t size) {
    out[0] = 0;
    if (go(&(op_t){.what = GET_STR, .ns = ns, .key = key, .out = out, .size = size}) != ESP_OK) out[0] = 0;
    return out[0];
}

bool store_get_str(const char *key, char *out, size_t size) { return get_str(NS, key, out, size); }
esp_err_t store_set_str(const char *key, const char *value) { return go(&(op_t){.what = SET_STR, .ns = NS, .key = key, .in = value}); }
bool store_get_blob(const char *key, void *out, size_t size) { return go(&(op_t){.what = GET_BLOB, .ns = NS, .key = key, .out = out, .size = size}) == ESP_OK; }
esp_err_t store_set_blob(const char *key, const void *value, size_t size) { return go(&(op_t){.what = SET_BLOB, .ns = NS, .key = key, .in = value, .size = size}); }
int store_get_int(const char *key, int fallback) {
    op_t o = {.what = GET_INT, .ns = NS, .key = key};
    return go(&o) == ESP_OK ? o.value : fallback;
}
esp_err_t store_set_int(const char *key, int value) { return go(&(op_t){.what = SET_INT, .ns = NS, .key = key, .value = value}); }
esp_err_t store_erase(const char *key) { return go(&(op_t){.what = ERASE, .ns = NS, .key = key}); }
esp_err_t store_erase_all(void) { return go(&(op_t){.what = ERASE_ALL, .ns = NS}); }

bool store_import_str(const char *key, char *out, size_t size) {
    const char *ns = CONFIG_HAPANEL_IMPORT_NVS_NAMESPACE;
    out[0] = 0;
    return ns[0] && get_str(ns, key, out, size);
}
