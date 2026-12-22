// Included first into every MicroLink source file (CMakeLists.txt): its network tasks get their stacks from PSRAM
// instead of internal RAM, which devices are short of. The packet task (ml_net_io) and the relay senders
// (ml_derp_tx, ml_derp_away) move: they never write flash, which a task whose stack is in PSRAM must never do (the PSRAM cache is
// off while flash is written). The other two (control server and WireGuard manager) save keys and peers to NVS, so
// they stay in internal RAM. A task made this way must also end with vTaskDeleteWithCaps, so vTaskDelete is
// redirected for those tasks only.
#pragma once
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"

static inline bool tailnet_ml_psram_task(const char *name) {
    return name && (!strcmp(name, "ml_net_io") || !strcmp(name, "ml_derp_tx") || !strcmp(name, "ml_derp_away"));
}

static inline BaseType_t tailnet_ml_task_create(TaskFunction_t fn, const char *name, uint32_t stack, void *arg,
                                                UBaseType_t prio, TaskHandle_t *handle, BaseType_t core) {
    if (tailnet_ml_psram_task(name))
        return xTaskCreatePinnedToCoreWithCaps(fn, name, stack, arg, prio, handle, core, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return xTaskCreatePinnedToCore(fn, name, stack, arg, prio, handle, core);
}

static inline void tailnet_ml_task_delete(TaskHandle_t task) {
    if (tailnet_ml_psram_task(pcTaskGetName(task))) vTaskDeleteWithCaps(task);
    else vTaskDelete(task);
}

#define xTaskCreatePinnedToCore tailnet_ml_task_create
#define vTaskDelete tailnet_ml_task_delete
