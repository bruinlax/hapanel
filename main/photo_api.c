#include "photo_api.h"
#include "agent.h"
#include "agent_req.h"
#include "clock.h"
#include "console.h"
#include "display.h"
#include "photo_card.h"
#include "photo_show.h"
#include "photo_store.h"
#include "photos_app.h"
#include "ui.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "mbedtls/base64.h"

#define LIST_MAX 40      // photos in one answer
#define PIECE 4096       // of one read back
#define USB_PIECE 600

static const char *const card_names[] = {"off", "none", "ready", "unformatted", "failed"};
static const char *where_name(int w) { return w == PHOTO_CARD ? "card" : "builtin"; }
static bool where_of(const char *s, photo_where_t *w) {
    if (!s[0]) *w = PHOTO_ANYWHERE;
    else if (!strcmp(s, "builtin")) *w = PHOTO_BUILTIN;
    else if (!strcmp(s, "card")) *w = PHOTO_CARD;
    else return false;
    return true;
}

static const char *summary(int fd) {
    photo_space_t b, c;
    photo_space(PHOTO_BUILTIN, &b);
    photo_space(PHOTO_CARD, &c);
    photo_settings_t s = photo_settings();
    char now[PHOTO_NAME_MAX + 1] = "";
    if (!display_lock(1000)) return "busy";
    bool shown = photo_show_active(), saver = photo_saver_active() || clock_saver(), paused = photo_show_paused();
    photo_show_now(now, sizeof(now));
    display_unlock();
    console_printf(fd,
        "{\"photos\":%d,\"list\":%u,\"builtin\":{\"photos\":%d,\"total\":%llu,\"free\":%llu},"
        "\"card\":{\"state\":\"%s\",\"photos\":%d,\"total\":%llu,\"free\":%llu,\"skipped\":%d},"
        "\"show\":{\"state\":\"%s\",\"photo\":\"%s\"},"
        "\"settings\":{\"auto\":%s,\"interval\":%d,\"shuffle\":%s,\"clock\":%s,\"clock_position\":\"%s\",\"clock_size\":\"%s\",\"saver\":\"%s\",\"saver_after\":%d},"
        "\"limits\":{\"width\":%d,\"height\":%d,\"bytes\":%d,\"photos\":%d,\"name\":%d}}\n",
        photo_count(), photo_generation(), b.photos, (unsigned long long)b.total, (unsigned long long)b.free_bytes,
        card_names[photo_card_state()], c.photos, (unsigned long long)c.total, (unsigned long long)c.free_bytes, photo_card_skipped(),
        saver ? "saver" : !shown ? "stopped" : paused ? "paused" : "showing", now,
        s.by_hand ? "false" : "true", s.interval_s, s.shuffle ? "true" : "false", s.clock ? "true" : "false", photo_corner_names[s.corner], s.large ? "large" : "normal",
        photo_saver_names[s.saver], s.saver_s, PHOTO_W, PHOTO_H, PHOTO_BYTES_MAX, PHOTO_MAX, PHOTO_NAME_MAX);
    return NULL;
}

static const char *list(int from, int fd) {
    size_t cap = LIST_MAX * (PHOTO_NAME_MAX + 90) + 64, n;
    char *o = heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (!o) return "memory";
    n = snprintf(o, cap, "{\"photos\":%d,\"list\":%u,\"from\":%d,\"items\":[", photo_count(), photo_generation(), from);
    photo_t p;
    for (int i = 0; i < LIST_MAX && photo_at(from + i, &p); i++)
        n += snprintf(o + n, cap - n, "%s{\"name\":\"%s\",\"where\":\"%s\",\"bytes\":%u,\"width\":%d,\"height\":%d%s}", i ? "," : "", p.name,
                      where_name(p.where), (unsigned)p.bytes, p.w, p.h, p.bad ? ",\"bad\":true" : "");
    console_printf(fd, "%s]}\n", o);
    free(o);
    return NULL;
}

