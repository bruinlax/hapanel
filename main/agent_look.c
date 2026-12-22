#include "agent_look.h"
#include "agent.h"
#include "camera_dev.h"
#include "clock.h"
#include "console.h"
#include "display.h"
#include "privacy.h"
#include "store.h"
#include "ui.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"

#define PIECE (16 * 1024)       // plain bytes in one AGENT PIC over the network
#define USB_PIECE 600
#define QUALITY 85
#define WATCH_QUALITY 75
#define SEEN_US 1000000         // the screen has not said that the look is in front: it is not
#define FETCH_US 2000000        // a picture being fetched is not replaced for this long after each part
#define USABLE (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)
#define INTERNAL_START (12 * 1024)   // the camera does not start below this much usable internal RAM
#define SCREEN_BYTES (CAMERA_W * LOOK_LARGE / 16 * CAMERA_H * LOOK_LARGE / 16 * 2)

static SemaphoreHandle_t lock;  // may be taken with agent.c's lock held, never the other way round
static TaskHandle_t worker;
// Under `lock`.
static look_t L;
static struct { uint8_t *jpg; size_t len; int w, h; unsigned n, sent; int64_t fetched_at; bool half; } pic;
static uint32_t shows;          // ids of what the person starts: from 1 << 30, apart from the assistants'

static atomic_bool allowed;
static _Atomic int64_t seen_at;
static int64_t now_us(void) { return esp_timer_get_time(); }
static void take(void) { xSemaphoreTake(lock, portMAX_DELAY); }

static bool on_screen(void) { return agent_look_keeps_on() && screen_level() > 0; }

static void wipe_pic(void) {
    camera_dev_wipe(pic.jpg, pic.len);
    unsigned n = pic.n, sent = pic.sent;
    memset(&pic, 0, sizeof(pic));
    pic.n = n; pic.sent = sent;
}

static void give(void) {        // and what a change of state brings with it
    static uint32_t said;
    if (L.seq != said) {
        said = L.seq;
        printf("AGENT %s %s%s\n", look_kinds[L.kind], look_states[L.state], L.hidden ? " aside" : "");   // never why, or what was seen
        if (!look_active(&L)) { memset(&L.req.text, 0, sizeof(L.req.text)); wipe_pic(); }
        else if (L.state == LOOK_LIVE || L.state == LOOK_ASKING) wipe_pic();
    }
    bool active = look_active(&L);
    xSemaphoreGive(lock);
    if (active && worker) xTaskNotifyGive(worker);
}

// ---------------------------------------------------------------- the setting
bool agent_look_allowed(void) { return allowed; }
void agent_look_set_allowed(bool on) {
    allowed = on;
    store_set_int("agent_camera", on ? 1 : 0);
    printf("AGENT camera for assistants %s\n", on ? "on" : "off");
    if (on) return;
    take();
    look_act(&L, L.id, LOOK_END, false, now_us());
    give();
}

// ---------------------------------------------------------------- for agent.c
const char *agent_look_request(const char *json, size_t len, bool watch, const char *key, uint32_t id) {
    agent_look_t r;
    const char *why = agent_look_parse(json, len, watch, &r);
    if (why) return why;
    if (!allowed) return "camera-off";
    if (watch && !r.client) return "bad-client";
    take();
    why = look_request(&L, watch, &r, key, id, now_us());
    if (!why) pic.n = pic.sent = 0;
    give();
    memset(&r, 0, sizeof(r));
    return why;
}

// "<id> <picture> <offset>"
const char *agent_look_get(const char *args, int fd, const char *key, const uint8_t seal_key[32]) {
    unsigned id, n, at;
    char tail, what[64];
    if (sscanf(args, "%u %u %u%c", &id, &n, &at, &tail) != 3) return "bad-range";
    size_t most = seal_key ? PIECE : USB_PIECE, len = 0, olen = 0, room = seal_key ? PIECE + AGENT_SEAL_EXTRA : USB_PIECE * 4 / 3 + 8;
    uint8_t *out = heap_caps_malloc(room, MALLOC_CAP_SPIRAM);
    if (!out) return "memory";
    const char *why = NULL;
    take();
    if (!look_may_fetch(&L, id, key) || !pic.jpg) why = "no-picture";
    else if (n != pic.n) why = "newer-picture";
    else if (at >= pic.len) why = "bad-range";
    else {
        len = pic.len - at > most ? most : pic.len - at;
        snprintf(what, sizeof(what), "pic %u %u %u %u", id, n, at, (unsigned)len);
        if (seal_key ? !agent_seal(seal_key, what, pic.jpg + at, len, out)
                     : mbedtls_base64_encode(out, room, &olen, pic.jpg + at, len) != 0) why = "seal";
        else {
            look_fetching(&L, key);
            pic.fetched_at = now_us();
            pic.half = at + len < pic.len;
            if (!pic.half && L.state == LOOK_WATCHING && pic.sent != n) { pic.sent = n; L.pictures++; }
        }
    }
    give();
    if (!why && seal_key) {
        console_printf(fd, "BLOB %u\n", (unsigned)len);
        console_send_bytes(fd, out, len + AGENT_SEAL_EXTRA);
    } else if (!why) { out[olen] = 0; console_printf(fd, "BLOB64 %u %s\n", (unsigned)len, out); }
    camera_dev_wipe(out, room);
    return why;
}

