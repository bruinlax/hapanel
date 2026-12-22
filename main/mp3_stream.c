#define MINIMP3_IMPLEMENTATION
#include "mp3_stream.h"
#include <string.h>

#define MAX_FRAME 1441             // the longest MPEG-1 Layer III frame (320 kbit/s at 32 kHz, padded)

void mp3_stream_init(mp3_stream_t *m) {
    memset(m, 0, sizeof(*m));
    mp3dec_init(&m->dec);
}

size_t mp3_stream_feed(mp3_stream_t *m, const uint8_t *in, size_t n) {
    size_t taken = 0;
    // Drop tag bytes straight from the input: a tag with album art can be far larger than the buffer.
    if (m->skip && m->len == 0) {
        size_t k = n < m->skip ? n : m->skip;
        m->skip -= k; in += k; n -= k; taken += k;
    }
    size_t room = sizeof(m->buf) - m->len;
    size_t k = n < room ? n : room;
    memcpy(m->buf + m->len, in, k);
    m->len += k;
    return taken + k;
}

static void consume(mp3_stream_t *m, size_t k) {
    if (k > m->len) k = m->len;
    memmove(m->buf, m->buf + k, m->len - k);
    m->len -= k;
}

int mp3_stream_next(mp3_stream_t *m, bool eof, const int16_t **mono) {
    for (;;) {
        if (m->skip) {                                   // the rest of a tag that arrived with the buffer
            size_t k = m->len < m->skip ? m->len : m->skip;
            consume(m, k);
            m->skip -= k;
            if (m->skip) return eof ? -1 : 0;
        }
        if (!m->checked_tag) {
            if (m->len < 10 && !eof) return 0;
            m->checked_tag = true;
            if (m->len >= 10 && !memcmp(m->buf, "ID3", 3)) {
                const uint8_t *h = m->buf;
                uint32_t size = ((uint32_t)(h[6] & 0x7f) << 21) | ((h[7] & 0x7f) << 14) | ((h[8] & 0x7f) << 7) | (h[9] & 0x7f);
                m->skip = 10 + size + ((h[5] & 0x10) ? 10 : 0);   // header, body, footer
                continue;
            }
        }
        // minimp3 wants a few frames in hand to trust a sync word; at the end, whatever is left.
        if (m->len < 4 * MAX_FRAME && !eof && m->len < sizeof(m->buf)) return 0;
        if (m->len == 0) return eof ? -1 : 0;
        mp3dec_frame_info_t info;
        int samples = mp3dec_decode_frame(&m->dec, m->buf, (int)m->len, m->pcm, &info);
        if (info.frame_bytes == 0) {                     // no frame in what is held
            if (eof || m->len == sizeof(m->buf)) { consume(m, m->len); if (eof) return -1; }
            return 0;
        }
        consume(m, (size_t)info.frame_bytes);
        if (samples <= 0) continue;                      // skipped junk, or a frame that only primes the decoder
        m->rate = info.hz;
        m->channels = info.channels;
        if (info.channels == 2)
            for (int i = 0; i < samples; i++) m->pcm[i] = (int16_t)(((int32_t)m->pcm[2 * i] + m->pcm[2 * i + 1]) / 2);
        *mono = m->pcm;
        return samples;
    }
}

audio_format_t audio_format_sniff(const uint8_t *b, size_t n) {
    if (n >= 4 && !memcmp(b, "RIFF", 4)) return AUDIO_FORMAT_WAV;
    if (n >= 3 && !memcmp(b, "ID3", 3)) return AUDIO_FORMAT_MP3;
    if (n >= 2 && b[0] == 0xFF && (b[1] & 0xE6) == 0xE2) return AUDIO_FORMAT_MP3;   // frame sync, Layer III
    return AUDIO_FORMAT_UNKNOWN;
}