// The photo being read back, kept between its pieces.
static uint8_t *held;
static size_t held_len;
static char held_name[PHOTO_NAME_MAX + 1];
static unsigned held_list;
static const char *get_piece(const char *name, uint32_t at, photo_where_t where, int fd, const uint8_t *key) {
    photo_t p;
    if (!photo_at(photo_find(name, where), &p)) return "no-photo";
    if (!held || at == 0 || strcmp(held_name, p.name) || held_list != photo_generation()) {
        free(held);
        held = photo_read(&p, &held_len);
        if (!held) return "unreadable";
        strcpy(held_name, p.name);
        held_list = photo_generation();
    }
    const char *why = NULL;
    if (at >= held_len) why = "bad-range";
    else {
        size_t most = key ? PIECE : USB_PIECE, n = held_len - at > most ? most : held_len - at, room = key ? n + AGENT_SEAL_EXTRA : USB_PIECE * 4 / 3 + 8, olen = 0;
        uint8_t *box = heap_caps_malloc(room, MALLOC_CAP_SPIRAM);
        char what[PHOTO_NAME_MAX + 40];
        snprintf(what, sizeof(what), "photo %s %u %u", p.name, (unsigned)at, (unsigned)n);
        if (!box) why = "memory";
        else if (key ? !agent_seal(key, what, held + at, n, box) : mbedtls_base64_encode(box, room, &olen, held + at, n) != 0) why = "seal";
        else if (key) { console_printf(fd, "BLOB %u\n", (unsigned)n); console_send_bytes(fd, box, room); }
        else { box[olen] = 0; console_printf(fd, "BLOB64 %u %s\n", (unsigned)n, box); }
        free(box);
        if (!why && at + n < held_len) return NULL;
    }
    free(held);   // the last piece
    held = NULL;
    return why;
}

static const char *get(const char *name, uint32_t at, photo_where_t where, int fd, const uint8_t *key) {
    static atomic_flag busy = ATOMIC_FLAG_INIT;   // USB and the network are two tasks
    if (atomic_flag_test_and_set(&busy)) return "busy";
    const char *why = get_piece(name, at, where, fd, key);
    atomic_flag_clear(&busy);
    return why;
}

static int pick(const char *v, const char *const *names, int n) {
    for (int i = 0; i < n; i++) if (!strcmp(v, names[i])) return i;
    return -1;
}
static bool number(const char *v, int *out) { char tail; return sscanf(v, "%d%c", out, &tail) == 1; }

static const char *set(const char *k, const char *v) {
    static const char *const off_on[] = {"off", "on"}, *const sizes[] = {"normal", "large"};
    photo_settings_t s = photo_settings();
    if (!strcmp(k, "interval")) { if (!number(v, &s.interval_s)) return "bad-value"; }
    else if (!strcmp(k, "saver_after")) { if (!number(v, &s.saver_s)) return "bad-value"; }
    else if (!strcmp(k, "auto")) { int on = pick(v, off_on, 2); if (on < 0) return "bad-value"; s.by_hand = !on; }
    else if (!strcmp(k, "shuffle")) s.shuffle = pick(v, off_on, 2);
    else if (!strcmp(k, "clock")) s.clock = pick(v, off_on, 2);
    else if (!strcmp(k, "clock_position")) s.corner = pick(v, photo_corner_names, 5);
    else if (!strcmp(k, "clock_size")) s.large = pick(v, sizes, 2);
    else if (!strcmp(k, "saver")) s.saver = pick(v, photo_saver_names, 4);
    else return "unknown-setting";
    if (s.shuffle < 0 || s.clock < 0 || s.large < 0) return "bad-value";
    if (!display_lock(1000)) return "busy";
    bool ok = photo_settings_set(&s);
    display_unlock();
    return ok ? NULL : "bad-value";
}

