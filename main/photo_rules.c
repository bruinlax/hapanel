#include "photo_rules.h"
#include <string.h>
#include <strings.h>

bool photo_name_ok(const char *s) {
    size_t n = strlen(s);
    if (n < 5 || n > PHOTO_NAME_MAX || s[0] == '.') return false;
    for (const char *c = s; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '.' || *c == '-' || *c == '_')) return false;
    return !strcasecmp(s + n - 4, ".jpg") || (n > 5 && !strcasecmp(s + n - 5, ".jpeg"));
}

const char *photo_check(uint8_t *jpg, size_t *len, int *w, int *h) {
    size_t n = *len, in = 2, out = 2;
    if (n < 4 || jpg[0] != 0xFF || jpg[1] != 0xD8) return "not-a-jpeg";
    bool frame = false, tables = false, codes = false;
    int parts = 0;
    for (;;) {
        while (in < n && jpg[in] == 0xFF && in + 1 < n && jpg[in + 1] == 0xFF) in++;   // fill bytes
        if (in + 4 > n || jpg[in] != 0xFF) return "damaged";
        int m = jpg[in + 1];
        size_t size = (size_t)jpg[in + 2] << 8 | jpg[in + 3];
        if (size < 2 || in + 2 + size > n) return "damaged";
        const uint8_t *b = jpg + in + 4;
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            if (m != 0xC0 || frame || size < 11 || b[0] != 8) return "unsupported-jpeg";   // 0xC0: baseline
            parts = b[5];
            *h = b[1] << 8 | b[2]; *w = b[3] << 8 | b[4];
            if ((parts != 1 && parts != 3) || size != (size_t)(8 + 3 * parts)) return "unsupported-jpeg";
            if (parts == 3 && ((b[7] != 0x11 && b[7] != 0x21 && b[7] != 0x22) || b[10] != 0x11 || b[13] != 0x11)) return "unsupported-jpeg";
            if (*w < 16 || *h < 16) return "unsupported-jpeg";
            if (*w > PHOTO_W || *h > PHOTO_H) return "too-large";
            frame = true;
        } else if (m == 0xDB) tables = true;
        else if (m == 0xC4) codes = true;
        else if (m == 0xDA) {
            if (!frame || !tables || !codes) return "damaged";
            if (b[0] != parts) return "unsupported-jpeg";   // the colours one after another: several scans
        } else if (m != 0xDD && (m < 0xE0 || m > 0xEF) && m != 0xFE) return "unsupported-jpeg";
        // Kept: the picture's own parts, and which colours it has (APP0 JFIF, APP14 Adobe). The rest is about the photo.
        bool keep = !((m >= 0xE1 && m <= 0xED) || m == 0xEF || m == 0xFE);
        if (keep) { memmove(jpg + out, jpg + in, size + 2); out += size + 2; }
        in += size + 2;
        if (m == 0xDA) break;
    }
    for (size_t i = in; i + 1 < n; i++) {   // the picture's data, up to its end
        if (jpg[i] != 0xFF || jpg[i + 1] == 0 || (jpg[i + 1] >= 0xD0 && jpg[i + 1] <= 0xD7) || jpg[i + 1] == 0xFF) continue;
        if (jpg[i + 1] != 0xD9) return "unsupported-jpeg";   // a second scan
        if (i == in) return "damaged";
        memmove(jpg + out, jpg + in, i + 2 - in);
        *len = out + i + 2 - in;
        return NULL;
    }
    return "damaged";   // cut off
}

// ---------------------------------------------------------------- the order of a show
static uint32_t rnd(photo_deck_t *d) {   // xorshift
    uint32_t x = d->seed ? d->seed : 1;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return d->seed = x;
}

static void shuffle(photo_deck_t *d, int not_first) {
    for (int i = d->n - 1; i > 0; i--) {
        int j = rnd(d) % (i + 1);
        uint16_t t = d->at[i]; d->at[i] = d->at[j]; d->at[j] = t;
    }
    if (d->n > 1 && d->at[0] == not_first) { uint16_t t = d->at[0]; d->at[0] = d->at[d->n - 1]; d->at[d->n - 1] = t; }
}

void photo_deck_make(photo_deck_t *d, int n, bool shuffled, int first, uint32_t seed) {
    d->n = n < 0 ? 0 : n > PHOTO_MAX ? PHOTO_MAX : n;
    d->pos = 0; d->shuffle = shuffled; d->seed = seed;
    for (int i = 0; i < d->n; i++) d->at[i] = i;
    if (shuffled) shuffle(d, -1);
    for (int i = 0; i < d->n && first >= 0; i++)
        if (d->at[i] == first) {
            if (shuffled) { d->at[i] = d->at[0]; d->at[0] = first; } else d->pos = i;
            break;
        }
}

int photo_deck_now(const photo_deck_t *d) { return d->n ? d->at[d->pos] : -1; }

int photo_deck_step(photo_deck_t *d, int by) {
    if (!d->n) return -1;
    if (by > 0 && ++d->pos >= d->n) {
        int last = d->at[d->n - 1];
        d->pos = 0;
        if (d->shuffle) shuffle(d, last);
    } else if (by < 0 && --d->pos < 0) d->pos = d->n - 1;
    return photo_deck_now(d);
}

// ---------------------------------------------------------------- nobody touches it
rest_t photo_rest(const rest_in_t *in) {
    #define PAST(s) ((s) > 0 && in->idle_s >= (uint32_t)(s))
    if (PAST(in->off_s)) return REST_OFF;
    if (in->saver != SAVER_OFF && in->saver_s > 0 && !in->stays && !in->busy) {   // it takes the place of the clock
        if (!PAST(in->saver_s)) return REST_NONE;
        if (in->saver != SAVER_CLOCK && in->photos > 0) return REST_SAVER_PHOTOS;
        return in->time_known ? REST_SAVER_CLOCK : REST_NONE;
    }
    if (!PAST(in->clock_s) || !in->time_known) return REST_NONE;
    return in->stays ? REST_DIM : REST_CLOCK;
    #undef PAST
}

void photo_drift(unsigned minute, int *dx, int *dy) {
    static const int8_t path[][2] = {{0, 0}, {10, 4}, {16, 12}, {6, 16}, {-6, 12}, {-14, 14}, {-16, 2}, {-8, -8}, {4, -14}, {14, -8}};
    unsigned i = minute % (sizeof(path) / sizeof(path[0]));
    *dx = path[i][0]; *dy = path[i][1];
}
