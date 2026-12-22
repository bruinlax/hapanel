#include "player.h"
#include "audio.h"
#include "mp3_stream.h"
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
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#define READ_SIZE 2048
#define MAX_PLAY_S 1200                              // nothing plays longer than 20 minutes
#define RING_BYTES (AUDIO_OUT_RATE * 2 * 3 / 2)      // 1.5 s of speaker samples, in PSRAM
#define PREBUFFER_BYTES (AUDIO_OUT_RATE * 2 * 3 / 10)   // 300 ms before the first sample goes out
#define SPK_CHUNK 384                                // samples per codec write
#define DECODE_STACK 32768                           // minimp3 keeps about 16 KB of scratch on the stack: PSRAM

typedef enum { JOB_URL, JOB_MEM, JOB_TONES } job_kind_t;
typedef struct {
    job_kind_t kind;
    char url[300];
    const char *bearer;                              // blocking callers only: valid while they wait
    const uint8_t *mem; size_t len;
    SemaphoreHandle_t done;                          // NULL: nobody waits
    bool *ok; char *why; int why_size;
} job_t;

static QueueHandle_t queue;
static StreamBufferHandle_t ring;
static SemaphoreHandle_t spk_done;                   // the speaker task has finished one sound
static TaskHandle_t spk_task;
static volatile bool producing, stop_req;
static volatile int64_t play_t0;
static int first_audio_ms = -1;

int player_last_first_audio_ms(void) { return first_audio_ms; }

static void playing(bool on) { status_edit()->playing = on; status_done(); }

// ---------------------------------------------------------------- the speaker side

// Waits for a sound to start, holds back until 300 ms are buffered (or the producer is done), then feeds the codec
// until the producer is done and the ring is empty, or a stop.
static void spk_main(void *arg) {
    (void)arg;
    static int16_t buf[SPK_CHUNK];
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        while (producing && !stop_req && xStreamBufferBytesAvailable(ring) < PREBUFFER_BYTES)
            vTaskDelay(pdMS_TO_TICKS(10));
        bool began = false;
        while (!stop_req) {
            size_t n = xStreamBufferReceive(ring, buf, sizeof(buf), pdMS_TO_TICKS(50));
            if (n) {
                if (!began) {
                    audio_play_begin();
                    began = true;
                    first_audio_ms = (int)((esp_timer_get_time() - play_t0) / 1000);
                }
                if (audio_play_write(buf, (int)(n / 2)) != ESP_OK) break;
            } else if (!producing && xStreamBufferIsEmpty(ring)) {
                break;                                   // played to the end
            }                                            // else: the network is behind; the codec plays silence
        }
        if (began) audio_play_end();
        xSemaphoreGive(spk_done);
    }
}

// Hand samples to the speaker task; false on a stop.
static bool emit(const int16_t *s, size_t n) {
    const uint8_t *p = (const uint8_t *)s;
    size_t bytes = n * 2;
    while (bytes) {
        if (stop_req) return false;
        size_t k = xStreamBufferSend(ring, p, bytes, pdMS_TO_TICKS(50));
        p += k; bytes -= k;
    }
    return true;
}

// ---------------------------------------------------------------- the decoding side (the player task)

typedef struct { esp_http_client_handle_t c; const uint8_t *mem; size_t len, at; } source_t;

static int source_read(source_t *src, uint8_t *in, int max) {
    if (src->c) return esp_http_client_read(src->c, (char *)in, max);
    int n = src->len - src->at < (size_t)max ? (int)(src->len - src->at) : max;
    memcpy(in, src->mem + src->at, n);
    src->at += n;
    return n;
}

