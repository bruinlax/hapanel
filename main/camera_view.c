#include "camera_view.h"
#include "autohide.h"
#include "brightness.h"
#include "board.h"
#include "camera_src.h"
#include "clock.h"
#include "dash.h"
#include "display.h"
#include "ha_auth.h"
#include "icons.h"
#include "store.h"
#include "ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/jpeg_decode.h"
#include "driver/ppa.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#define C_CARD 0x1f2731
#define C_BUTTON 0x2c3642
#define C_TEXT 0xeef2f6
#define C_DIM 0x9aa7b4
#define C_LIVE 0x69f0ae
#define C_BAD 0xffb74d
#define SHEET_W 704             // 11/16 of 1024 x 576: the scaler works in sixteenths
#define SHEET_H 396
#define HEAD_H 72
#define PILL_H 60               // full screen: the controls after a tap, in the bottom right corner
#define CORNER 16
#define ASK_S 60                // "Still watching?" stays this long
#define KEEP_ON_MIN 30          // the limit, also while the setting is off
#define JPG_MAX (1536 * 1024)
#define OUT_BYTES (BOARD_SCREEN_W * BOARD_SCREEN_H * 2)
#define STALE_US 5000000        // no new picture for this long: it is not live. A shorter gap is not worth a word
#define STILL_GAP_MS 700        // still pictures: from one request to the next, at least
#define SLOW_US 4000000         // the link is judged over this long
// Internal RAM that DMA can reach: what drivers, Wi-Fi and the hash hardware need. (MALLOC_CAP_INTERNAL alone counts
// about 39 KB more that they cannot use.) Below USABLE_MIN the video ends; it does not start below USABLE_START.
#define USABLE (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)
#define USABLE_MIN (12 * 1024)
#define USABLE_START (16 * 1024)
#define USABLE_DIP (6 * 1024)   // nor may it dip below this between two looks
#define REOPEN_US 20000000      // a slow link: open the stream again after this long, which drops what waits on the way

static int64_t now_us(void) { return esp_timer_get_time(); }
static uint32_t usable_free(void) { return heap_caps_get_free_size(USABLE); }

// ---------------------------------------------------------------- shared between the screen and the dashboard's task
typedef enum { S_CONNECTING, S_LIVE, S_AGAIN, S_NONE, S_MEMORY } state_t;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t fd_lock;       // the open request's socket: closing the view shuts it down
static int live_fd = -1;
static volatile bool open_, covered, full;
static volatile unsigned gen;           // changes with every view opened
static char entity[72];
static uint16_t *still;                 // the picture the card had: shown until the first one comes
static int still_w, still_h;
static volatile state_t state;
static bool new_source;                 // the next picture is the first from `from`
static int from;
static volatile int rung, interval_ms;  // the source of the picture on the screen, and the time between its pictures lately
static volatile int64_t last_us;        // when the last picture was shown
static volatile unsigned frames, dropped, kbytes;
static volatile unsigned lowest_usable;               // during this view (or the last one)
static volatile float shown_s, arrived_s, kbytes_s;     // over the last few seconds of it
static int limit_s;                     // tests: instead of the setting

bool camera_view_wanted(void) { return open_ && !covered; }

// ---------------------------------------------------------------- settings
int camera_keep_on(void) { return store_get_int("live_on", KEEP_ON_MIN); }
void camera_set_keep_on(int minutes) { store_set_int("live_on", minutes); }
void camera_map(char *out, size_t size) { if (!store_get_str("live_map", out, size)) out[0] = 0; }
bool camera_set_map(const char *map) { return camera_src_valid(map) && store_set_str("live_map", map) == ESP_OK; }

// ---------------------------------------------------------------- the JPEG decoder and the scaler (the dashboard's task)
static jpeg_decoder_handle_t jpeg;
static ppa_client_handle_t ppa;
static uint8_t *dec;            // the last picture, decoded at its own size
static size_t dec_size;

