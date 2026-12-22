// Plays audio on the speaker: a WAV (16-bit PCM, any rate and channel count) or an MP3, from a URL or from memory,
// mixed to mono and resampled to the speaker's 48 kHz, or a test tone sequence.
//
// Streaming: one task fetches and decodes (its stack, the decoder and the buffers are in PSRAM) into a 1.5 s ring;
// another feeds the codec from it, starting once 300 ms are in hand, so a slow network does not stutter the sound.
// player_stop() ends whatever plays within about 50 ms.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void player_start(void);
// Blocking (it waits until the sound has played or stopped). bearer may be NULL. False with why on failure; a stop
// counts as success.
bool player_play_url(const char *url, const char *bearer, char *why, int why_size);
// Blocking: a WAV or MP3 already in memory.
bool player_play_wav(const uint8_t *wav, size_t len, char *why, int why_size);
int player_last_first_audio_ms(void);   // request to first sample written, for the last play
// Queued (returns at once), for the consoles and Home Assistant: a URL, or the tone test.
bool player_queue_url(const char *url);
bool player_queue_tones(void);
// Stop what plays now and drop what is queued. Safe from any task.
void player_stop(void);
