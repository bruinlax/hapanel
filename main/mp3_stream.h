// A streaming MP3 decoder (minimp3, CC0): bytes in as they arrive from the network, in any chunk sizes; mono 16-bit
// samples out, a frame at a time, at the stream's own rate. ID3v2 tags (album art included) are skipped without being
// buffered. Pure C, no allocation: the caller allocates the struct (about 27 KB; the panel puts it in PSRAM).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define MINIMP3_ONLY_MP3
#include "minimp3.h"

#define MP3_STREAM_BUF 16384       // compressed bytes held (several frames, as minimp3 wants for a safe sync)

typedef struct {
    mp3dec_t dec;
    uint8_t buf[MP3_STREAM_BUF];
    size_t len;                    // bytes in buf
    uint32_t skip;                 // tag bytes still to drop
    bool checked_tag;              // the start of the stream was looked at for an ID3v2 tag
    int rate, channels;            // of the last frame decoded (0 before the first)
    int16_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
} mp3_stream_t;

void mp3_stream_init(mp3_stream_t *m);
// Take up to n bytes; returns how many were taken (less when the buffer is full: decode some first).
size_t mp3_stream_feed(mp3_stream_t *m, const uint8_t *in, size_t n);
// The next frame as mono samples in *mono (points into m->pcm, valid until the next call). Returns the number of
// samples; 0 when more bytes are needed; -1 when eof is true and nothing is left.
int mp3_stream_next(mp3_stream_t *m, bool eof, const int16_t **mono);

// What the first bytes of a stream look like: an MP3 (an ID3v2 tag or a frame sync), a WAV ("RIFF"), or neither.
typedef enum { AUDIO_FORMAT_UNKNOWN, AUDIO_FORMAT_WAV, AUDIO_FORMAT_MP3 } audio_format_t;
audio_format_t audio_format_sniff(const uint8_t *b, size_t n);
