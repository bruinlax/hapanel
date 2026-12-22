#include "mascot_view.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "clock.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "miniz.h"
#include "routine.h"
#include "store.h"

#define FRAME_MS 40
#define SLOW_FRAMES 3      // asleep: every third
#define GROUND 12          // pixels below the ground
#define PICTURE (3 * ROUTINE_SHAPES + ROUTINE_WEAR_SHAPES)   // a body, two faces and a hat
#define HALF 114           // half its width with a waddle, in units

extern const uint8_t faces_start[] asm("_binary_faces_bin_start"), faces_end[] asm("_binary_faces_bin_end");

typedef struct {
    lv_obj_t *obj;
    lv_timer_t *timer;
    lv_image_dsc_t image;
    routine_canvas_t canvas;
    mascot_t mascot;
    float scale;
    uint16_t bg;
    unsigned pleased;
    int skip, n[2], now;
    routine_part_t parts[PICTURE];
    routine_shape_t shapes[2][PICTURE];   // the last picture and this one
} view_t;

// tools/pack_faces.py: "SGVZ", u32 size, and the pack deflated; the chip's ROM has the way back. Or the pack as it is.
static const uint8_t *unpack(const uint8_t *in, size_t len, size_t *size) {
    if (len < 8 || memcmp(in, "SGVZ", 4)) { *size = len; return in; }
    size_t out = in[4] | in[5] << 8 | in[6] << 16 | (size_t)in[7] << 24, from = len - 8;
    *size = out;
    if (out > 1024 * 1024) return NULL;
    uint8_t *data = heap_caps_malloc(out, MALLOC_CAP_SPIRAM);
    tinfl_decompressor *d = heap_caps_malloc(sizeof(*d), MALLOC_CAP_SPIRAM);
    bool ok = false;
    if (data && d) {
        tinfl_init(d);
        ok = tinfl_decompress(d, in + 8, &from, data, data, &out, TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF) == TINFL_STATUS_DONE && out == *size;
    }
    heap_caps_free(d);
    if (!ok) { heap_caps_free(data); return NULL; }
    return data;
}

static const routine_t *pack(void) {   // checked once; NULL: nothing to draw
    static routine_t r;
    static signed char state;
    if (!state) {
        size_t size;
        const uint8_t *data = unpack(faces_start, faces_end - faces_start, &size);
        const char *why = data ? routine_open(&r, data, size) : "they do not unpack";
        if (why) printf("MASCOT the faces are not usable: %s\n", why);
        state = why ? -1 : 1;
    }
    return state > 0 ? &r : NULL;
}

int mascot_face_find(const char *name) {
    const routine_t *r = pack();
    int i = r ? routine_find(r, name) : -1;
    return i >= 0 && routine_listed(r, i) ? i : -1;
}
const char *mascot_face_name(int face) { const routine_t *r = pack(); return r && face >= 0 ? routine_name(r, face) : ""; }
void mascot_face_names(char *out, size_t size) {
    const routine_t *r = pack();
    size_t n = 0;
    out[0] = 0;
    for (int i = 0; r && i < r->n_names; i++)
        if (routine_listed(r, i) && n + ROUTINE_NAME + 4 < size) n += snprintf(out + n, size - n, "%s\"%s\"", n ? "," : "", routine_name(r, i));
}

// ---------------------------------------------------------------- what it wears
static volatile int wear = MASCOT_BARE;   // MASCOT_AUTO, MASCOT_BARE or a scene
static volatile bool wear_read;
int mascot_wear_count(void) { const routine_t *r = pack(); return r ? r->n_wear : 0; }
static int wear_scene(int i) { int a, b; const routine_t *r = pack(); return r ? routine_wear(r, i, &a, &b) : -1; }
const char *mascot_wear_name(int i) { return mascot_face_name(wear_scene(i)); }
static bool wear_find(const char *what, int *out) {
    if (!strcmp(what, "auto")) { *out = MASCOT_AUTO; return true; }
    if (!strcmp(what, "off")) { *out = MASCOT_BARE; return true; }
    for (int i = 0; i < mascot_wear_count(); i++) if (!strcmp(what, mascot_wear_name(i))) { *out = wear_scene(i); return true; }
    return false;
}
static int wear_setting(void) {
    if (!wear_read) {
        char what[ROUTINE_NAME] = "auto";
        int w = MASCOT_AUTO;
        if (store_get_str("wear", what, sizeof(what))) wear_find(what, &w);   // gone from the pack since: by the day
        wear = w;
        wear_read = true;
    }
    return wear;
}
bool mascot_wear_set(const char *what) {
    int w;
    if (!wear_find(what, &w)) return false;
    wear = w;
    wear_read = true;
    store_set_str("wear", what);
    printf("MASCOT wears: %s\n", what);
    return true;
}
const char *mascot_wear_get(void) { int w = wear_setting(); return w == MASCOT_AUTO ? "auto" : w == MASCOT_BARE ? "off" : mascot_face_name(w); }
static int worn(void) {
    const routine_t *r = pack();
    struct tm t;
    return r ? mascot_wears(r, wear_setting(), clock_local(&t) ? (t.tm_mon + 1) * 100 + t.tm_mday : 0) : MASCOT_BARE;
}
const char *mascot_wear_now(void) { return mascot_face_name(worn()); }

static uint32_t pleased_at;
static unsigned pleased;
void mascot_view_please(void) { pleased++; pleased_at = lv_tick_get(); }

