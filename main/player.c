#include "player.h"
#include "audio.h"
#include "wav.h"
#include "status.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define READ_SIZE 2048
#define MAX_PLAY_S 300          // nothing plays longer than 5 minutes

static QueueHandle_t queue;
static SemaphoreHandle_t one_at_a_time;
static int first_audio_ms = -1;
typedef struct { char url[300]; bool tones; } job_t;

int player_last_first_audio_ms(void) { return first_audio_ms; }

static void playing(bool on) { status_edit()->playing = on; status_done(); }

typedef struct { esp_http_client_handle_t c; const uint8_t *mem; size_t len, at; } source_t;

static int source_read(source_t *src, uint8_t *in, int max) {
    if (src->c) return esp_http_client_read(src->c, (char *)in, max);
    int n = src->len - src->at < (size_t)max ? (int)(src->len - src->at) : max;
    memcpy(in, src->mem + src->at, n);
    src->at += n;
    return n;
}

// Decode WAV from src and play it. Blocks until it has played.
static bool play(source_t *src, int64_t t0, char *why, int why_size) {
    bool ok = false, began = false;
    uint8_t *in = heap_caps_malloc(READ_SIZE, MALLOC_CAP_SPIRAM);
    int16_t *mono = heap_caps_malloc((READ_SIZE / 2 + 8) * 2, MALLOC_CAP_SPIRAM);
    int16_t *out = NULL;
    wav_reader_t *w = calloc(1, sizeof(*w));
    resampler_t rs;
    size_t out_max = 0;
    uint64_t played = 0;
    if (!in || !mono || !w) { snprintf(why, why_size, "Out of memory"); goto done; }
    wav_init(w);
    playing(true);
    for (;;) {
        int r = source_read(src, in, READ_SIZE);
        if (r < 0) { snprintf(why, why_size, "Audio stream broke"); break; }
        if (r == 0) { ok = w->stage == WAV_DATA || w->stage == WAV_DONE; if (!ok) snprintf(why, why_size, "Not a WAV file"); break; }
        size_t n = wav_feed(w, in, r, mono, READ_SIZE / 2 + 8);
        if (w->stage == WAV_ERROR) { snprintf(why, why_size, "Unsupported audio: %s", w->error); break; }
        if (!n) continue;
        if (!out) {
            resampler_init(&rs, w->rate, AUDIO_RATE);
            out_max = resampler_max_out(&rs, READ_SIZE / 2 + 8);
            out = heap_caps_malloc(out_max * 2, MALLOC_CAP_SPIRAM);
            if (!out) { snprintf(why, why_size, "Out of memory"); break; }
            printf("PLAY wav %d Hz, %d channel(s)\n", w->rate, w->channels);
        }
        size_t k = resampler_run(&rs, mono, n, out, out_max);
        if (!began) { audio_play_begin(); began = true; first_audio_ms = (int)((esp_timer_get_time() - t0) / 1000); }
        if (audio_play_write(out, k) != ESP_OK) { snprintf(why, why_size, "Speaker error"); break; }
        played += k;
        if (played > (uint64_t)MAX_PLAY_S * AUDIO_RATE) { ok = true; break; }
        if (w->stage == WAV_DONE) { ok = true; break; }
    }
done:
    if (began) audio_play_end();
    playing(false);
    printf("PLAY %s: %llu ms of audio, first sound after %d ms\n", ok ? "done" : "failed",
           (unsigned long long)(played * 1000 / AUDIO_RATE), first_audio_ms);
    free(w); heap_caps_free(in); heap_caps_free(mono); heap_caps_free(out);
    return ok;
}

bool player_play_url(const char *url, const char *bearer, char *why, int why_size) {
    xSemaphoreTake(one_at_a_time, portMAX_DELAY);
    int64_t t0 = esp_timer_get_time();
    first_audio_ms = -1;
    bool ok = false;
    esp_http_client_config_t cfg = {.url = url, .timeout_ms = 15000, .crt_bundle_attach = esp_crt_bundle_attach,
                                    .buffer_size = 2048};
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) snprintf(why, why_size, "Out of memory");
    else {
        if (bearer) {
            char auth[1100];
            snprintf(auth, sizeof(auth), "Bearer %s", bearer);
            esp_http_client_set_header(c, "Authorization", auth);
            memset(auth, 0, sizeof(auth));
        }
        if (esp_http_client_open(c, 0) != ESP_OK || esp_http_client_fetch_headers(c) < 0)
            snprintf(why, why_size, "Could not fetch the audio");
        else if (esp_http_client_get_status_code(c) != 200)
            snprintf(why, why_size, "Audio fetch failed (%d)", esp_http_client_get_status_code(c));
        else {
            source_t src = {.c = c};
            ok = play(&src, t0, why, why_size);
        }
        esp_http_client_cleanup(c);
    }
    xSemaphoreGive(one_at_a_time);
    return ok;
}

bool player_play_wav(const uint8_t *wav, size_t len, char *why, int why_size) {
    xSemaphoreTake(one_at_a_time, portMAX_DELAY);
    first_audio_ms = -1;
    source_t src = {.mem = wav, .len = len};
    bool ok = play(&src, esp_timer_get_time(), why, why_size);
    xSemaphoreGive(one_at_a_time);
    return ok;
}

// A rising C-major arpeggio and back, 200 ms a note, then a 1 kHz beep: clearly audible, easy to recognise.
static void tones(void) {
    static const int notes[] = {523, 659, 784, 1047, 784, 659, 523, 0, 1000};
    const int len = AUDIO_RATE / 5, fade = AUDIO_RATE / 100;
    int16_t *buf = heap_caps_malloc(len * 2, MALLOC_CAP_SPIRAM);
    if (!buf || !audio_ok()) { heap_caps_free(buf); printf("PLAY tones: speaker unavailable\n"); return; }
    xSemaphoreTake(one_at_a_time, portMAX_DELAY);
    playing(true);
    audio_play_begin();
    for (size_t i = 0; i < sizeof(notes) / sizeof(notes[0]); i++) {
        for (int t = 0; t < len; t++) {
            float env = t < fade ? (float)t / fade : len - t < fade ? (float)(len - t) / fade : 1.0f;
            buf[t] = notes[i] ? (int16_t)(12000 * env * sinf(2 * (float)M_PI * notes[i] * t / AUDIO_RATE)) : 0;
        }
        audio_play_write(buf, len);
    }
    audio_play_end();
    playing(false);
    xSemaphoreGive(one_at_a_time);
    heap_caps_free(buf);
    printf("PLAY tones done\n");
}

static void task(void *arg) {
    static job_t job;   // one job at a time; no allocation that could fail
    job_t *j = &job;
    for (;;) {
        if (xQueueReceive(queue, j, portMAX_DELAY) != pdTRUE) continue;
        if (j->tones) tones();
        else {
            char why[64] = "";
            if (!player_play_url(j->url, NULL, why, sizeof(why))) printf("PLAY failed: %s\n", why);
        }
    }
}

bool player_queue_url(const char *url) {
    job_t j = {.tones = false};
    if (strlen(url) >= sizeof(j.url)) return false;
    snprintf(j.url, sizeof(j.url), "%s", url);
    return xQueueSend(queue, &j, 0) == pdTRUE;
}

bool player_queue_tones(void) {
    job_t j = {.tones = true};
    return xQueueSend(queue, &j, 0) == pdTRUE;
}

void player_start(void) {
    one_at_a_time = xSemaphoreCreateMutex();
    queue = xQueueCreate(2, sizeof(job_t));
    xTaskCreate(task, "player", 6144, NULL, 5, NULL);
}