bool agent_look_done(uint32_t id, const char *key, const char *by, bool drop) {
    take();
    bool ok = look_done(&L, id, key, drop, now_us());
    if (ok && L.kind == LOOK_SHOW) snprintf(L.req.from, sizeof(L.req.from), "%s", by);   // who has it now
    give();
    return ok;
}

void agent_look_forget_key(const char *key) {
    take();
    if (L.bound && (!key || !strcmp(L.key, key))) look_act(&L, L.id, LOOK_END, false, now_us());
    give();
}

int agent_look_state(char *out, size_t size) {
    take();
    bool ready = pic.jpg && (L.state == LOOK_SENT || L.state == LOOK_WATCHING);
    bool paused = L.state == LOOK_WATCHING && !on_screen();
    int n = snprintf(out, size, "\"look\":{\"id\":%u,\"kind\":\"%s\",\"state\":\"%s\",\"paused\":%s,\"left\":%d,\"sent\":%d,"
                     "\"picture\":{\"n\":%u,\"bytes\":%u,\"width\":%d,\"height\":%d}}", (unsigned)L.id, look_kinds[L.kind], look_states[L.state],
                     paused ? "true" : "false", look_active(&L) ? look_left(&L, now_us()) : -1, L.pictures, ready ? pic.n : 0,
                     ready ? (unsigned)pic.len : 0, ready ? pic.w : 0, ready ? pic.h : 0);
    give();
    return n;
}

bool agent_look_busy(void) { take(); bool b = look_busy(&L); give(); return b; }

bool agent_look_view(uint32_t *seq, int *left, bool *aside) {
    take();
    bool on = look_on_screen(&L, now_us());
    if (on) { *seq = L.seq; *left = look_left(&L, now_us()); }
    *aside = L.kind != LOOK_ONE && !look_busy(&L);
    give();
    return on;
}

// ---------------------------------------------------------------- for the screen
look_aside_t agent_look_aside(void) {
    take();
    look_aside_t a = !L.hidden || !look_active(&L) ? LOOK_IDLE_NOW : L.kind == LOOK_WATCH ? LOOK_WATCH_ASIDE : LOOK_PICTURE_ASIDE;
    give();
    return a;
}

bool agent_look_open(void) {
    if (ui_touch_is_remote()) { printf("AGENT a remote tap does not open the camera\n"); return false; }
    take();
    bool ok = L.hidden && look_active(&L);
    if (ok) look_unhide(&L);
    else if (allowed && (ok = look_show(&L, (1u << 30) + ++shows, now_us()))) pic.n = pic.sent = 0;
    give();
    return ok;
}

void agent_look_act(uint32_t id, look_act_t act) {
    bool remote = ui_touch_is_remote();
    take();
    if (!look_act(&L, id, act, remote, now_us()) && remote) printf("AGENT a remote tap does not count for the camera\n");
    give();
}

void agent_look_get_rules(look_t *out, int *left) { take(); *out = L; *left = look_left(&L, now_us()); give(); }
void agent_look_seen(bool on) { seen_at = on ? now_us() : 0; }
bool agent_look_keeps_on(void) { return now_us() - seen_at < SEEN_US; }

// ---------------------------------------------------------------- the camera's task
static uint16_t *px[2];          // two pictures for the screen: one shown, one being made
static int front;
static volatile unsigned lowest;  // usable internal RAM while the camera ran

static void show(const uint16_t *p, int s16) {
    if (!display_lock(p ? 200 : portMAX_DELAY)) return;   // the screen must let go before a picture is freed
    agent_look_picture(p, CAMERA_W * s16 / 16, CAMERA_H * s16 / 16);
    if (p) front = p == px[1];
    display_unlock();
}