static void draw(view_t *v) {
    mascot_frame_t f;
    if (v->pleased != pleased) { v->pleased = pleased; mascot_please(&v->mascot, lv_tick_elaps(pleased_at)); }
    int hat = worn();
    mascot_worn(&v->mascot, hat);
    mascot_step(&v->mascot, lv_tick_get(), &f);
    if (f.slow && ++v->skip < SLOW_FRAMES) return;
    v->skip = 0;
    f.pose.x = v->canvas.w / 2.0f + f.pose.x * v->scale;
    f.pose.y = v->canvas.h - GROUND;
    f.pose.scale = v->scale;
    routine_shape_t *was = v->shapes[v->now], *s = v->shapes[!v->now];
    memset(s, 0, sizeof(v->shapes[0]));   // compared below, with what lies between the fields
    int n = routine_eval(v->mascot.r, f.body, f.ms, &f.pose, f.face, f.n_faces, hat, s, PICTURE);
    routine_box_t b = routine_changed(was, v->n[v->now], s, n, v->canvas.w, v->canvas.h);
    if (b.x1 <= b.x0) return;   // the same picture
    v->now = !v->now;
    v->n[v->now] = n;
    routine_fill(&v->canvas, b, v->bg, s, n);
    lv_area_t c, a;
    lv_obj_get_coords(v->obj, &c);
    a = (lv_area_t){c.x1 + b.x0, c.y1 + b.y0, c.x1 + b.x1 - 1, c.y1 + b.y1 - 1};
    lv_obj_invalidate_area(v->obj, &a);
}

// How it keeps up, over the last few seconds on the screen (STATUS): pictures a second, and ms to make one.
static mascot_speed_t speed;
mascot_speed_t mascot_view_speed(void) { return speed; }

static void tick(lv_timer_t *t) {
    view_t *v = lv_timer_get_user_data(t);
    static int64_t since, last, sum, most;
    static int turns;
    if (lv_screen_active() != lv_obj_get_screen(v->obj) || !screen_on()) return;
    int64_t now = esp_timer_get_time();
    if (now - last > 1000000) { since = now; sum = most = turns = 0; }   // it was not on the screen
    last = now;
    draw(v);
    int64_t took = esp_timer_get_time() - now;
    sum += took; turns++;
    if (took > most) most = took;
    if (now - since >= 3000000) {
        speed = (mascot_speed_t){.fps = turns * 1e6f / (now - since), .ms = sum / 1000.0f / turns, .most_ms = most / 1000.0f};
        since = now; sum = most = turns = 0;
    }
}

// Touched on the ball or a shoe: it plays something. Nothing lies under the rest of its picture.
static void on_touch(lv_event_t *e) {
    view_t *v = lv_event_get_user_data(e);
    lv_area_t c;
    lv_point_t at;
    lv_obj_get_coords(v->obj, &c);
    lv_indev_get_point(lv_indev_active(), &at);
    float x = (at.x - c.x1 - v->canvas.w / 2.0f) / v->scale - v->mascot.x, y = (at.y - c.y1 - v->canvas.h + GROUND) / v->scale;
    if (x * x + (y + 108) * (y + 108) > 100 * 100 && !(fabsf(x) < 45 && y > -30 && y < 6)) return;
    int k = mascot_touch(&v->mascot);
    if (k >= 0) printf("MASCOT touched: %s\n", routine_name(v->mascot.r, k));
}

static void on_delete(lv_event_t *e) {
    view_t *v = lv_event_get_user_data(e);
    lv_timer_delete(v->timer);
    heap_caps_free(v->canvas.px);
    heap_caps_free(v);
}

lv_obj_t *mascot_view(lv_obj_t *parent, int w, int h, float scale, bool walks, uint32_t bg) {
    const routine_t *r = pack();
    view_t *v = r ? heap_caps_malloc(sizeof(*v), MALLOC_CAP_SPIRAM) : NULL;
    uint16_t *px = v ? heap_caps_malloc((size_t)w * h * 2, MALLOC_CAP_SPIRAM) : NULL;
    if (!px) { heap_caps_free(v); return NULL; }
    memset(v, 0, sizeof(*v));
    v->canvas = (routine_canvas_t){px, w, h, v->parts, PICTURE};
    v->scale = scale;
    v->bg = lv_color_to_u16(lv_color_hex(bg));
    routine_fill(&v->canvas, (routine_box_t){0, 0, w, h}, v->bg, NULL, 0);
    mascot_init(&v->mascot, r, walks ? w / 2.0f / scale - HALF : 0, lv_tick_get());
    v->image.header = (lv_image_header_t){.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = w, .h = h, .stride = w * 2};
    v->image.data = (const uint8_t *)px;
    v->image.data_size = (uint32_t)w * h * 2;
    v->obj = lv_image_create(parent);
    lv_image_set_src(v->obj, &v->image);
    lv_obj_set_size(v->obj, w, h);
    lv_obj_set_user_data(v->obj, v);
    lv_obj_add_event_cb(v->obj, on_delete, LV_EVENT_DELETE, v);
    lv_obj_add_flag(v->obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(v->obj, on_touch, LV_EVENT_PRESSED, v);
    v->timer = lv_timer_create(tick, FRAME_MS, v);
    return v->obj;
}
void mascot_view_want(lv_obj_t *o, mascot_want_t want) {
    if (o) mascot_want(&((view_t *)lv_obj_get_user_data(o))->mascot, want);
}
void mascot_view_face(lv_obj_t *o, int face, bool once, unsigned round) {
    if (o) mascot_face(&((view_t *)lv_obj_get_user_data(o))->mascot, face, once, round);
}