// Decode src (WAV or MP3, told apart by its first bytes) into the ring. Returns false with why on failure; a stop is
// not a failure.
static bool decode(source_t *src, char *why, int why_size, uint64_t *samples, const char **kind) {
    bool ok = false;
    uint8_t *in = heap_caps_malloc(READ_SIZE, MALLOC_CAP_SPIRAM);
    int16_t *mono = heap_caps_malloc((READ_SIZE / 2 + 8) * 2, MALLOC_CAP_SPIRAM);
    size_t out_max = resampler_max_out(&(resampler_t){.in_rate = 4000, .out_rate = AUDIO_OUT_RATE}, MINIMP3_MAX_SAMPLES_PER_FRAME);
    int16_t *out = heap_caps_malloc(out_max * 2, MALLOC_CAP_SPIRAM);
    wav_reader_t *w = NULL;
    mp3_stream_t *m = NULL;
    resampler_t rs = {0};
    uint64_t played = 0;
    audio_format_t fmt = AUDIO_FORMAT_UNKNOWN;
    if (!in || !mono || !out) { snprintf(why, why_size, "Out of memory"); goto done; }

    // At least 4 bytes to tell the format (a server may send fewer in its first piece).
    int have = 0, r;
    while (have < 4 && (r = source_read(src, in + have, READ_SIZE - have)) > 0) have += r;
    if (have <= 0) { snprintf(why, why_size, have < 0 ? "Audio stream broke" : "No audio"); goto done; }
    fmt = audio_format_sniff(in, have);
    if (fmt == AUDIO_FORMAT_WAV) {
        if (!(w = heap_caps_calloc(1, sizeof(*w), MALLOC_CAP_SPIRAM))) { snprintf(why, why_size, "Out of memory"); goto done; }
        wav_init(w);
    } else if (fmt == AUDIO_FORMAT_MP3) {
        if (!(m = heap_caps_malloc(sizeof(*m), MALLOC_CAP_SPIRAM))) { snprintf(why, why_size, "Out of memory"); goto done; }
        mp3_stream_init(m);
    } else {
        snprintf(why, why_size, "Unsupported audio (WAV or MP3 only)");
        goto done;
    }

    for (bool eof = false; !stop_req;) {
        if (fmt == AUDIO_FORMAT_WAV) {
            size_t n = wav_feed(w, in, have, mono, READ_SIZE / 2 + 8);
            if (w->stage == WAV_ERROR) { snprintf(why, why_size, "Unsupported audio: %s", w->error); break; }
            if (n) {
                if (!rs.in_rate) {
                    resampler_init(&rs, w->rate, AUDIO_OUT_RATE);
                    printf("PLAY wav %d Hz, %d channel(s)\n", w->rate, w->channels);
                }
                size_t k = resampler_run(&rs, mono, n, out, out_max);
                if (!emit(out, k)) break;
                played += k;
            }
            if (w->stage == WAV_DONE) { ok = true; break; }
            if (eof) { ok = w->stage == WAV_DATA; if (!ok) snprintf(why, why_size, "Not a WAV file"); break; }
        } else {
            size_t at = 0;
            while (at < (size_t)have && !stop_req) {
                at += mp3_stream_feed(m, in + at, have - at);
                const int16_t *pcm;
                int n;
                while ((n = mp3_stream_next(m, false, &pcm)) > 0 && !stop_req) {
                    if (!rs.in_rate || rs.in_rate != (uint32_t)m->rate) {
                        if (!rs.in_rate) printf("PLAY mp3 %d Hz, %d channel(s)\n", m->rate, m->channels);
                        resampler_init(&rs, m->rate, AUDIO_OUT_RATE);
                    }
                    size_t k = resampler_run(&rs, pcm, n, out, out_max);
                    if (!emit(out, k)) break;
                    played += k;
                }
            }
            if (eof) {
                const int16_t *pcm;
                int n;
                while (!stop_req && (n = mp3_stream_next(m, true, &pcm)) > 0) {
                    size_t k = resampler_run(&rs, pcm, n, out, out_max);
                    if (!emit(out, k)) break;
                    played += k;
                }
                ok = played > 0;
                if (!ok) snprintf(why, why_size, "No MP3 audio found");
                break;
            }
        }
        if (played > (uint64_t)MAX_PLAY_S * AUDIO_OUT_RATE) { ok = true; break; }
        have = source_read(src, in, READ_SIZE);
        if (have < 0) { snprintf(why, why_size, "Audio stream broke"); break; }
        if (have == 0) eof = true;
    }
    if (stop_req) ok = true;
done:
    *samples = played;
    *kind = fmt == AUDIO_FORMAT_MP3 ? "mp3" : "audio";
    heap_caps_free(w); heap_caps_free(m); heap_caps_free(in); heap_caps_free(mono); heap_caps_free(out);
    return ok;
}

