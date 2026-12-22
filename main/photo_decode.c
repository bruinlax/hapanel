#include "photo_decode.h"
#include "camera_src.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/jpeg_decode.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"

uint8_t *photo_jpeg_alloc(size_t len) { return heap_caps_aligned_alloc(128, (len + 127) & ~(size_t)127, MALLOC_CAP_SPIRAM); }

void photo_pic_free(photo_pic_t *pic) {
    free(pic->px);
    memset(pic, 0, sizeof(*pic));
}

// The decoder's own way to RGB is made for video, where black is 16 and white 235 (esp_hal_dma, dma2d_ll.h); a JPEG has 0 and
// 255, so shadows and light skies would be lost. So it gives Y, U and V, and the rest is done here, with a little
// ordered noise, or a clear sky would show the steps of 16-bit colour.
// ESP-IDF's documents disagree on the order of those three bytes (jpeg.rst: V U Y; color_types.h: Y U V), so the chip is asked:
// this is one 16 x 16 picture of Y 200, U 100, V 50.
static const uint8_t PROBE[] = {
    0xFF, 0xD8, 0xFF, 0xDB, 0x00, 0x43, 0x00, 0x02, 0x01, 0x01, 0x01, 0x01, 0x01, 0x02, 0x01, 0x01, 0x01, 0x02, 0x02,
    0x02, 0x02, 0x02, 0x04, 0x03, 0x02, 0x02, 0x02, 0x02, 0x05, 0x04, 0x04, 0x03, 0x04, 0x06, 0x05, 0x06, 0x06, 0x06,
    0x05, 0x06, 0x06, 0x06, 0x07, 0x09, 0x08, 0x06, 0x07, 0x09, 0x07, 0x06, 0x06, 0x08, 0x0B, 0x08, 0x09, 0x0A, 0x0A,
    0x0A, 0x0A, 0x0A, 0x06, 0x08, 0x0B, 0x0C, 0x0B, 0x0A, 0x0C, 0x09, 0x0A, 0x0A, 0x0A, 0xFF, 0xDB, 0x00, 0x43, 0x01,
    0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x05, 0x03, 0x03, 0x05, 0x0A, 0x07, 0x06, 0x07, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A,
    0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A,
    0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A,
    0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0x0A, 0xFF, 0xC0, 0x00, 0x11, 0x08, 0x00, 0x10, 0x00, 0x10, 0x03, 0x01, 0x22,
    0x00, 0x02, 0x11, 0x01, 0x03, 0x11, 0x01, 0xFF, 0xC4, 0x00, 0x15, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x09, 0xFF, 0xC4, 0x00, 0x14, 0x10, 0x01, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xC4, 0x00, 0x15, 0x01,
    0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x07, 0x09, 0xFF,
    0xC4, 0x00, 0x14, 0x11, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0xFF, 0xDA, 0x00, 0x0C, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3F, 0x00, 0xA4, 0x00, 0x03,
    0xD3, 0x1D, 0xFF, 0xD9,
};
static signed char order[3] = {-1, -1, -1};   // where Y, U and V are; -1: not asked yet; -2: no sense in the answer

static bool run(jpeg_dec_output_format_t format, const uint8_t *jpg, size_t len, uint8_t *out, size_t cap) {
    // An engine for each photo: they are seconds apart, and it takes internal RAM.
    const jpeg_decode_engine_cfg_t ec = {.timeout_ms = 300};
    const jpeg_decode_cfg_t dc = {.output_format = format, .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR, .conv_std = JPEG_YUV_RGB_CONV_STD_BT601};
    jpeg_decoder_handle_t engine = NULL;
    uint32_t got = 0;
    if (jpeg_new_decoder_engine(&ec, &engine) != ESP_OK) return false;
    bool ok = jpeg_decoder_process(engine, &dc, jpg, len, out, cap, &got) == ESP_OK;
    jpeg_del_decoder_engine(engine);
    return ok;
}

static uint8_t *output(size_t need, size_t *cap) {
    const jpeg_decode_memory_alloc_cfg_t mc = {.buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER};
    return jpeg_alloc_decoder_mem(need, &mc, cap);
}

static void ask_order(void) {
    size_t cap;
    uint8_t *jpg = photo_jpeg_alloc(sizeof(PROBE)), *out = output(16 * 16 * 3, &cap);
    if (jpg && out) {
        memcpy(jpg, PROBE, sizeof(PROBE));
        const int want[3] = {200, 100, 50};
        signed char o[3] = {-2, -2, -2};
        if (run(JPEG_DECODE_OUT_FORMAT_YUV444, jpg, sizeof(PROBE), out, cap))
            for (int c = 0; c < 3; c++) for (int i = 0; i < 3; i++) if (abs(out[i] - want[c]) < 8) o[c] = i;
        if (o[0] < 0 || o[1] < 0 || o[2] < 0) o[0] = -2;
        memcpy(order, o, sizeof(order));
        printf("PHOTOS colour order Y%d U%d V%d\n", o[0], o[1], o[2]);
    }
    free(jpg);
    free(out);
}

static inline unsigned most(int v, int top) { return v < 0 ? 0 : v > top ? top : v; }

static void to_rgb565(const uint8_t *in, uint16_t *out, int w, int h, bool gray) {
    static const uint8_t noise[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};   // 0 to 15
    const int iy = gray ? 0 : order[0], iu = gray ? 0 : order[1], iv = gray ? 0 : order[2], step = gray ? 1 : 3;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++, in += step) {
            int l = in[iy] << 10, u = gray ? 0 : in[iu] - 128, v = gray ? 0 : in[iv] - 128, n = noise[y & 3][x & 3];   // 10 bits of fraction
            int r = (l + 1436 * v) >> 10, g = (l - 352 * u - 731 * v) >> 10, b = (l + 1815 * u) >> 10;
            *out++ = most((r * 31 * 16 / 255 + n) >> 4, 31) << 11 | most((g * 63 * 16 / 255 + n) >> 4, 63) << 5 | most((b * 31 * 16 / 255 + n) >> 4, 31);
        }
}

bool photo_decode(uint8_t *jpg, size_t len, photo_pic_t *pic) {
    camera_jpeg_t j;
    if (!camera_jpeg_fit(jpg, len, &j)) return false;
    if (order[0] == -1) ask_order();
    size_t need = (size_t)j.sw * j.sh * 2, cap = 0;
    if (need > pic->cap) {
        photo_pic_free(pic);
        pic->px = (uint16_t *)output(need, &pic->cap);
        if (!pic->px) { pic->cap = 0; return false; }
    }
    bool ok;
    if (!j.gray && order[0] < 0) ok = run(JPEG_DECODE_OUT_FORMAT_RGB565, jpg, len, (uint8_t *)pic->px, pic->cap);   // the chip's own way after all
    else {
        uint8_t *raw = output((size_t)j.sw * j.sh * (j.gray ? 1 : 3), &cap);
        ok = raw && run(j.gray ? JPEG_DECODE_OUT_FORMAT_GRAY : JPEG_DECODE_OUT_FORMAT_YUV444, jpg, len, raw, cap);
        if (ok) {
            to_rgb565(raw, pic->px, j.sw, j.sh, j.gray);
            esp_cache_msync(pic->px, pic->cap, ESP_CACHE_MSYNC_FLAG_DIR_C2M);   // for hardware that draws it
        }
        free(raw);
    }
    if (!ok) return false;
    pic->w = j.w; pic->h = j.h; pic->stride = j.sw;
    return true;
}
