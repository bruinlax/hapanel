// Included first into every MicroLink source file (CMakeLists.txt): two of its four tasks get their stacks from PSRAM
// instead of internal RAM, which the panel is short of. Only the packet task (ml_net_io) and the relay sender
// (ml_derp_tx) move: neither writes flash, which a task whose stack is in PSRAM must never do (the PSRAM cache is
// off while flash is written). The other two (control server and WireGuard manager) save keys and peers to NVS, so
// they stay in internal RAM. A task made this way must also end with vTaskDeleteWithCaps, so vTaskDelete is
// redirected for those two tasks only.
#pragma once
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"

static inline bool hapanel_ml_psram_task(const char *name) {
    return name && (!strcmp(name, "ml_net_io") || !strcmp(name, "ml_derp_tx"));
}

static inline BaseType_t hapanel_ml_task_create(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                                                UBaseType_t prio, TaskHandle_t *handle, BaseType_t core) {
    if (hapanel_ml_psram_task(name))
        return xTaskCreatePinnedToCoreWithCaps(fn, name, stack, arg, prio, handle, core, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return xTaskCreatePinnedToCore(fn, name, stack, arg, prio, handle, core);
}

static inline void hapanel_ml_task_delete(TaskHandle_t task) {
    if (hapanel_ml_psram_task(pcTaskGetName(task))) vTaskDeleteWithCaps(task);
    else vTaskDelete(task);
}

#define xTaskCreatePinnedToCore hapanel_ml_task_create
#define vTaskDelete hapanel_ml_task_delete