// Run one sound: start the speaker task, decode, then wait until it has played (or was stopped).
static bool play(source_t *src, char *why, int why_size) {
    if (!audio_ok()) { snprintf(why, why_size, "Speaker unavailable"); return false; }
    xStreamBufferReset(ring);
    first_audio_ms = -1;
    producing = true;
    playing(true);
    xTaskNotifyGive(spk_task);
    uint64_t played = 0;
    const char *kind = "audio";
    bool ok = decode(src, why, why_size, &played, &kind);
    producing = false;
    xSemaphoreTake(spk_done, portMAX_DELAY);       // played out (or stopped): only then is it done
    playing(false);
    printf("PLAY %s%s: %llu ms of %s, first sound after %d ms\n", ok ? "done" : "failed", stop_req ? " (stopped)" : "",
           (unsigned long long)(played * 1000 / AUDIO_OUT_RATE), kind, first_audio_ms);
    return ok;
}

static bool play_url(const char *url, const char *bearer, char *why, int why_size) {
    bool ok = false;
    esp_http_client_config_t cfg = {.url = url, .timeout_ms = 15000, .crt_bundle_attach = esp_crt_bundle_attach,
                                    .buffer_size = 2048};
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) { snprintf(why, why_size, "Out of memory"); return false; }
    if (bearer) {
        char *auth = malloc(strlen(bearer) + 8);
        if (auth) {
            sprintf(auth, "Bearer %s", bearer);
            esp_http_client_set_header(c, "Authorization", auth);
            memset(auth, 0, strlen(auth));
            free(auth);
        }
    }
    if (esp_http_client_open(c, 0) != ESP_OK || esp_http_client_fetch_headers(c) < 0)
        snprintf(why, why_size, "Could not fetch the audio");
    else if (esp_http_client_get_status_code(c) != 200)
        snprintf(why, why_size, "Audio fetch failed (%d)", esp_http_client_get_status_code(c));
    else {
        source_t src = {.c = c};
        ok = play(&src, why, why_size);
    }
    esp_http_client_cleanup(c);
    return ok;
}

// A rising C-major arpeggio and back, 200 ms a note, then a 1 kHz beep: clearly audible, easy to recognise.
static bool tones(char *why, int why_size) {
    static const int notes[] = {523, 659, 784, 1047, 784, 659, 523, 0, 1000};
    const int len = AUDIO_OUT_RATE / 5, fade = AUDIO_OUT_RATE / 100;
    int16_t *buf = heap_caps_malloc(len * 2, MALLOC_CAP_SPIRAM);
    if (!buf || !audio_ok()) { heap_caps_free(buf); snprintf(why, why_size, "Speaker unavailable"); return false; }
    xStreamBufferReset(ring);
    producing = true;
    playing(true);
    xTaskNotifyGive(spk_task);
    for (size_t i = 0; i < sizeof(notes) / sizeof(notes[0]) && !stop_req; i++) {
        for (int t = 0; t < len; t++) {
            float env = t < fade ? (float)t / fade : len - t < fade ? (float)(len - t) / fade : 1.0f;
            buf[t] = notes[i] ? (int16_t)(12000 * env * sinf(2 * (float)M_PI * notes[i] * t / AUDIO_OUT_RATE)) : 0;
        }
        if (!emit(buf, len)) break;
    }
    producing = false;
    xSemaphoreTake(spk_done, portMAX_DELAY);
    playing(false);
    heap_caps_free(buf);
    printf("PLAY tones done\n");
    return true;
}

