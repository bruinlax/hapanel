#include "camera_src.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define CAM "camera."

// The next entry of the list: its name and source (not terminated). False at the end; *bad when it is not an entry.
static bool entry(const char **at, const char **name, size_t *nl, const char **src, size_t *sl, bool *bad) {
    const char *p = *at + strspn(*at, " \t\r\n");
    if (!*p) return false;
    size_t line = strcspn(p, "\r\n");
    *at = p + line;
    while (line && (p[line - 1] == ' ' || p[line - 1] == '\t')) line--;
    const char *eq = memchr(p, '=', line);
    *name = p; *nl = eq ? (size_t)(eq - p) : 0;
    *src = eq ? eq + 1 : p; *sl = eq ? line - *nl - 1 : 0;
    *bad = !(*nl == 1 && *p == '*') && !(*nl > strlen(CAM) && !strncmp(p, CAM, strlen(CAM)));
    if (*sl < 8 || (strncmp(*src, CAM, strlen(CAM)) && strncmp(*src, "http://", 7) && strncmp(*src, "https://", 8))) *bad = true;
    for (size_t i = 0; i < *sl; i++) if ((unsigned char)(*src)[i] <= ' ' || (unsigned char)(*src)[i] > 126) *bad = true;
    return true;
}

bool camera_src_valid(const char *map) {
    const char *n, *s;
    size_t nl, sl;
    bool bad;
    if (strlen(map) >= CAMERA_MAP_MAX) return false;
    while (entry(&map, &n, &nl, &s, &sl, &bad)) if (bad) return false;
    return true;
}

bool camera_src_find(const char *map, const char *entity, char *out, size_t size) {
    const char *n, *s, *src = NULL;
    size_t nl, sl, len = 0;
    bool bad;
    while (entry(&map, &n, &nl, &s, &sl, &bad)) {
        bool own = nl == strlen(entity) && !strncmp(n, entity, nl);
        if (bad || (!own && (*n != '*' || src))) continue;
        src = s; len = sl;
        if (own) break;
    }
    if (!src || strncmp(entity, CAM, strlen(CAM))) return false;
    const char *id = entity + strlen(CAM);
    size_t o = 0;
    for (size_t i = 0; i < len;) {
        bool put = len - i >= 8 && !strncmp(src + i, "{camera}", 8);
        const char *from = put ? id : src + i;
        size_t n2 = put ? strlen(id) : 1;
        if (o + n2 >= size) return false;
        memcpy(out + o, from, n2);
        o += n2; i += put ? 8 : 1;
    }
    out[o] = 0;
    return true;
}

long camera_part_length(const char *line) {
    if (strncasecmp(line, "content-length:", 15)) return -1;
    char *end;
    long n = strtol(line + 15, &end, 10);
    return end == line + 15 || n < 0 ? -1 : n;
}

bool camera_jpeg_fit(uint8_t *jpg, size_t len, camera_jpeg_t *out) {
    if (len < 4 || jpg[0] != 0xFF || jpg[1] != 0xD8) return false;
    for (size_t i = 2; i + 4 <= len;) {
        if (jpg[i] != 0xFF) return false;
        int m = jpg[i + 1];
        if (m == 0xFF) { i++; continue; }   // a fill byte
        size_t n = (size_t)jpg[i + 2] << 8 | jpg[i + 3];
        if (n < 2 || i + 2 + n > len || m == 0xDA) return false;
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            uint8_t *f = jpg + i + 4;   // precision, height, width, components, then each one's id, sampling, table
            if (m != 0xC0 || n < 11 || f[0] != 8) return false;
            int nf = f[5], h = f[1] << 8 | f[2], w = f[3] << 8 | f[4];
            if ((nf != 1 && nf != 3) || n < (size_t)(8 + 3 * nf) || !w || !h || w > 4096 || h > 4096) return false;
            if (nf == 1) f[7] = 0x11;   // one component: always single blocks, whatever this says
            if (f[7] != 0x11 && f[7] != 0x21 && f[7] != 0x22) return false;
            int bw = (f[7] >> 4) * 8, bh = (f[7] & 15) * 8;
            *out = (camera_jpeg_t){.w = w, .h = h, .sw = (w + bw - 1) / bw * bw, .sh = (h + bh - 1) / bh * bh, .gray = nf == 1};
            f[1] = out->sh >> 8; f[2] = out->sh & 255;
            f[3] = out->sw >> 8; f[4] = out->sw & 255;
            return true;
        }
        i += 2 + n;
    }
    return false;
}

int camera_retry_s(int tries, int lost_s) {
    if (lost_s >= 0 && lost_s < 120) return 5;
    return tries < 1 ? 10 : tries == 1 ? 20 : tries == 2 ? 40 : 60;
}
