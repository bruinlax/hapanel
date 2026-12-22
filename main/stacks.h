// Where a task's stack goes. Internal RAM that DMA can reach is what drivers, Wi-Fi, TLS and the hash hardware need, and
// the panel is short of it; two other places are not useful to them:
//   task_in_lp     the 32 KB of low-power RAM. Slow, not for SIMD code, but there while flash is written: for tasks that
//                  read or write settings or updates. When it is full: ordinary internal RAM.
//   task_in_psram  plentiful, but gone while flash is read or written: such a task must not do either itself (store.c
//                  takes care of settings).
// These tasks must not end with vTaskDelete.
#pragma once
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

static inline BaseType_t task_in_lp(TaskFunction_t fn, const char *name, uint32_t stack, UBaseType_t prio, TaskHandle_t *handle, BaseType_t core) {
    if (xTaskCreatePinnedToCoreWithCaps(fn, name, stack, NULL, prio, handle, core, MALLOC_CAP_RTCRAM | MALLOC_CAP_8BIT) == pdPASS) return pdPASS;
    return xTaskCreatePinnedToCore(fn, name, stack, NULL, prio, handle, core);
}

static inline BaseType_t task_in_psram(TaskFunction_t fn, const char *name, uint32_t stack, UBaseType_t prio, TaskHandle_t *handle, BaseType_t core) {
    return xTaskCreatePinnedToCoreWithCaps(fn, name, stack, NULL, prio, handle, core, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
