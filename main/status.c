#include "esp_attr.h"
#include "status.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static EXT_RAM_BSS_ATTR status_t current;
static SemaphoreHandle_t lock;

void status_init(void) {
    lock = xSemaphoreCreateMutex();
    memset(&current, 0, sizeof(current));
    current.t_run_start = current.t_stt_end = current.t_intent_end = -1;
    current.t_tts_end = current.t_audio_start = current.t_done = -1;
}

void status_get(status_t *out) {
    xSemaphoreTake(lock, portMAX_DELAY);
    *out = current;
    xSemaphoreGive(lock);
}

status_t *status_edit(void) {
    xSemaphoreTake(lock, portMAX_DELAY);
    return &current;
}

void status_done(void) { xSemaphoreGive(lock); }
