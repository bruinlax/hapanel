// The ES8311 codec on I2S1, opened once at boot in full duplex at 16 kHz, 16-bit stereo: the microphone is the left
// slot of what comes in, the speaker gets the same sample on both slots. The amplifier is switched on only while
// something plays.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define AUDIO_RATE 16000

esp_err_t audio_start(void);
bool audio_ok(void);
const char *audio_error(void);
// Read `frames` microphone samples (mono). Blocks about frames / 16 ms.
esp_err_t audio_mic_read(int16_t *mono, int frames);
// Speaker: call audio_play_begin() first (amplifier on), write mono samples, then audio_play_end().
void audio_play_begin(void);
esp_err_t audio_play_write(const int16_t *mono, int frames);
void audio_play_end(void);
// Volume in percent, capped at CONFIG_HAPANEL_SPEAKER_VOLUME_MAX. Stored.
int audio_volume(void);
void audio_set_volume(int percent);

// Drive the speaker amplifier off. Called first thing at boot: the panel is silent until something is played.
void audio_amp_off(void);
void audio_mic_mute(bool on);   // the codec's input (privacy.h decides)
