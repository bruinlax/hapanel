// The ES8311 codec on I2S1, opened once at boot in full duplex at 48 kHz, 16-bit stereo (the codec has one word
// clock for both directions). The speaker gets 48 kHz mono, the same sample on both slots. The microphone is the left
// slot of what comes in, low-pass filtered and decimated to 16 kHz (decim.c) for the wake word and speech-to-text.
// The amplifier is switched on only while something plays.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define AUDIO_RATE 16000        // the microphone, as audio_mic_read() returns it
#define AUDIO_OUT_RATE 48000    // the speaker, as audio_play_write() takes it (and the codec's clock)

esp_err_t audio_start(void);
bool audio_ok(void);
const char *audio_error(void);
// Read `frames` microphone samples (mono, 16 kHz). Blocks about frames / 16 ms. One reader only (the mic task).
esp_err_t audio_mic_read(int16_t *mono, int frames);
// Speaker: call audio_play_begin() first (amplifier on), write mono samples at AUDIO_OUT_RATE, then audio_play_end().
void audio_play_begin(void);
esp_err_t audio_play_write(const int16_t *mono, int frames);
void audio_play_end(void);
// Volume in percent, capped at CONFIG_HAPANEL_SPEAKER_VOLUME_MAX. Stored.
int audio_volume(void);
void audio_set_volume(int percent);

// Drive the speaker amplifier off. Called first thing at boot: the panel is silent until something is played.
void audio_amp_off(void);
void audio_mic_mute(bool on);   // the codec's input (privacy.h decides)
