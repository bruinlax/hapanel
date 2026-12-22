#pragma once
#include <stddef.h>
#include <stdint.h>

typedef enum { SOUND_NONE, SOUND_CHIME, SOUND_BELL, SOUND_SOFT, SOUND_COUNT } sound_t;
extern const char *const sound_names[SOUND_COUNT];

// A WAV of that sound, allocated (the caller frees it); NULL for SOUND_NONE or without memory.
uint8_t *sound_wav(sound_t s, size_t *len);