static void task(void *arg) {
    (void)arg;
    static job_t job;
    for (;;) {
        if (xQueueReceive(queue, &job, portMAX_DELAY) != pdTRUE) continue;
        stop_req = false;
        play_t0 = esp_timer_get_time();
        char local_why[64] = "";
        char *why = job.why ? job.why : local_why;
        int why_size = job.why ? job.why_size : (int)sizeof(local_why);
        bool ok;
        if (job.kind == JOB_TONES) ok = tones(why, why_size);
        else if (job.kind == JOB_MEM) {
            source_t src = {.mem = job.mem, .len = job.len};
            ok = play(&src, why, why_size);
        } else ok = play_url(job.url, job.bearer, why, why_size);
        if (!ok && !job.done) printf("PLAY failed: %s\n", why);
        if (job.ok) *job.ok = ok;
        if (job.done) xSemaphoreGive(job.done);
    }
}

static bool run_and_wait(job_t *j, char *why, int why_size) {
    bool ok = false;
    j->done = xSemaphoreCreateBinary();
    j->ok = &ok; j->why = why; j->why_size = why_size;
    if (!j->done) { snprintf(why, why_size, "Out of memory"); return false; }
    if (xQueueSend(queue, j, portMAX_DELAY) == pdTRUE) xSemaphoreTake(j->done, portMAX_DELAY);
    vSemaphoreDelete(j->done);
    return ok;
}

bool player_play_url(const char *url, const char *bearer, char *why, int why_size) {
    job_t j = {.kind = JOB_URL, .bearer = bearer};
    if (strlen(url) >= sizeof(j.url)) { snprintf(why, why_size, "Address too long"); return false; }
    snprintf(j.url, sizeof(j.url), "%s", url);
    return run_and_wait(&j, why, why_size);
}

bool player_play_wav(const uint8_t *wav, size_t len, char *why, int why_size) {
    job_t j = {.kind = JOB_MEM, .mem = wav, .len = len};
    return run_and_wait(&j, why, why_size);
}

bool player_queue_url(const char *url) {
    job_t j = {.kind = JOB_URL};
    if (strlen(url) >= sizeof(j.url)) return false;
    snprintf(j.url, sizeof(j.url), "%s", url);
    return xQueueSend(queue, &j, 0) == pdTRUE;
}

bool player_queue_tones(void) {
    job_t j = {.kind = JOB_TONES};
    return xQueueSend(queue, &j, 0) == pdTRUE;
}

void player_stop(void) {
    if (!queue) return;
    // Drop queued sounds that nobody waits for. A spoken answer someone waits for (a voice turn) stays queued and
    // plays; what plays now ends within about 50 ms.
    job_t j;
    UBaseType_t n = uxQueueMessagesWaiting(queue);
    for (UBaseType_t i = 0; i < n && xQueueReceive(queue, &j, 0) == pdTRUE; i++) {
        if (j.done) xQueueSendToBack(queue, &j, 0);
    }
    stop_req = true;
    printf("PLAY stop\n");
}

void player_start(void) {
    queue = xQueueCreate(3, sizeof(job_t));
    spk_done = xSemaphoreCreateBinary();
    ring = xStreamBufferCreateWithCaps(RING_BYTES, 2, MALLOC_CAP_SPIRAM);
    // The speaker task touches the codec (DMA) and runs often: an internal stack. The player task decodes with a
    // big stack: PSRAM (it never writes flash, which a PSRAM stack must not do).
    xTaskCreatePinnedToCore(spk_main, "speaker", 3072, NULL, 7, &spk_task, 1);
    xTaskCreatePinnedToCoreWithCaps(task, "player", DECODE_STACK, NULL, 5, NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM);
}