static void preview(const uint16_t *frame, int s16) {
    if (camera_dev_preview(frame, px[!front], s16)) show(px[!front], s16);
}

static void capture(const uint16_t *frame, bool watch) {
    int64_t t = now_us();
    size_t len = 0;
    uint8_t *jpg = camera_dev_jpeg(frame, 16, watch ? WATCH_QUALITY : QUALITY, &len);
    // One picture: from here on the screen shows the JPEG itself, the way round and as sharp as it will be sent.
    bool ok = jpg && (watch || camera_dev_still(jpg, len, px[!front], LOOK_LARGE));
    if (ok && !watch) show(px[!front], LOOK_LARGE);
    take();
    bool wanted = look_due(&L, now_us());   // unless it ended meanwhile
    if (ok && wanted) {
        wipe_pic();
        pic.jpg = jpg; pic.len = len; pic.w = CAMERA_W; pic.h = CAMERA_H; pic.n++;
        jpg = NULL;
        printf("AGENT picture %u: %u bytes, %d ms\n", pic.n, (unsigned)len, (int)((now_us() - t) / 1000));
    }
    if (wanted) look_taken(&L, ok, now_us());
    give();
    camera_dev_wipe(jpg, jpg ? len : 0);
}

static bool open_camera(void) {
    char why[40] = "memory";
    unsigned room = heap_caps_get_free_size(USABLE);
    for (int i = 0; i < 2; i++) if (!px[i]) px[i] = heap_caps_aligned_calloc(128, 1, SCREEN_BYTES, MALLOC_CAP_SPIRAM);
    if (room >= INTERNAL_START && px[0] && px[1] && camera_dev_open(strncmp(clock_zone(), "America/", 8) && clock_zone()[0] ? 50 : 60, why, sizeof(why))) {
        lowest = room;
        return true;
    }
    printf("AGENT no camera: %s, %u bytes of usable internal RAM free\n", why, room);
    take();
    look_fail(&L, now_us());
    give();
    return false;
}

static void task(void *arg) {
    bool open = false;
    for (;;) {
        take();
        uint32_t client = L.req.client;
        bool active = look_active(&L);
        give();
        if (!active && !open) {     // nothing going on: sleep until something is
            if (px[0] || px[1]) {
                show(NULL, 0);
                for (int i = 0; i < 2; i++) { camera_dev_wipe(px[i], px[i] ? SCREEN_BYTES : 0); px[i] = NULL; }
            }
            privacy_camera_want(false);
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        bool here = !client || agent_client_here(client);   // agent.c's lock, before this one
        take();
        look_tick(&L, now_us(), here);
        bool want = look_wants_camera(&L) && on_screen(), watch = L.kind == LOOK_WATCH;
        give();
        if (want) privacy_camera_want(true);                // the sign first, then the camera
        if (want && !open && privacy_camera_shown()) open = open_camera();
        if (!want && open) {
            open = !camera_dev_close();                     // the sign stays until the sensor has stopped
            if (!open) printf("AGENT camera closed, lowest usable internal RAM %u\n", lowest);
        }
        if (!want && !open) privacy_camera_want(false);
        if (!want || !open) { vTaskDelay(pdMS_TO_TICKS(open ? 500 : 50)); continue; }
        const uint16_t *frame = camera_dev_frame(500);
        unsigned room = heap_caps_get_free_size(USABLE);
        if (room < lowest) lowest = room;
        static int none;
        if (frame) none = 0;
        else if (++none > 12) {                             // it says yes, and sends nothing
            none = 0;
            printf("AGENT no pictures from the camera\n");
            take(); look_fail(&L, now_us()); give();
        }
        if (!frame || !privacy_camera_shown()) continue;
        take();
        bool due = look_due(&L, now_us()) && camera_dev_settled() && !(watch && pic.half && now_us() - pic.fetched_at < FETCH_US);
        give();
        if (!due || watch) preview(frame, watch ? LOOK_SMALL : LOOK_LARGE);
        if (due) capture(frame, watch);
    }
}

void agent_look_start(void) {
    lock = xSemaphoreCreateMutex();
    allowed = store_get_int("agent_camera", 1) == 1;
    // Its stack is in PSRAM: it never touches the flash. CPU 0: camera_dev.h.
    if (xTaskCreatePinnedToCoreWithCaps(task, "look", 8192, NULL, 4, &worker, 0, MALLOC_CAP_SPIRAM) != pdPASS) worker = NULL;
}
