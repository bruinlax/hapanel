// Streaming WAV reader and a linear resampler: turns a WAV byte stream (any chunk sizes) into mono 16-bit samples at
// the speaker's rate. Pure C, unit-tested on the host (test/host).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { WAV_HEADER, WAV_DATA, WAV_DONE, WAV_ERROR } wav_stage_t;

typedef struct {
    wav_stage_t stage;
    const char *error;           // why, when stage == WAV_ERROR
    int rate, channels, bits;
    uint32_t data_left;          // bytes of audio still expected; UINT32_MAX when the length is unknown (streamed)
    // header parsing
    uint8_t hdr[64];
    size_t hdr_have;
    uint32_t skip;               // bytes of an unused chunk still to skip
    bool riff_seen, fmt_seen;
    // a partial sample frame carried between feeds
    uint8_t carry[8];
    size_t carry_n;
} wav_reader_t;

void wav_init(wav_reader_t *w);
// Consume `len` bytes. Whole frames found are written to `mono` as 16-bit mono samples (channels averaged); returns
// how many. `max` must be at least len / 2 + 4. Check w->stage afterwards for WAV_ERROR / WAV_DONE.
size_t wav_feed(wav_reader_t *w, const uint8_t *in, size_t len, int16_t *mono, size_t max);

typedef struct {
    uint32_t in_rate, out_rate;
    int64_t pos;      // position of the next output sample, 32.32 fixed point, relative to the current input block
    int16_t prev;     // the last input sample of the previous block (index -1)
    bool started;
} resampler_t;

void resampler_init(resampler_t *r, uint32_t in_rate, uint32_t out_rate);
// Upper bound of output samples for n input samples.
size_t resampler_max_out(const resampler_t *r, size_t n);
size_t resampler_run(resampler_t *r, const int16_t *in, size_t n, int16_t *out, size_t max);
