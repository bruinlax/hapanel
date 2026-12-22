// Plays audio on the speaker: a WAV file over HTTP (16-bit PCM, any rate and channel count: mixed to mono and
// resampled to 16 kHz as it streams), or a test tone sequence. MP3 and other formats are not decoded (docs/ROADMAP.md).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

void player_start(void);
// Blocking. bearer may be NULL. False with why on failure.
bool player_play_url(const char *url, const char *bearer, char *why, int why_size);
// Blocking: a WAV already in memory.
bool player_play_wav(const uint8_t *wav, size_t len, char *why, int why_size);
int player_last_first_audio_ms(void);   // request to first sample written, for the last play
// Queued (returns at once), for the consoles: a URL, or the tone test.
bool player_queue_url(const char *url);
bool player_queue_tones(void);