static uint8_t *decode(uint8_t *jpg, size_t len, int *w, int *h, int *stride_w, int *stride_h) {
    const jpeg_decode_engine_cfg_t ec = {.timeout_ms = 200};
    const ppa_client_config_t pc = {.oper_type = PPA_OPERATION_SRM};
    if (!jpeg && jpeg_new_decoder_engine(&ec, &jpeg) != ESP_OK) { jpeg = NULL; return NULL; }
    if (!ppa && ppa_register_client(&pc, &ppa) != ESP_OK) { ppa = NULL; return NULL; }
    camera_jpeg_t j;
    if (!camera_jpeg_fit(jpg, len, &j)) return NULL;
    size_t need = (size_t)j.sw * j.sh * 2;
    if (need > dec_size) {
        free(dec);
        const jpeg_decode_memory_alloc_cfg_t mc = {.buffer_direction = JPEG_DEC_ALLOC_OUTPUT_BUFFER};
        dec = jpeg_alloc_decoder_mem(need, &mc, &dec_size);
        if (!dec) { dec_size = 0; return NULL; }
    }
    const jpeg_decode_cfg_t dc = {.output_format = j.gray ? JPEG_DECODE_OUT_FORMAT_GRAY : JPEG_DECODE_OUT_FORMAT_RGB565,
                                  .rgb_order = JPEG_DEC_RGB_ELEMENT_ORDER_BGR, .conv_std = JPEG_YUV_RGB_CONV_STD_BT601};
    uint32_t got = 0;
    if (jpeg_decoder_process(jpeg, &dc, jpg, len, dec, dec_size, &got) != ESP_OK) return NULL;
    if (j.gray)   // a camera's night picture: to RGB565, from the end, in place
        for (size_t i = (size_t)j.sw * j.sh; i-- > 0;) {
            unsigned g = dec[i];
            ((uint16_t *)dec)[i] = (g >> 3) << 11 | (g >> 2) << 5 | g >> 3;
        }
    *w = j.w; *h = j.h; *stride_w = j.sw; *stride_h = j.sh;
    return dec;
}

