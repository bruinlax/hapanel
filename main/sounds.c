// The Dashboard's notification sounds, made here (no files): a short WAV, 16 kHz mono.
#include <math.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "sounds.h"

#define RATE 16000

const char *const sound_names[SOUND_COUNT] = {"None", "Chime", "Bell", "Soft"};

typedef struct { float hz, start_s, len_s, level; } note_t;

static void put32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

uint8_t *sound_wav(sound_t s, size_t *len) {
    static const note_t chime[] = {{1318.5f, 0, 0.35f, 0.30f}, {987.8f, 0.14f, 0.55f, 0.30f}};
    static const note_t bell[] = {{880.0f, 0, 0.9f, 0.30f}, {1760.0f, 0, 0.6f, 0.10f}, {2640.0f, 0, 0.35f, 0.05f}};
    static const note_t soft[] = {{660.0f, 0, 0.4f, 0.15f}};
    const note_t *n; int count;
    switch (s) {
    case SOUND_CHIME: n = chime; count = 2; break;
    case SOUND_BELL: n = bell; count = 3; break;
    case SOUND_SOFT: n = soft; count = 1; break;
    default: return NULL;
    }
    float total = 0;
    for (int i = 0; i < count; i++) if (n[i].start_s + n[i].len_s > total) total = n[i].start_s + n[i].len_s;
    int frames = (int)(total * RATE);
    size_t bytes = 44 + frames * 2;
    uint8_t *w = heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM);
    if (!w) return NULL;
    memcpy(w, "RIFF", 4); put32(w + 4, bytes - 8); memcpy(w + 8, "WAVEfmt ", 8);
    put32(w + 16, 16); w[20] = 1; w[22] = 1; put32(w + 24, RATE); put32(w + 28, RATE * 2); w[32] = 2; w[34] = 16;
    memcpy(w + 36, "data", 4); put32(w + 40, frames * 2);
    int16_t *pcm = (int16_t *)(w + 44);
    for (int f = 0; f < frames; f++) {
        float t = (float)f / RATE, v = 0;
        for (int i = 0; i < count; i++) {
            float u = t - n[i].start_s;
            if (u < 0 || u > n[i].len_s) continue;
            float env = fminf(u / 0.005f, 1.0f) * expf(-5.0f * u / n[i].len_s) * (1.0f - u / n[i].len_s);
            v += n[i].level * env * sinf(2 * (float)M_PI * n[i].hz * u);
        }
        pcm[f] = (int16_t)(fmaxf(-1, fminf(1, v)) * 32000);
    }
    *len = bytes;
    return w;
}
