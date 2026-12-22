// Decimate by 3 with an anti-alias filter: the microphone arrives at 48 kHz (the speaker's rate, which the codec
// shares) and the wake word and speech-to-text want 16 kHz. A 72-tap Kaiser-windowed low-pass (cut-off 8 kHz,
// about -65 dB from 9.4 kHz up) so nothing above 8 kHz folds back into the speech band. Pure C, no allocation.
#pragma once
#include <stddef.h>
#include <stdint.h>

#define DECIM_TAPS 72

typedef struct {
    int16_t taps[DECIM_TAPS];         // Q15
    int16_t hist[2 * DECIM_TAPS];     // the last DECIM_TAPS inputs, written twice so one window is contiguous
    int pos;                          // where the next input goes (0 .. DECIM_TAPS-1)
    int phase;                        // inputs since the last output (0 .. 2)
} decim3_t;

void decim3_init(decim3_t *d);
// Push one 48 kHz sample; every third push returns 1 with the 16 kHz sample in *out.
int decim3_push(decim3_t *d, int16_t in, int16_t *out);
