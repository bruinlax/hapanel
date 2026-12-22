#include "decim.h"
#include <math.h>
#include <string.h>

#define CUTOFF (8000.0 / 48000.0)   // cycles per input sample
#define BETA 6.2                    // Kaiser beta for about 65 dB stop-band attenuation

static double bessel_i0(double x) {
    double sum = 1, term = 1;
    for (int k = 1; k < 30; k++) {
        term *= (x / (2 * k)) * (x / (2 * k));
        sum += term;
        if (term < 1e-12 * sum) break;
    }
    return sum;
}

void decim3_init(decim3_t *d) {
    memset(d, 0, sizeof(*d));
    double h[DECIM_TAPS], sum = 0, mid = (DECIM_TAPS - 1) / 2.0;
    for (int i = 0; i < DECIM_TAPS; i++) {
        double t = i - mid;
        double sinc = 2 * CUTOFF * (t == 0 ? 1 : sin(2 * M_PI * CUTOFF * t) / (2 * M_PI * CUTOFF * t));
        double r = t / mid;
        double w = bessel_i0(BETA * sqrt(fmax(0, 1 - r * r))) / bessel_i0(BETA);
        h[i] = sinc * w;
        sum += h[i];
    }
    for (int i = 0; i < DECIM_TAPS; i++) d->taps[i] = (int16_t)lrint(h[i] / sum * 32767.0);   // unity gain at DC
}

int decim3_push(decim3_t *d, int16_t in, int16_t *out) {
    d->hist[d->pos] = d->hist[d->pos + DECIM_TAPS] = in;
    if (++d->pos == DECIM_TAPS) d->pos = 0;
    if (++d->phase < 3) return 0;
    d->phase = 0;
    // The window: hist[pos .. pos+TAPS-1] holds the inputs oldest first. The taps are symmetric, so order is moot.
    const int16_t *x = d->hist + d->pos;
    int32_t acc = 1 << 14;
    for (int i = 0; i < DECIM_TAPS; i++) acc += (int32_t)d->taps[i] * x[i];
    acc >>= 15;
    *out = acc > 32767 ? 32767 : acc < -32768 ? -32768 : (int16_t)acc;
    return 1;
}
