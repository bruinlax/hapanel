// What the mascot wears (main/routine.c, main/mascot.c), with the pack of faces/ (run.sh makes it).
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mascot.h"

extern int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("%s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
#define MAX (3 * ROUTINE_SHAPES + ROUTINE_WEAR_SHAPES)

static int draw(const routine_t *r, const char *body, const routine_mount_t *m, int n, int worn, routine_shape_t *out) {
    routine_pose_t pose = {.x = 100, .y = 300, .scale = 1};
    memset(out, 0, MAX * sizeof(*out));
    return routine_eval(r, routine_find(r, body), 100, &pose, m, n, worn, out, MAX);
}

void test_wear(void) {
    static uint8_t data[65536], broken[65536];
    static routine_shape_t with[MAX], bare[MAX];
    FILE *f = fopen("/tmp/faces.bin", "rb");
    size_t len = f ? fread(data, 1, sizeof(data), f) : 0;
    if (f) fclose(f);
    routine_t r;
    const char *why = routine_open(&r, data, len);
    CHECK(!why);
    if (why) return;
    // By the day, over the new year, and nothing while the date is not known.
    int santa = routine_find(&r, "santa_hat"), party = routine_find(&r, "party_hat");
    CHECK(santa >= 0 && party >= 0 && !routine_listed(&r, santa));
    const struct { int day, want; } days[] = {{0, -1}, {1130, -1}, {1201, santa}, {1222, santa}, {1226, santa}, {1227, -1}, {1230, -1},
                                              {1231, party}, {101, party}, {102, -1}, {704, -1}};
    for (size_t i = 0; i < sizeof(days) / sizeof(days[0]); i++) {
        CHECK(mascot_wears(&r, MASCOT_AUTO, days[i].day) == days[i].want);
        CHECK(mascot_wears(&r, MASCOT_BARE, days[i].day) == -1);
        CHECK(mascot_wears(&r, party, days[i].day) == party);
    }
    // In every face the hat is only added: all the rest is drawn as before, in the same order.
    for (int k = 0; k < r.n_names; k++) {
        const char *name = routine_name(&r, k);
        if (k == santa || k == party || !strcmp(name, "walk") || !strcmp(name, "stand") || !strcmp(name, "stamp") || !strcmp(name, "foot_tap")) continue;
        for (uint32_t ms = 0; ms < routine_ms(&r, k); ms += 170) {
            routine_mount_t m = {k, ms, 1};
            int a = draw(&r, "stand", &m, 1, santa, with), b = draw(&r, "stand", &m, 1, -1, bare), at = 0;
            while (at < b && !memcmp(&with[at], &bare[at], sizeof(*with))) at++;
            CHECK(a > b && !memcmp(&with[at + a - b], &bare[at], (b - at) * sizeof(*with)));
        }
    }
    // It turns with the face, and half as far halfway to one that does not.
    int asleep = routine_find(&r, "asleep"), hello = routine_find(&r, "hello");
    float turn[3];
    for (int i = 0; i < 3; i++) {
        routine_mount_t m[2] = {{asleep, 0, 1 - i / 2.0f}, {hello, 0, i / 2.0f}};
        int a = draw(&r, "stand", m, 2, santa, with), last = -1;
        uint16_t fur = 0;
        for (int k = 0; k < a; k++) if (fabsf(with[k].rx - 10.5f) < 0.01f) { last = k; fur = with[k].color; }
        CHECK(last > 0 && fur && with[last].alpha == 255);
        turn[i] = last > 0 ? asinf(with[last].sn) * 57.3f : 0;
    }
    CHECK(fabsf(turn[0] - turn[2] - 6) < 0.2f && fabsf(turn[1] - (turn[0] + turn[2]) / 2) < 0.2f);
    // One hat at a time: a face with its own does not come by a touch while he wears one, and does without.
    int wave = routine_find(&r, "wave");
    data[16 + wave * 20 + 19] |= 0x80;
    CHECK(routine_open(&r, data, len) == NULL && routine_bare(&r, wave) && !routine_bare(&r, hello) && routine_listed(&r, wave));
    uint32_t round = routine_ms(&r, wave);
    CHECK(round > 0 && round <= 60000);
    for (int worn = 0; worn < 2; worn++) {
        mascot_t m;
        mascot_frame_t fr;
        int seen = 0, others = 0;
        uint32_t t = 1000;
        mascot_init(&m, &r, 200, 7);
        mascot_want(&m, MASCOT_AWAKE);
        mascot_worn(&m, worn ? santa : -1);
        mascot_step(&m, t, &fr);
        for (int i = 0; i < 300; i++) {
            int k = mascot_touch(&m);
            if (k == wave) seen++; else others += k >= 0;
            for (int s = 0; s < 60; s++) mascot_step(&m, t += 90, &fr);
        }
        for (int i = 0, was = -1; i < 60000; i++) {   // and by itself
            mascot_step(&m, t += 100, &fr);
            if (m.reacting == wave && was != wave) seen++;
            was = m.reacting;
        }
        CHECK(others > 100 && (worn ? !seen : seen > 5));
        mascot_face(&m, wave, true, 1);               // by name: also with a hat on
        mascot_step(&m, t += 100, &fr);
        CHECK(m.face == wave);
    }
    data[16 + wave * 20 + 19] &= 0x7f;
    CHECK(routine_open(&r, data, len) == NULL);
    // Damaged packs are refused or do no harm (address sanitizer).
    srand(1);
    int opened = 0;
    for (int i = 0; i < 3000; i++) {
        memcpy(broken, data, len);
        for (int k = 0; k < 3; k++) broken[6 + rand() % (i % 2 ? len - 6 : 900)] = (uint8_t)rand();
        if (routine_open(&r, broken, len)) continue;
        opened++;
        for (int k = 0; k < r.n_names; k++) {
            routine_mount_t m[2] = {{k, 50, 0.5f}, {(k + 1) % r.n_names, 90, 0.5f}};
            int from, to, w = routine_wear(&r, k % 3, &from, &to);
            routine_pose_t pose = {.x = 100, .y = 300, .scale = 1};
            int n = routine_eval(&r, k, 100, &pose, m, 2, w, with, MAX);
            if (n < 0 || n > MAX) opened = -100000;
        }
    }
    CHECK(opened > 0);
}
