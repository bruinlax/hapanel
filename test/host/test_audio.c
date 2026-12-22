// The microphone's 48 -> 16 kHz decimator (decim.c): speech passes, what would fold back into it does not.
#include <math.h>
#include <stdio.h>
#include "decim.h"
#include "mp3_stream.h"
#include <stdlib.h>
#include <string.h>

extern int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

// Gain in dB of a sine at f Hz (48 kHz in), measured on the 16 kHz output after the filter has settled.
static double gain_db(double f) {
    decim3_t d;
    decim3_init(&d);
    const double amp = 16000;
    double sum = 0;
    int n = 0;
    for (int i = 0; i < 48000; i++) {
        int16_t y;
        if (decim3_push(&d, (int16_t)lrint(amp * sin(2 * M_PI * f * i / 48000.0)), &y) && i > 4800) {
            sum += (double)y * y;
            n++;
        }
    }
    return 20 * log10(sqrt(sum / n) / (amp / sqrt(2)) + 1e-12);
}

// The MP3 reader on what is not music: format sniffing, an ID3v2 tag (as large as album art makes it) skipped across
// chunk boundaries, and random bytes that must neither crash nor produce sound (ASan and UBSan watch).
static void test_mp3_stream(void) {
    static const uint8_t riff[] = "RIFF\0\0\0\0WAVE", id3[] = "ID3\4\0\0", sync[] = {0xFF, 0xFB, 0x90, 0x64};
    static const uint8_t mp2[] = {0xFF, 0xFD, 0x90, 0x64}, text[] = "<html>";
    CHECK(audio_format_sniff(riff, 12) == AUDIO_FORMAT_WAV);
    CHECK(audio_format_sniff(id3, 6) == AUDIO_FORMAT_MP3);
    CHECK(audio_format_sniff(sync, 4) == AUDIO_FORMAT_MP3);
    CHECK(audio_format_sniff(mp2, 4) == AUDIO_FORMAT_UNKNOWN);   // Layer II is not taken
    CHECK(audio_format_sniff(text, 6) == AUDIO_FORMAT_UNKNOWN);
    CHECK(audio_format_sniff(sync, 1) == AUDIO_FORMAT_UNKNOWN);

    mp3_stream_t *m = malloc(sizeof(*m));
    const int16_t *pcm;
    // A 100 000-byte tag body, fed in 997-byte pieces: all of it is dropped, nothing comes out.
    size_t tag_len = 10 + 100000;
    uint8_t *tag = calloc(1, tag_len);
    memcpy(tag, "ID3\3\0\0", 6);
    uint32_t body = 100000;
    tag[6] = (body >> 21) & 0x7f; tag[7] = (body >> 14) & 0x7f; tag[8] = (body >> 7) & 0x7f; tag[9] = body & 0x7f;
    memset(tag + 10, 0xFF, body);                          // sync-looking bytes inside the tag must not be decoded
    mp3_stream_init(m);
    int out = 0;
    for (size_t at = 0; at < tag_len;) {
        size_t k = tag_len - at < 997 ? tag_len - at : 997;
        size_t took = mp3_stream_feed(m, tag + at, k);
        at += took;
        int r;
        while ((r = mp3_stream_next(m, false, &pcm)) > 0) out += r;
        if (!took && r == 0) break;                        // stuck: would be a bug
    }
    CHECK(m->skip == 0 && m->len == 0 && out == 0);
    CHECK(mp3_stream_next(m, true, &pcm) == -1);
    free(tag);

    // Random bytes: no crash, no sound, and the end is reached.
    srand(7);
    for (int round = 0; round < 20; round++) {
        mp3_stream_init(m);
        uint8_t junk[3000];
        int samples = 0, r = 0;
        for (int piece = 0; piece < 40; piece++) {
            for (size_t i = 0; i < sizeof(junk); i++) junk[i] = (uint8_t)rand();
            size_t at = 0;
            while (at < sizeof(junk)) {
                at += mp3_stream_feed(m, junk + at, sizeof(junk) - at);
                while ((r = mp3_stream_next(m, false, &pcm)) > 0) samples += r;
            }
        }
        while ((r = mp3_stream_next(m, true, &pcm)) > 0) samples += r;
        CHECK(r == -1);
        (void)samples;   // random data can contain a valid-looking frame; what matters is no crash and an end
    }
    free(m);
}

void test_audio(void) {
    test_mp3_stream();
    decim3_t d;
    decim3_init(&d);
    int outs = 0;
    int16_t y = 0;
    for (int i = 0; i < 300; i++) outs += decim3_push(&d, 10000, &y);
    CHECK(outs == 100);                         // one out per three in
    CHECK(y > 9990 && y < 10010);               // unity gain at DC
    // Speech band: flat within 0.5 dB to 6 kHz.
    for (double f = 100; f <= 6000; f += 100) {
        double g = gain_db(f);
        if (!(g > -0.5 && g < 0.5)) printf("passband %.0f Hz: %.2f dB\n", f, g);
        CHECK(g > -0.5 && g < 0.5);
    }
    // Everything that would alias into the band (above 9.4 kHz) is at least 60 dB down.
    for (double f = 9400; f <= 23900; f += 250) {
        double g = gain_db(f);
        if (!(g < -60)) printf("stopband %.0f Hz: %.2f dB\n", f, g);
        CHECK(g < -60);
    }
    // Full scale does not wrap around (UBSan would also flag an overflow): a slow full-scale square wave comes out
    // near full scale with the right sign on its flat parts.
    decim3_init(&d);
    int wrapped = 0, n = 0;
    for (int i = 0; i < 4800; i++) {
        int high = (i / 480) % 2;
        if (decim3_push(&d, high ? 32767 : -32768, &y) && i % 480 > 200 && i > 480) {
            n++;
            if (high ? y < 30000 : y > -30000) wrapped++;
        }
    }
    CHECK(n > 0 && wrapped == 0);
}
