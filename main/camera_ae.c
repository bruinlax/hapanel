#include "camera_ae.h"
#include <math.h>
#include <string.h>

#define TARGET 0.18f           // middle grey
#define GAMMA 2.2f
#define BLACK 14.0f            // of 255: what the sensor gives for no light at all
#define WHITE_MAX 3.5f         // white balance: no lamp needs more
#define GRID_X 48
#define GRID_Y 27

static float clamp(float v, float low, float high) { return v < low ? low : v > high ? high : v; }

void ae_start(ae_t *a, int hz) { *a = (ae_t){.hz = hz, .light = 2400, .wr = 1.6f, .wb = 1.6f}; }

void ae_measure(const uint16_t *px, int w, int h, ae_stats_t *s) {
    static float linear[64];
    if (!linear[63]) for (int i = 0; i < 64; i++) linear[i] = powf(i / 63.0f, GAMMA);
    float sum = 0, weight = 0, middle = 0, white = 0, n = 0;
    memset(s, 0, sizeof(*s));
    for (int j = 0; j < GRID_Y; j++)
        for (int i = 0; i < GRID_X; i++) {
            uint16_t p = px[(size_t)(h * (2 * j + 1) / (2 * GRID_Y)) * w + w * (2 * i + 1) / (2 * GRID_X)];
            int r = p >> 11 << 1 | p >> 15, g = p >> 5 & 63, b = (p & 31) << 1 | (p >> 4 & 1);
            float lr = linear[r], lg = linear[g], lb = linear[b];
            bool centre = i >= GRID_X / 3 && i < GRID_X * 2 / 3 && j >= GRID_Y / 3 && j < GRID_Y * 2 / 3;
            float k = centre ? 3 : 1;
            sum += k * (0.3f * lr + 0.59f * lg + 0.11f * lb); weight += k;
            if (centre) { middle++; white += r >= 62 && g >= 62 && b >= 62; }
            if (r < 62 && g < 62 && b < 62 && r + g + b > 24) { s->r += lr; s->g += lg; s->b += lb; n++; }
        }
    s->mean = sum / weight;
    s->clipped = white / middle;
    if (n < GRID_X * GRID_Y / 20) s->r = s->g = s->b = 0;   // too little to judge the colours by
    else { s->r /= n; s->g /= n; s->b /= n; }
}

static float period(const ae_t *a) { return 1.0f / (2 * a->hz) / AE_LINE_S; }   // of the lamps, in lines
static int longest(const ae_t *a) { return (int)((AE_VTS - 18) / period(a)); }

void ae_step(ae_t *a, const ae_stats_t *s) {
    float want = TARGET / (1 + 4 * s->clipped);   // a white label held up must not burn out
    float by = clamp(want / fmaxf(s->mean, 0.002f), 0.25f, 4.0f);
    bool near = by > 0.8f && by < 1.25f;
    if (by < 0.9f || by > 1.12f) a->light = clamp(a->light * (near ? sqrtf(by) : by), 4, longest(a) * period(a) * AE_GAIN_MAX);
    if (s->g > 0 && s->r > 0 && s->b > 0) {   // on the whole, the world is grey
        float r = clamp(a->wr * powf(s->g / s->r, 0.4f), 1, WHITE_MAX), b = clamp(a->wb * powf(s->g / s->b, 0.4f), 1, WHITE_MAX);
        near = near && fabsf(r / a->wr - 1) < 0.08f && fabsf(b / a->wb - 1) < 0.08f;
        a->wr = r;
        a->wb = b;
    }
    a->steady = near ? a->steady + 1 : 0;
}

bool ae_settled(const ae_t *a) { return a->steady >= 2; }

void ae_split(const ae_t *a, int *lines, float *gain) {
    float p = period(a);
    int fast = (int)(1.0f / 30 / AE_LINE_S / p + 0.01f);   // up to 1/30 s first: a hand shakes
    int n = (int)(a->light / p);
    if (n < 1) { *lines = a->light < 4 ? 4 : (int)a->light; *gain = 1; return; }   // very bright: no lamp matters
    if (n > fast) {
        n = (int)(a->light / (4 * p));                     // then gain up to 4, then longer, then the rest of the gain
        if (n < fast) n = fast;
        if (n > longest(a)) n = longest(a);
    }
    *lines = (int)(n * p + 0.5f);
    *gain = clamp(a->light / *lines, 1, AE_GAIN_MAX);
}

// The sensor's colours, measured by the authors of its driver (THIRD_PARTY.md): full strength in ordinary light, less where
// a strong white balance would turn it against itself. Scaled so that what is white beyond measure stays white, as far as
// the image processor's numbers (under 4) allow.
void ae_matrix(const ae_t *a, float m[3][3]) {
    static const float ccm[3][3] = {{1.408f, -0.094f, -0.314f}, {-0.13f, 1.28f, -0.15f}, {-0.072f, -0.173f, 1.245f}};
    const float w[3] = {a->wr, 1, a->wb};
    float least = 0, most = 0;
    for (float s = 1; s >= 0 && least < 0.8f; s -= 0.1f) {
        least = 1e9f; most = 0;
        for (int i = 0; i < 3; i++) {
            float sum = 0;
            for (int j = 0; j < 3; j++) { sum += m[i][j] = ((i == j) * (1 - s) + s * ccm[i][j]) * w[j]; most = fmaxf(most, m[i][j]); }
            least = fminf(least, sum);
        }
    }
    float by = fminf(1 / least, 3.99f / most);
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) m[i][j] *= by;
}

void ae_curve(const float row[3], uint8_t x[AE_CURVE], uint8_t y[AE_CURVE]) {
    static const uint8_t at[AE_CURVE] = {8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 255};   // steps of 2^n
    float black = clamp(BLACK * (row[0] + row[1] + row[2]), 0, 60);
    for (int i = 0; i < AE_CURVE; i++) {
        float v = clamp((at[i] - black) / (255 - black), 0, 1);
        x[i] = at[i];
        y[i] = (uint8_t)(255 * powf(v, 1 / GAMMA) + 0.5f);
    }
}
