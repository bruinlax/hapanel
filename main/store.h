// Settings in NVS, namespace "hapanel". Values that are secrets (Wi-Fi password, console key, refresh token) are
// read and written here and never printed.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

esp_err_t store_init(void);
bool store_get_str(const char *key, char *out, size_t size);
esp_err_t store_set_str(const char *key, const char *value);
int store_get_int(const char *key, int fallback);
esp_err_t store_set_int(const char *key, int value);
bool store_get_blob(const char *key, void *out, size_t size);   // true only when exactly size bytes are stored
esp_err_t store_set_blob(const char *key, const void *value, size_t size);
esp_err_t store_erase(const char *key);
// Runs fn where flash may be written, whatever task calls: on a small stack (3 KB) when its own is in PSRAM. False: no memory.
bool store_run(void (*fn)(void *arg), void *arg);
esp_err_t store_erase_all(void);   // only the "hapanel" namespace

// Read-only access to another firmware's namespace (CONFIG_HAPANEL_IMPORT_NVS_NAMESPACE), for carrying over the
// Wi-Fi network and the console key on first boot. Never writes there.
bool store_import_str(const char *key, char *out, size_t size);