// A block of a picture, times s16/16, to the top left of `out`.
static bool scale(const void *in, int stride_w, int stride_h, int x, int y, int bw, int bh, int s16, void *out, size_t out_size, int ow, int oh) {
    const ppa_srm_oper_config_t c = {
        .in = {.buffer = in, .pic_w = stride_w, .pic_h = stride_h, .block_w = bw, .block_h = bh, .block_offset_x = x,
               .block_offset_y = y, .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .out = {.buffer = out, .buffer_size = out_size, .pic_w = ow, .pic_h = oh, .srm_cm = PPA_SRM_COLOR_MODE_RGB565},
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_0, .scale_x = s16 / 16.0f, .scale_y = s16 / 16.0f, .mode = PPA_TRANS_MODE_BLOCKING};
    return ppa_do_scale_rotate_mirror(ppa, &c) == ESP_OK;
}

uint16_t *camera_decode_cover(uint8_t *jpg, size_t len, int w, int h) {
    int iw, ih, sw, sh;
    if (!decode(jpg, len, &iw, &ih, &sw, &sh)) return NULL;
    int a = (w * 16 + iw - 1) / iw, b = (h * 16 + ih - 1) / ih, s16 = a > b ? a : b;
    int bw = w * 16 / s16, bh = h * 16 / s16;
    size_t size = ((size_t)w * h * 2 + 127) & ~127;
    uint16_t *out = heap_caps_aligned_calloc(128, 1, size, MALLOC_CAP_SPIRAM);
    if (out && !scale(dec, sw, sh, (iw - bw) / 2, (ih - bh) / 2, bw, bh, s16, out, size, w, h)) { free(out); out = NULL; }
    return out;
}

// ---------------------------------------------------------------- requests that can be cut short
static void set_fd(int fd) {
    xSemaphoreTake(fd_lock, portMAX_DELAY);
    live_fd = fd;
    xSemaphoreGive(fd_lock);
}
static void cut(void) {
    if (!fd_lock) return;
    xSemaphoreTake(fd_lock, portMAX_DELAY);
    if (live_fd >= 0) shutdown(live_fd, SHUT_RDWR);
    xSemaphoreGive(fd_lock);
}

// GET url. The token goes to Home Assistant only. NULL: no answer; *status is set when there was one.
static esp_http_client_handle_t get(const char *url, bool ha, int timeout_ms, int *status) {
    esp_http_client_config_t cfg = {.url = url, .timeout_ms = timeout_ms, .crt_bundle_attach = esp_crt_bundle_attach,
                                    .buffer_size = 4608, .buffer_size_tx = 4608,   // over 4 KB: in PSRAM
                                    .disable_auto_redirect = true};
    *status = -1;
    if (!fd_lock) fd_lock = xSemaphoreCreateMutex();
    esp_http_client_handle_t c = fd_lock ? esp_http_client_init(&cfg) : NULL;
    if (!c) return NULL;
    bool ok = true;
    if (ha) {
        char *auth = malloc(1040);
        ok = auth != NULL;
        if (ok) memcpy(auth, "Bearer ", 7);
        ok = ok && ha_auth_token(auth + 7, 1024) && esp_http_client_set_header(c, "Authorization", auth) == ESP_OK;
        if (auth) memset(auth, 0, 1040);
        free(auth);
    }
    if (ok && esp_http_client_open(c, 0) == ESP_OK) {
        set_fd(esp_http_client_get_socket(c));
        if (esp_http_client_fetch_headers(c) >= 0) *status = esp_http_client_get_status_code(c);
    }
    if (*status > 0) return c;
    set_fd(-1);
    esp_http_client_cleanup(c);
    return NULL;
}
static void done(esp_http_client_handle_t c) { set_fd(-1); esp_http_client_cleanup(c); }

// The heap's low mark is since the start: when it falls during a view, that dip came between two looks. (It adds up the
// lows of separate regions, so the real low may be higher.)
static unsigned low_before;
static bool enough_memory(void) {
    unsigned n = usable_free(), low = heap_caps_get_minimum_free_size(USABLE);
    if (low >= low_before || low > n) low = n;
    if (low < lowest_usable) lowest_usable = low;
    if (n >= USABLE_MIN && low >= USABLE_DIP) return true;
    if (state != S_MEMORY) printf("LIVE stopped: %u bytes of usable internal RAM left, %u at the lowest\n", n, low);
    state = S_MEMORY;
    return false;
}

// Every picture that arrived, shown or not: the speeds in STATUS.
static void count_arrival(size_t len, bool restart) {
    static int64_t since;
    static unsigned n, bytes, shown0;
    int64_t t = now_us();
    if (restart) { since = t; n = bytes = 0; shown0 = frames; return; }
    n++; bytes += len;
    if (t - since < 3000000) return;
    float dt = (t - since) / 1e6f;
    arrived_s = n / dt; shown_s = (frames - shown0) / dt; kbytes_s = bytes / dt / 1024;
    since = t; n = bytes = 0; shown0 = frames;
}

static bool read_all(esp_http_client_handle_t c, uint8_t *to, int n) {
    while (n > 0) {
        int r = esp_http_client_read(c, (char *)to, n > 8192 ? 8192 : n);
        if (r <= 0) return false;
        to += r; n -= r;
        if (open_ && !enough_memory()) return false;
    }
    return true;
}

static uint8_t *grow(uint8_t *buf, size_t *size, size_t need) {
    if (need <= *size) return buf;
    free(buf);
    *size = (need + need / 2 + 4095) & ~4095;
    buf = heap_caps_aligned_alloc(128, *size, MALLOC_CAP_SPIRAM);
    if (!buf) *size = 0;
    return buf;
}

uint8_t *camera_still(const char *id, int w, int h, size_t *len, int *status, bool own) {
    char base[128], url[256];
    *len = 0; *status = -1;
    if (!ha_auth_base(base, sizeof(base))) return NULL;
    // Home Assistant scales it down to about this size first: a smaller download, and always a JPEG the decoder reads.
    snprintf(url, sizeof(url), "%s/api/camera_proxy/%s?width=%d&height=%d", base, id, w, h);
    esp_http_client_handle_t c = get(url, true, 15000, status);
    if (!c) return NULL;
    uint8_t *buf = NULL;
    size_t size = 0, n = 0;
    int64_t total = esp_http_client_get_content_length(c);
    if (*status == 200 && total <= JPG_MAX) {
        size = total > 0 ? total : 256 * 1024;
        buf = heap_caps_aligned_alloc(128, size, MALLOC_CAP_SPIRAM);
        while (buf && n < size && own == camera_view_wanted()) {
            int r = esp_http_client_read(c, (char *)buf + n, size - n > 4096 ? 4096 : size - n);
            if (r <= 0) break;
            n += r;
        }
        if (!n || (total > 0 && n < size)) { free(buf); buf = NULL; }   // cut short: not a picture
    }
    done(c);
    *len = buf ? n : 0;
    return buf;
}

// ---------------------------------------------------------------- the screen (LVGL task, or the display lock held)
static lv_obj_t *scr, *root, *card, *stage, *pic, *bar, *state_label, *controls, *note, *ask;
static int64_t shown_us;                // the view came to the front
static lv_timer_t *timer;
static lv_image_dsc_t dsc[2];
static uint8_t *out[2];                 // the two scaled pictures: one on the screen, one being made
static int front;

static void fit_now(void) {   // the picture on the screen at the new size, until the next one is made for it
    const lv_image_dsc_t *d = lv_image_get_src(pic);
    if (!d) return;
    int w = full ? BOARD_SCREEN_W : SHEET_W, h = full ? BOARD_SCREEN_H : SHEET_H;
    int a = w * 256 / d->header.w, b = h * 256 / d->header.h;
    lv_image_set_scale(pic, a < b ? a : b);
}

// Full screen: a word in the corner, only when no picture has come for a while. Cameras print the time at the top left.
static void show_note(void) {
    bool on = full && now_us() - (last_us > shown_us ? last_us : shown_us) > STALE_US;
    lv_obj_set_hidden(note, !on);
    if (!on) return;
    const char *t = rung == 3 && state == S_LIVE ? "Still pictures" : lv_label_get_text(state_label);
    if (strcmp(lv_label_get_text(note), t)) lv_label_set_text(note, t);
    lv_obj_align(note, LV_ALIGN_BOTTOM_RIGHT, -CORNER, autohide_shown(controls) ? -CORNER - PILL_H - 8 : -CORNER);
}

static void layout(bool to_full) {
    full = to_full;
    lv_obj_set_style_bg_opa(root, full ? LV_OPA_COVER : LV_OPA_60, 0);
    lv_obj_set_size(card, full ? BOARD_SCREEN_W : SHEET_W + 40, full ? BOARD_SCREEN_H : SHEET_H + HEAD_H + 20);
    lv_obj_center(card);
    lv_obj_set_style_radius(card, full ? 0 : 12, 0);
    lv_obj_set_style_bg_color(card, full ? lv_color_black() : lv_color_hex(C_CARD), 0);
    lv_obj_set_size(stage, full ? BOARD_SCREEN_W : SHEET_W, full ? BOARD_SCREEN_H : SHEET_H);
    lv_obj_align(stage, LV_ALIGN_TOP_MID, 0, full ? 0 : HEAD_H);
    lv_obj_set_hidden(bar, full);          // full screen is only the picture, until a tap
    autohide_show(controls, false);
    show_note();
    fit_now();
    printf("LIVE %s\n", full ? "full screen" : "sheet");
}

static void on_stage(lv_event_t *e) { (void)e; if (full) autohide_show(controls, !autohide_shown(controls)); else layout(true); }
static void on_size(lv_event_t *e) { (void)e; layout(!full); }
static void on_close(lv_event_t *e) { (void)e; camera_view_close(); }
static void on_root(lv_event_t *e) { if (!full && lv_event_get_target(e) == root) camera_view_close(); }

static uint32_t idle_s(void) { return lv_display_get_inactive_time(NULL) / 1000; }
static uint32_t limit(void) { int m = camera_keep_on(); return limit_s ? limit_s : (m > 0 ? m : KEEP_ON_MIN) * 60; }
bool camera_view_keeps_on(void) { return root && !covered && (limit_s || camera_keep_on() > 0); }

static void words(char *t, size_t size, uint32_t *color) {
    int64_t gap = interval_ms * 1500LL;
    bool fresh = last_us && now_us() - last_us < (gap > STALE_US ? gap : STALE_US);
    *color = C_DIM;
    if (state == S_MEMORY) { snprintf(t, size, "Not enough memory"); *color = C_BAD; }
    else if (state == S_NONE && !fresh) { snprintf(t, size, "Not available"); *color = C_BAD; }
    else if (state != S_CONNECTING && fresh) {   // also just lost: the last picture stays as it is
        *color = C_LIVE;
        if (rung == 3 && interval_ms <= 1500) snprintf(t, size, "Still pictures");
        else if (rung == 3) snprintf(t, size, "Still pictures, every %d s", (interval_ms + 500) / 1000);
        else if (interval_ms > 1300) snprintf(t, size, "A picture every %d s", (interval_ms + 500) / 1000);
        else if (interval_ms > 300) snprintf(t, size, "Live, %d a second", (1000 + interval_ms / 2) / interval_ms);
        else snprintf(t, size, "Live");
    } else if (state == S_CONNECTING) snprintf(t, size, "Connecting");
    else { snprintf(t, size, "Reconnecting"); *color = C_BAD; }
}

static void tick(lv_timer_t *t) {
    (void)t;
    if (ui_app() != APP_HA || clock_showing() || !screen_on()) { camera_view_close(); return; }
    bool was = covered;
    covered = lv_screen_active() != scr;   // a message, a question or the settings are in front
    if (covered && !was) cut();
    if (!covered && was) { state = S_CONNECTING; shown_us = now_us(); dash_cameras_changed(); }
    char s[40];
    uint32_t color;
    words(s, sizeof(s), &color);
    if (strcmp(lv_label_get_text(state_label), s)) {
        lv_label_set_text(state_label, s);
        lv_obj_set_style_text_color(state_label, lv_color_hex(color), 0);
        lv_obj_set_style_image_opa(pic, color == C_LIVE ? LV_OPA_COVER : LV_OPA_40, 0);   // an old picture looks old
        printf("LIVE state: %s\n", s);
    }
    show_note();
    // Nobody touched it for a long time: ask, and then stop.
    uint32_t idle = idle_s(), max = limit(), wait = limit_s ? 20 : ASK_S;
    bool asking = idle >= max;
    if (asking == lv_obj_has_flag(ask, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_set_hidden(ask, !asking);
        printf("LIVE %s\n", asking ? "still watching?" : "still watched");
    }
    if (idle >= max + wait) { printf("LIVE nobody answered\n"); camera_view_close(); }
}

static lv_obj_t *box(lv_obj_t *parent) {
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}
static lv_obj_t *label(lv_obj_t *parent, const lv_font_t *font, uint32_t color, const char *t) {
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_text(l, t);
    return l;
}
static lv_obj_t *button(lv_obj_t *parent, int w, const char *t, lv_event_cb_t cb) {
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, w, 52);
    lv_obj_set_style_bg_color(b, lv_color_hex(C_BUTTON), 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_t *l = label(b, &lv_font_montserrat_20, C_TEXT, t);
    lv_obj_center(l);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return l;
}

static void see_through(lv_obj_t *o) {   // on the picture
    lv_obj_set_style_bg_color(o, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_50, 0);
    lv_obj_set_style_radius(o, 20, 0);
}
static void over_picture(const char *glyph, lv_event_cb_t cb) {
    lv_obj_t *b = box(controls);
    lv_obj_set_size(b, 72, PILL_H);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    lv_obj_center(label(b, &mdi_36, C_TEXT, glyph));
}

void camera_view_open(lv_obj_t *screen, const char *id, const char *name, const uint16_t *px, int w, int h) {
    camera_view_close();
    scr = screen;
    root = box(scr);
    lv_obj_set_size(root, BOARD_SCREEN_W, BOARD_SCREEN_H);
    lv_obj_set_style_bg_color(root, lv_color_black(), 0);
    lv_obj_add_event_cb(root, on_root, LV_EVENT_CLICKED, NULL);
    card = box(root);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    stage = box(card);
    lv_obj_set_style_bg_color(stage, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(stage, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(stage, on_stage, LV_EVENT_CLICKED, NULL);
    pic = lv_image_create(stage);
    lv_obj_center(pic);
    bar = box(card);
    lv_obj_set_size(bar, SHEET_W + 40, HEAD_H);
    lv_obj_set_style_pad_hor(bar, 20, 0);
    lv_obj_set_flex_flow(bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bar, 14, 0);
    lv_obj_t *title = label(bar, &lv_font_montserrat_28, C_TEXT, name);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_set_height(title, lv_font_get_line_height(&lv_font_montserrat_28));
    lv_obj_set_flex_grow(title, 1);
    state_label = label(bar, &lv_font_montserrat_20, C_DIM, "Connecting");
    lv_obj_set_style_text_font(button(bar, 72, MDI_BRIGHTNESS, brightness_opener), &mdi_36, 0);
    button(bar, 150, "Full screen", on_size);
    button(bar, 100, "Close", on_close);
    controls = box(root);
    lv_obj_set_size(controls, 3 * 72, PILL_H);
    lv_obj_align(controls, LV_ALIGN_BOTTOM_RIGHT, -CORNER, -CORNER);
    see_through(controls);
    lv_obj_set_flex_flow(controls, LV_FLEX_FLOW_ROW);
    over_picture(MDI_BRIGHTNESS, brightness_opener);
    over_picture(MDI_FULLSCREEN_EXIT, on_size);
    over_picture(MDI_CLOSE, on_close);
    autohide_add(controls);
    note = label(root, &lv_font_montserrat_20, C_DIM, "");
    see_through(note);
    lv_obj_set_style_pad_hor(note, 16, 0);
    lv_obj_set_style_pad_ver(note, 8, 0);
    shown_us = now_us();
    ask = box(root);
    lv_obj_set_size(ask, 520, 180);
    lv_obj_center(ask);
    lv_obj_set_style_bg_color(ask, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_bg_opa(ask, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(ask, 20, 0);
    lv_obj_align(label(ask, &lv_font_montserrat_28, C_TEXT, "Still watching?"), LV_ALIGN_TOP_MID, 0, 28);
    lv_obj_align(lv_obj_get_parent(button(ask, 220, "Keep watching", NULL)), LV_ALIGN_BOTTOM_MID, 0, -24);   // any touch does
    lv_obj_add_flag(ask, LV_OBJ_FLAG_HIDDEN);

    size_t size = ((size_t)w * h * 2 + 127) & ~127;
    uint16_t *copy = px ? heap_caps_aligned_alloc(128, size, MALLOC_CAP_SPIRAM) : NULL;
    if (copy) memcpy(copy, px, (size_t)w * h * 2);
    taskENTER_CRITICAL(&mux);
    uint16_t *old = still;
    still = copy; still_w = w; still_h = h;
    snprintf(entity, sizeof(entity), "%s", id);
    state = S_CONNECTING;
    last_us = 0; frames = dropped = kbytes = 0; interval_ms = 0;
    lowest_usable = usable_free(); shown_s = arrived_s = kbytes_s = 0;
    covered = false; open_ = true; gen++;
    taskEXIT_CRITICAL(&mux);
    free(old);
    layout(false);
    timer = lv_timer_create(tick, 250, NULL);
    printf("LIVE open\n");
    cut();   // a card's still picture on its way: the live view goes first
    dash_cameras_changed();
}

void camera_view_close(void) {
    if (!root) return;
    open_ = false;
    lv_timer_delete(timer);
    lv_obj_add_flag(root, LV_OBJ_FLAG_HIDDEN);
    lv_image_set_src(pic, NULL);
    lv_obj_delete_async(root);   // it may be one of its own buttons that closes it
    root = pic = NULL;
    timer = NULL;
    cut();
    dash_cameras_changed();
    printf("LIVE closed after %u pictures\n", frames);
}

// ---------------------------------------------------------------- playing (the dashboard's task)
typedef enum { END_STOP, END_NONE, END_LOST, END_BEHIND, END_SLOW, END_RETRY } end_t;   // RETRY: time to try a better source
static unsigned my_gen;
static bool alive(void) { return camera_view_wanted() && gen == my_gen; }

// Scales the decoded picture for the view and puts it on the screen.
static bool put(const void *in, int w, int h, int sw, int sh) {
    int tw = full ? BOARD_SCREEN_W : SHEET_W, th = full ? BOARD_SCREEN_H : SHEET_H;
    int a = tw * 16 / w, b = th * 16 / h, s16 = a < b ? a : b;
    if (s16 < 1) return false;
    int ow = w * s16 / 16, oh = h * s16 / 16, back = 1 - front;
    if (!scale(in, sw, sh, 0, 0, w, h, s16, out[back], OUT_BYTES, ow, oh)) return false;
    if (!display_lock(500)) return true;   // the screen is busy: this one is dropped
    if (alive() && pic) {
        dsc[back] = (lv_image_dsc_t){.header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = ow, .h = oh, .stride = ow * 2},
                                     .data_size = ow * oh * 2, .data = out[back]};
        lv_image_set_src(pic, &dsc[back]);
        lv_image_set_scale(pic, 256);
        if (full != (tw == BOARD_SCREEN_W)) fit_now();   // the size was changed meanwhile
        front = back;
    }
    display_unlock();
    return true;
}

static bool show(uint8_t *jpg, size_t len) {
    int w, h, sw, sh;
    if (!decode(jpg, len, &w, &h, &sw, &sh) || !put(dec, w, h, sw, sh)) return false;
    int64_t t = now_us();
    if (new_source) { new_source = false; rung = from; interval_ms = 0; }
    else if (last_us && state == S_LIVE) {
        int d = (t - last_us) / 1000;
        interval_ms = interval_ms ? (interval_ms * 7 + d) / 8 : d;
    }
    if (!frames) printf("LIVE first picture: %dx%d, %u bytes\n", w, h, (unsigned)len);
    last_us = t;
    frames++;
    state = S_LIVE;
    return true;
}

// The length of the next picture, from the lines before it; -1 at the end of the stream.
static long next_part(esp_http_client_handle_t c, int64_t *began) {
    char line[128];
    long len = -1;
    *began = 0;
    for (int lines = 0; lines < 24;) {
        size_t n = 0;
        for (;;) {
            char ch;
            if (esp_http_client_read(c, &ch, 1) != 1) return -1;
            if (!*began) *began = now_us();
            if (ch == '\n') break;
            if (ch != '\r' && n < sizeof(line) - 1) line[n++] = ch;
        }
        line[n] = 0;
        lines++;
        if (!n && len >= 0) return len;
        long l = camera_part_length(line);
        if (l >= 0) len = l;
    }
    return -1;
}

static void begin(int r) {   // what is on the screen stays, with its words, until the first picture from here
    from = r;
    new_source = true;
    if (!frames) rung = r;
}

// Until the stream ends, or (not 0) `until`.
static end_t play(int r, const char *url, bool ha, int64_t until) {
    begin(r);
    int status;
    esp_http_client_handle_t c = get(url, ha, 6000, &status);
    if (!c) return END_NONE;
    static uint8_t *jpg;
    static size_t jpg_size;
    end_t end = END_NONE;
    unsigned n = 0, skipped = 0, bad = 0, slow = 0, came = 0;
    int64_t ready = now_us(), since = ready, start = ready, waited = 0, body = 0;
    count_arrival(0, true);
    while (status == 200 && alive()) {
        int64_t began, t;
        long len = next_part(c, &began);
        if (len <= 0 || len > JPG_MAX || !(jpg = grow(jpg, &jpg_size, len)) || !read_all(c, jpg, len)) break;
        t = now_us();
        kbytes += len / 1024; came++;
        if (!n) esp_http_client_set_timeout_ms(c, 5000);   // the first picture may need the camera to wake up
        waited += began - ready; body += t - began;
        // The next picture was already here, all of it: the panel is behind, so this one is passed over for a newer one.
        if (n && began - ready < 1000 && t - began < 8000 && skipped < 3) { skipped++; dropped++; }
        else {
            skipped = 0;
            if (show(jpg, len)) bad = 0;
            else if (++bad >= 3) break;   // not a picture this panel can read
        }
        n++;
        count_arrival(len, false);
        if (!enough_memory()) break;
        ready = now_us();
        if (until && ready > until) { end = END_RETRY; break; }
        // The link never rests between pictures: they pile up on the way, and what is shown gets older and older.
        if (ready - since > SLOW_US) {
            slow = waited < (ready - since) / 25 && body > (ready - since) / 2 ? slow + 1 : 0;
            bool few = came * 1000000LL < ready - since;   // under one a second
            since = ready; waited = body = came = 0;
            if (slow >= 2 && few) { end = END_SLOW; break; }
            if (slow >= 2 && ready - start > REOPEN_US) { end = END_BEHIND; break; }
        }
    }
    done(c);
    free(jpg); jpg = NULL; jpg_size = 0;
    if (!alive() || state == S_MEMORY) return END_STOP;
    return end != END_NONE ? end : n > 5 && bad < 3 ? END_LOST : END_NONE;
}

// Still pictures, one after the other. Each is asked for when the last is on the screen, so a slow link gives fewer
// pictures, not older ones. Until `until` (0: one picture).
static end_t stills(int64_t until) {
    begin(3);
    count_arrival(0, true);
    for (int failed = 0; alive() && failed < 3;) {
        int64_t t = now_us();
        size_t len;
        int status;
        uint8_t *jpg = camera_still(entity, full ? BOARD_SCREEN_W : SHEET_W, full ? 576 : SHEET_H, &len, &status, true);
        if (!alive() || !enough_memory()) { free(jpg); return END_STOP; }
        if (jpg) { kbytes += len / 1024; }
        if (jpg && show(jpg, len)) { failed = 0; count_arrival(len, false); }
        else { failed++; state = frames ? S_AGAIN : S_CONNECTING; printf("LIVE still picture: HTTP %d\n", status); }
        free(jpg);
        if (now_us() >= until) return END_RETRY;
        int left = STILL_GAP_MS - (int)((now_us() - t) / 1000);
        if (left > 0) vTaskDelay(pdMS_TO_TICKS(left));
    }
    return alive() ? END_NONE : END_STOP;
}

// The address of source r for this camera; false when it has none.
static bool source(int r, const char *map, char *url, size_t size, bool *ha) {
    char id[128], base[128];
    snprintf(id, sizeof(id), "%s", entity);
    if (r == 0 && camera_src_find(map, entity, url, size)) {
        *ha = !strncmp(url, "camera.", 7);
        if (!*ha) return true;
        snprintf(id, sizeof(id), "%s", url);
    } else if (r < 2) {
        snprintf(id, sizeof(id), "%s%s", entity, r ? "_panel_small" : "_panel");
        dash_shared_t *d = dash_lock();
        dash_entity_t *e = dash_store_find(&d->store, id);
        bool there = e && !dash_unavailable(e);
        dash_unlock();
        if (!there) return false;
    }
    *ha = true;
    return ha_auth_base(base, sizeof(base)) && (size_t)snprintf(url, size, "%s/api/camera_proxy_stream/%s", base, id) < size;
}

void camera_view_run(void) {
    if (!camera_view_wanted()) return;
    taskENTER_CRITICAL(&mux);
    my_gen = gen;
    uint16_t *first = still;
    int w = still_w, h = still_h;
    still = NULL;
    taskEXIT_CRITICAL(&mux);
    char *map = calloc(1, CAMERA_MAP_MAX), *url = malloc(CAMERA_MAP_MAX);
    for (int i = 0; i < 2; i++) out[i] = heap_caps_aligned_calloc(128, 1, OUT_BYTES, MALLOC_CAP_SPIRAM);
    if (!map || !url || !out[0] || !out[1] || usable_free() < USABLE_START) {
        state = S_MEMORY;
        printf("LIVE not enough memory: %u usable internal\n", (unsigned)usable_free());
    } else {
        camera_map(map, CAMERA_MAP_MAX);
        low_before = heap_caps_get_minimum_free_size(USABLE);
        if (first && ppa) put(first, w, h, w, h);
    }
    static const char *const ends[] = {"stopped", "no use", "lost", "behind, opened again for the newest", "the link is too slow for it", "a better one is tried again"};
    int lowest = 0;               // sources before it are too much for the link, for now
    int quick = 0, tries = 0;     // streams that ended within 10 s, one after the other; tries in vain (camera_retry_s)
    int64_t not_before[4] = {0};  // a second choice that gave nothing is left alone for a minute: more time for still pictures
    int64_t lost_at = 0, better_us = 60000000;   // better_us: how long a second choice of video plays before the first is tried again
    while (alive()) {
        if (state == S_MEMORY) { vTaskDelay(pdMS_TO_TICKS(200)); continue; }
        end_t end = END_NONE;
        for (int r = lowest; r < 4 && end == END_NONE && alive() && state != S_MEMORY; r++) {
            bool ha, better = false;
            for (int q = 0; q < r && r < 3 && !better; q++) better = source(q, map, url, CAMERA_MAP_MAX, &ha);
            if (r < 3 && !source(r, map, url, CAMERA_MAP_MAX, &ha)) continue;
            int64_t t = now_us();
            if (better && t < not_before[r]) continue;
            int wait_s = camera_retry_s(tries, lost_at ? (t - lost_at) / 1000000 : -1);
            unsigned before = frames;
            printf("LIVE source %d\n", r);
            // The entity of a better source can also come back while this one plays (Home Assistant has started again).
            end = r == 3 ? stills(t + wait_s * 1000000LL) : play(r, url, ha, r && (better || lost_at) ? t + better_us : 0);
            int64_t took = now_us() - t;
            printf("LIVE source %d ended: %s, %u pictures\n", r, ends[end], frames - before);
            if (r < 3 && took > 60000000) tries = 0;   // it plays well again
            if (end == END_SLOW || (end == END_BEHIND && r == 0)) {
                bool small = r == 0 && source(1, map, url, CAMERA_MAP_MAX, &ha);
                if (small) lowest = 1;
                else if (end == END_SLOW) lowest = 3;
            }
            if (end == END_NONE && frames == before) not_before[r] = now_us() + 60000000;
            if (end == END_LOST) {
                state = S_AGAIN;
                if (took >= 10000000) { quick = tries = 0; lost_at = now_us(); }
                else if (++quick > 2) { quick = 2; end = END_NONE; }
            }
            if (end == END_RETRY) {
                lowest = 0;
                if (r == 3) tries++;
                else if (better_us < 600000000) better_us *= 2;
            }
            // Another source comes next: meanwhile one still picture, so that what is on the screen does not get old.
            if ((end == END_LOST || (r < 2 && end == END_NONE)) && frames && now_us() - last_us > 2000000 && alive()) stills(0);
        }
        if (!alive() || state == S_MEMORY || end == END_SLOW || end == END_BEHIND || end == END_RETRY) continue;
        if (end == END_NONE) { state = lost_at && now_us() - lost_at < 120000000 ? S_AGAIN : S_NONE; lowest = 0; }
        for (int i = 0; i < (end == END_NONE ? 30 : 5) && alive(); i++) vTaskDelay(pdMS_TO_TICKS(100));
    }
    // The screen lets go of the pictures before they are freed.
    if (display_lock(portMAX_DELAY)) {
        if (pic) lv_image_set_src(pic, NULL);
        display_unlock();
    }
    for (int i = 0; i < 2; i++) { free(out[i]); out[i] = NULL; }
    free(first); free(map); free(url);
    free(dec); dec = NULL; dec_size = 0;
}

// ---------------------------------------------------------------- console
static const char *const SOURCES[] = {"panel", "panel_small", "camera", "stills"};
void camera_view_status(char *o, size_t size) {   // in STATUS: this view, or the last one. No camera's name
    static const char *const names[] = {"connecting", "live", "reconnecting", "not available", "no memory"};
    snprintf(o, size, "{\"open\":%s,\"state\":\"%s\",\"source\":\"%s\",\"pictures\":%u,\"passed_over\":%u,\"pictures_s\":%.1f,\"arrived_s\":%.1f,"
             "\"bytes_s\":%u,\"usable_lowest\":%u}", open_ ? "true" : "false", names[state], frames || open_ ? SOURCES[rung] : "", frames, dropped,
             shown_s, arrived_s, (unsigned)(kbytes_s * 1024), lowest_usable);
}
void camera_view_command(const char *a, bool usb, char *o, size_t size) {
    if (usb && !strncmp(a, " LIMIT ", 7)) { limit_s = atoi(a + 7); snprintf(o, size, "OK"); return; }   // tests: seconds
    if (usb && !strncmp(a, " HOG ", 5)) {   // tests: take usable internal RAM until this many bytes are free (0: give it back)
        static void *hog[128];
        static int n;
        unsigned left = atoi(a + 5);
        while (n) free(hog[--n]);
        while (left && n < 128 && usable_free() > left + 1024 && (hog[n] = heap_caps_malloc(1024, USABLE))) n++;
        snprintf(o, size, "OK %u free", (unsigned)usable_free());
        return;
    }
    if (usb && !strncmp(a, " SOURCE ", 8)) { snprintf(o, size, camera_set_map(strcmp(a + 8, "-") ? a + 8 : "") ? "OK" : "ERR invalid"); return; }
    static const char *const names[] = {"connecting", "live", "reconnecting", "not available", "no memory"};
    snprintf(o, size, "{\"open\":%s,\"covered\":%s,\"full\":%s,\"controls\":%s,\"state\":\"%s\",\"source\":%d,\"interval_ms\":%d,\"pictures\":%u,\"dropped\":%u,\"kbytes\":%u,"
             "\"age_ms\":%d,\"heap_usable\":%u,\"heap_psram\":%u}", open_ ? "true" : "false", covered ? "true" : "false", full ? "true" : "false", root && (!full || autohide_shown(controls)) ? "true" : "false", names[state], rung,
             interval_ms, frames, dropped, kbytes, last_us ? (int)((now_us() - last_us) / 1000) : -1, (unsigned)usable_free(),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}
