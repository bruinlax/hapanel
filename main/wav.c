#include "wav.h"
#include <string.h>

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }

void wav_init(wav_reader_t *w) { memset(w, 0, sizeof(*w)); w->stage = WAV_HEADER; }

static void fail(wav_reader_t *w, const char *why) { w->stage = WAV_ERROR; w->error = why; }

// Header bytes are gathered in hdr[]: first the 12-byte RIFF header, then 8-byte chunk headers, and the body of the
// "fmt " chunk. Other chunks (LIST, fact...) are skipped. Returns the number of input bytes used.
static size_t header(wav_reader_t *w, const uint8_t *in, size_t len) {
    size_t used = 0;
    while (used < len && w->stage == WAV_HEADER) {
        if (w->skip) {
            size_t n = len - used < w->skip ? len - used : w->skip;
            w->skip -= n; used += n;
            continue;
        }
        size_t want = !w->riff_seen ? 12 : 8;
        if (w->hdr_have >= 8 && w->riff_seen && !memcmp(w->hdr, "fmt ", 4)) {
            uint32_t size = le32(w->hdr + 4);
            if (size < 16 || size > 40) { fail(w, "bad fmt chunk"); break; }
            want = 8 + size + (size & 1);
        }
        size_t n = want - w->hdr_have;
        if (n > len - used) n = len - used;
        memcpy(w->hdr + w->hdr_have, in + used, n);
        w->hdr_have += n; used += n;
        if (w->hdr_have < want) break;
        if (!w->riff_seen) {
            if (memcmp(w->hdr, "RIFF", 4) || memcmp(w->hdr + 8, "WAVE", 4)) { fail(w, "not a WAV file"); break; }
            w->riff_seen = true; w->hdr_have = 0;
            continue;
        }
        uint32_t size = le32(w->hdr + 4);
        if (!memcmp(w->hdr, "fmt ", 4)) {
            if (want == 8) continue;                       // now read the body
            const uint8_t *f = w->hdr + 8;
            uint16_t format = le16(f);
            w->channels = le16(f + 2); w->rate = (int)le32(f + 4); w->bits = le16(f + 14);
            if (format == 0xFFFE && size >= 40) format = le16(f + 24);   // WAVE_FORMAT_EXTENSIBLE: the sub-format
            if (format != 1) { fail(w, "not PCM"); break; }
            if (w->bits != 16) { fail(w, "not 16-bit"); break; }
            if (w->channels < 1 || w->channels > 4) { fail(w, "bad channel count"); break; }
            if (w->rate < 4000 || w->rate > 96000) { fail(w, "bad sample rate"); break; }
            w->fmt_seen = true; w->hdr_have = 0;
        } else if (!memcmp(w->hdr, "data", 4)) {
            if (!w->fmt_seen) { fail(w, "data before fmt"); break; }
            // A streamed WAV often says 0 or 0xFFFFFFFF here: read until the stream ends.
            w->data_left = size == 0 || size == 0xFFFFFFFFu ? UINT32_MAX : size;
            w->stage = WAV_DATA; w->hdr_have = 0;
        } else {
            w->skip = size + (size & 1); w->hdr_have = 0;
        }
    }
    return used;
}

size_t wav_feed(wav_reader_t *w, const uint8_t *in, size_t len, int16_t *mono, size_t max) {
    size_t out = 0;
    while (len && (w->stage == WAV_HEADER || w->stage == WAV_DATA)) {
        if (w->stage == WAV_HEADER) {
            size_t used = header(w, in, len);
            in += used; len -= used;
            continue;
        }
        if (w->data_left != UINT32_MAX && len > w->data_left) len = w->data_left;
        size_t frame = (size_t)w->channels * 2;
        while (len && out < max) {
            size_t n = frame - w->carry_n;
            if (n > len) n = len;
            memcpy(w->carry + w->carry_n, in, n);
            w->carry_n += n; in += n; len -= n;
            if (w->data_left != UINT32_MAX) w->data_left -= (uint32_t)n;
            if (w->carry_n < frame) break;
            int sum = 0;
            for (int c = 0; c < w->channels; c++) sum += (int16_t)le16(w->carry + 2 * c);
            mono[out++] = (int16_t)(sum / w->channels);
            w->carry_n = 0;
        }
        if (w->data_left == 0) w->stage = WAV_DONE;
        if (out >= max) break;
    }
    return out;
}

void resampler_init(resampler_t *r, uint32_t in_rate, uint32_t out_rate) {
    memset(r, 0, sizeof(*r));
    r->in_rate = in_rate; r->out_rate = out_rate;
}

size_t resampler_max_out(const resampler_t *r, size_t n) {
    return (size_t)(((uint64_t)n + 2) * r->out_rate / r->in_rate) + 2;
}

size_t resampler_run(resampler_t *r, const int16_t *in, size_t n, int16_t *out, size_t max) {
    if (!n) return 0;
    if (r->in_rate == r->out_rate) {
        size_t k = n < max ? n : max;
        memcpy(out, in, k * sizeof(int16_t));
        return k;
    }
    if (!r->started) { r->prev = in[0]; r->started = true; r->pos = 0; }
    const int64_t step = ((int64_t)r->in_rate << 32) / r->out_rate;
    size_t k = 0;
    // Output sample at input position pos (32.32): between sample i and i+1, where index -1 is r->prev.
    while (k < max) {
        int64_t i = r->pos >> 32;           // may be -1
        if (i + 1 >= (int64_t)n) break;
        int32_t s0 = i < 0 ? r->prev : in[i];
        int32_t s1 = in[i + 1];
        int64_t frac = r->pos & 0xFFFFFFFF;
        out[k++] = (int16_t)(s0 + (((int64_t)(s1 - s0) * frac) >> 32));
        r->pos += step;
    }
    r->pos -= (int64_t)n << 32;
    r->prev = in[n - 1];
    return k;
}
