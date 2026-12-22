#include "agent_keys.h"
#include "agent.h"
#include "agent_req.h"
#include "store.h"
#include <stdio.h>
#include <string.h>
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

// Stored as "ak0".."ak7": "<id> <key> <name>".
static agent_key_t keys[AGENT_KEYS_MAX];
static SemaphoreHandle_t lock;

static void slot_name(int i, char out[8]) { snprintf(out, 8, "ak%d", i); }
static void save(int i) {
    char n[8], v[80];
    slot_name(i, n);
    if (!keys[i].id[0]) { store_erase(n); return; }
    snprintf(v, sizeof(v), "%s %s %s", keys[i].id, keys[i].key, keys[i].name);
    store_set_str(n, v);
    memset(v, 0, sizeof(v));
}
static void random_hex(char *out, int bytes) {
    for (int i = 0; i < bytes; i++) sprintf(out + 2 * i, "%02x", (unsigned)(esp_random() & 0xff));
}
static int add(const char *name, const char *key) {
    for (int i = 0; i < AGENT_KEYS_MAX; i++) {
        if (keys[i].id[0]) continue;
        random_hex(keys[i].id, 4);
        if (key) snprintf(keys[i].key, sizeof(keys[i].key), "%s", key); else random_hex(keys[i].key, 16);
        char clean[AGENT_KEY_NAME_MAX + 1];
        agent_screen_text(name && name[0] ? name : "Assistant", clean, sizeof(clean), false);
        snprintf(keys[i].name, sizeof(keys[i].name), "%s", clean[0] ? clean : "Assistant");
        save(i);
        return i;
    }
    return -1;
}

void agent_keys_init(void) {
    lock = xSemaphoreCreateMutex();
    char n[8], v[80];
    for (int i = 0; i < AGENT_KEYS_MAX; i++) {
        slot_name(i, n);
        int at = 0;
        if (store_get_str(n, v, sizeof(v)) && sscanf(v, "%8s %32s %n", keys[i].id, keys[i].key, &at) == 2 && at &&
            strlen(keys[i].id) == 8 && strlen(keys[i].key) == 32)
            snprintf(keys[i].name, sizeof(keys[i].name), "%s", v + at);
        else memset(&keys[i], 0, sizeof(keys[i]));
    }
    store_erase("agent_used");   // 0.12 kept whether an assistant had ever been used: nothing about use is kept now
    if (store_get_str("agentkey", v, sizeof(v))) {
        if (strlen(v) == 32) add("First connection", v);
        store_erase("agentkey");
    }
    memset(v, 0, sizeof(v));
}

int agent_keys_list(agent_key_t out[AGENT_KEYS_MAX]) {
    int n = 0;
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < AGENT_KEYS_MAX; i++) if (keys[i].id[0]) out[n++] = keys[i];
    xSemaphoreGive(lock);
    return n;
}

bool agent_key_get(const char *id, agent_key_t *out) {
    bool ok = false;
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < AGENT_KEYS_MAX && !ok; i++) if (keys[i].id[0] && id && !strcmp(keys[i].id, id)) { *out = keys[i]; ok = true; }
    xSemaphoreGive(lock);
    return ok;
}

bool agent_key_new(const char *name, agent_key_t *out) {
    xSemaphoreTake(lock, portMAX_DELAY);
    int i = add(name, NULL);
    if (i >= 0) *out = keys[i];
    xSemaphoreGive(lock);
    if (i >= 0) printf("AGENT new key %s\n", out->id);
    return i >= 0;
}

bool agent_key_remove(const char *id) {
    bool found = false;
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < AGENT_KEYS_MAX; i++)
        if (keys[i].id[0] && id && !strcmp(keys[i].id, id)) { memset(&keys[i], 0, sizeof(keys[i])); save(i); found = true; }
    xSemaphoreGive(lock);
    if (found) { agent_forget_key(id); printf("AGENT key %s removed\n", id); }
    return found;
}

void agent_keys_remove_all(void) {
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < AGENT_KEYS_MAX; i++) if (keys[i].id[0]) { memset(&keys[i], 0, sizeof(keys[i])); save(i); }
    xSemaphoreGive(lock);
    agent_forget_key(NULL);
    printf("AGENT every key removed\n");
}
