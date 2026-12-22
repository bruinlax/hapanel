#include "wake.h"
#include "audio.h"
#include "privacy.h"
#include "assist.h"
#include "status.h"
#include "store.h"
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include "esp_wn_iface.h"
#ifndef HAPANEL_SLIM
#include "model_path.h"
#include "esp_wn_models.h"

// The packed ESP-SR models, linked into the app image (srmodels.S).
extern const uint8_t srmodels_start[] asm("srmodels_bin_start");
#endif

static volatile bool enabled, recording;
static StreamBufferHandle_t stream;
static char model[32] = "none";

bool wake_enabled(void) { return enabled; }
const char *wake_model(void) { return model; }

static void publish(void) {
    status_t *s = status_edit();
#ifdef HAPANEL_SLIM
    enabled = false;   // cannot here; the stored choice stays as it is for the full image
#endif
    s->wake_enabled = enabled;
    status_done();
}

void wake_set_enabled(bool on) {
    enabled = on;
#ifndef HAPANEL_SLIM
    store_set_int("wake", on);
#endif
    publish();
    printf("VOICE wake word %s\n", enabled ? "on" : "off");
}

void mic_record_begin(void) {
    xStreamBufferReset(stream);
    recording = true;
}

void mic_record_end(void) { recording = false; }

size_t mic_record_read(int16_t *out, size_t max, int timeout_ms) {
    size_t got = xStreamBufferReceive(stream, out, max * sizeof(int16_t), pdMS_TO_TICKS(timeout_ms));
    return got / sizeof(int16_t);
}

static void mic_task(void *arg) {
    const esp_wn_iface_t *wn = NULL;
    model_iface_data_t *wn_data = NULL;
    int chunk = 512;
#ifdef HAPANEL_SLIM
    printf("VOICE no wake word in the factory image\n");
#else
    srmodel_list_t *models = srmodel_load(srmodels_start);
    char *name = models ? esp_srmodel_filter(models, ESP_WN_PREFIX, NULL) : NULL;
    if (name && (wn = esp_wn_handle_from_name(name)) && (wn_data = wn->create(name, DET_MODE_95))) {
        chunk = wn->get_samp_chunksize(wn_data);
        snprintf(model, sizeof(model), "%s", name);
        printf("VOICE wake word model %s, %d samples a frame\n", model, chunk);
    } else {
        printf("VOICE wake word model unavailable\n");
        wn_data = NULL;
    }
#endif
    int16_t *mono = heap_caps_malloc(chunk * sizeof(int16_t), MALLOC_CAP_INTERNAL);
    int stale = 0;   // frames to drop after a pause in reading: they were heard before the sign was up
    for (;;) {
        if (!audio_ok() || !mono) { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }
        // The microphone is read only for a reason, and only once the sign for it is on the screen (privacy.h).
        capture_t want = privacy_muted() ? CAPTURE_OFF : recording ? CAPTURE_RECORDING : enabled && wn_data ? CAPTURE_LISTENING : CAPTURE_OFF;
        privacy_want(want);
        if (want == CAPTURE_OFF || !privacy_shown(CAPTURE_LISTENING)) {
            stale = 4 * 512;   // 128 ms: more than the I2S DMA (48 ms) and the decimation filter hold
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        bool keep = recording && privacy_shown(CAPTURE_RECORDING);   // decided before the read: only sound heard under the red sign
        if (audio_mic_read(mono, chunk) != ESP_OK) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        if (stale > 0) { stale -= chunk; continue; }
        if (keep && recording) xStreamBufferSend(stream, mono, chunk * sizeof(int16_t), 0);   // a full buffer drops, never blocks
        // WakeNet hears every frame while the wake word is on and nothing records; a detection counts only
        // when nothing else is going on. The speaker is heard by the microphone, so not while something plays.
        // Not while recording: then only the recording hears the microphone, and the wake word is off entirely.
        if (!enabled || !wn_data || recording) continue;
        if (wn->detect(wn_data, mono) != WAKENET_DETECTED) continue;
        status_t s; status_get(&s);
        if (recording || s.playing || s.voice != VOICE_IDLE) continue;
        printf("VOICE wake word detected\n");
        assist_wake("wake word");
    }
}

void wake_start(void) {
    stream = xStreamBufferCreateWithCaps(AUDIO_RATE * 2 * 4, 2, MALLOC_CAP_SPIRAM);   // 4 s
    enabled = store_get_int("wake", 1) != 0;
    publish();
    xTaskCreatePinnedToCore(mic_task, "mic", 8192, NULL, 6, NULL, 1);
}