static const char *show(const char *cmd, const char *name, photo_where_t where) {
    if (!display_lock(1000)) return "busy";
    const char *why = NULL;
    bool start = !strcmp(cmd, "START"), on = photo_show_active() && !photo_saver_active();
    if (start || !strcmp(cmd, "SHOW")) {
        int i = start ? -1 : photo_find(name, where);
        photo_t p;
        if (start ? photo_playable() == 0 : i < 0) why = start ? "no-photos" : "no-photo";
        else if (!start && photo_at(i, &p) && p.bad) why = "unreadable";
        else photos_focus(i);
    } else if (!strcmp(cmd, "STOP")) {
        if (photo_saver_active() || clock_saver()) clock_leave();
        else if (ui_app() == APP_PHOTOS) ui_open(APP_HOME);
    } else if (!on) why = "not-showing";
    else if (!strcmp(cmd, "NEXT")) photo_show_step(1);
    else if (!strcmp(cmd, "PREVIOUS")) photo_show_step(-1);
    else photo_show_pause(!strcmp(cmd, "PAUSE"));
    display_unlock();
    return why;
}

const char *photo_api(const char *args, int fd, const uint8_t key[32], const uint8_t *data, size_t len) {
    char cmd[12] = "", a[PHOTO_NAME_MAX + 2] = "", b[20] = "", c[12] = "", tail;
    int n = sscanf(args, "%11s %41s %19s %11s %c", cmd, a, b, c, &tail);
    const char *why = NULL;
    photo_where_t where;
    int v;
    if (n <= 0) return summary(fd);
    if (n > 4) return "bad-request";
    if (!strcmp(cmd, "LIST")) return n == 1 ? list(0, fd) : n == 2 && number(a, &v) && v >= 0 ? list(v, fd) : "bad-range";
    if (!strcmp(cmd, "ADD")) {
        photo_t p;
        if (n > 3 || !where_of(b, &where)) return "bad-request";
        if ((why = photo_add(a, data, len, where, &p))) return why;
        console_printf(fd, "OK %s %u %d %d\n", where_name(p.where), (unsigned)p.bytes, p.w, p.h);
        return NULL;
    }
    if (!strcmp(cmd, "GET")) {
        if (n < 3 || !where_of(c, &where) || !number(b, &v) || v < 0) return "bad-range";
        return get(a, v, where, fd, key);
    }
    if (!strcmp(cmd, "DELETE")) why = n >= 2 && n <= 3 && where_of(b, &where) ? photo_delete(a, where) : "bad-request";
    else if (!strcmp(cmd, "MOVE")) why = n >= 3 && where_of(c, &where) && number(b, &v) && v >= 0 ? photo_move(a, where, v) : "bad-request";
    else if (!strcmp(cmd, "SHOW")) why = n >= 2 && n <= 3 && where_of(b, &where) ? show(cmd, a, where) : "bad-request";
    else if (n == 1 && (!strcmp(cmd, "START") || !strcmp(cmd, "STOP") || !strcmp(cmd, "NEXT") || !strcmp(cmd, "PREVIOUS") || !strcmp(cmd, "PAUSE") ||
                        !strcmp(cmd, "RESUME"))) why = show(cmd, "", PHOTO_ANYWHERE);
    else if (!strcmp(cmd, "SET")) why = n == 3 ? set(a, b) : "bad-request";
    else if (!strcmp(cmd, "CARD") && n == 2) {   // formatting one: only on the display
        if (!PHOTO_CARD_BUILT) return "no-card";
        if (!strcmp(a, "ON") || !strcmp(a, "OFF")) photo_card_use(a[1] == 'N');
        else if (!strcmp(a, "LOOK")) photo_card_look();
        else return "bad-request";
        console_printf(fd, "OK %s\n", card_names[photo_card_state()]);
        return NULL;
    } else if (!key && !strcmp(cmd, "TEST") && n == 2) photo_card_test_pull(!strcmp(a, "PULL"));   // USB: as if the card were taken out
    else return "unknown-command";
    if (!why) console_printf(fd, "OK\n");
    return why;
}
