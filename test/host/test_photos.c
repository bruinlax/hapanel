// Host tests for the Photos app: names and JPEG files (photo_rules.c), the order of a show, what the screen does when
// nobody touches it, and the file store in flash (photo_flash.c) with the power cut at every step.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "photo_flash.h"
#include "photo_rules.h"

extern int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static void test_names(void) {
    CHECK(photo_name_ok("beach.jpg") && photo_name_ok("IMG_0042.JPG") && photo_name_ok("a.jpeg") && photo_name_ok("2026-12-22.b.jpg"));
    const char *bad[] = {"", ".jpg", "a", "beach.png", "../a.jpg", "a/b.jpg", "a\\b.jpg", ".hidden.jpg", "a b.jpg", "a%2f.jpg", "a\n.jpg", "\xc3\xa9.jpg",
                         "order", ".jpeg", "c:a.jpg", "a.jpg/", "1234567890123456789012345678901234567.jpg"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) CHECK(!photo_name_ok(bad[i]));
}

// ---------------------------------------------------------------- JPEG files
static uint8_t file[4000];
static size_t n;
static void put(const void *p, size_t k) { memcpy(file + n, p, k); n += k; }
static void seg(int marker, const void *body, size_t k) {
    uint8_t h[4] = {0xFF, marker, (k + 2) >> 8, (k + 2) & 255};
    put(h, 4); put(body, k);
}
static void make(int sof, int w, int h, int sampling, int parts, bool extras) {
    uint8_t zero[70] = {0}, f[18] = {8, h >> 8, h & 255, w >> 8, w & 255, parts, 1, sampling, 0, 2, 0x11, 1, 3, 0x11, 1};
    n = 0;
    put("\xFF\xD8", 2);
    seg(0xE0, "JFIF\0\1\1\0\0\1\0\1\0\0", 14);
    if (extras) { seg(0xE1, "Exif\0\0GPS 12.345 N", 18); seg(0xE2, "ICC_PROFILE", 11); seg(0xFE, "a comment", 9); }
    seg(0xDB, zero, 65);
    seg(sof, f, 6 + 3 * parts);
    seg(0xC4, zero, 20);
    if (extras) seg(0xED, "Photoshop", 9);
    seg(0xDA, "\3\1\0\2\x11\3\x11\0\x3f\0" + 0, 10);
    if (parts == 1) file[n - 10] = 1;
    put("\x12\xFF\x00\x34\xFF\xD0\x56", 7);
    put("\xFF\xD9", 2);
}
static const char *run(int *w, int *h) { size_t k = n; const char *why = photo_check(file, &k, w, h); n = k; return why; }
static bool refused(const char *want) { int w, h; const char *why = run(&w, &h); return why && !strcmp(why, want); }

static void test_jpeg(void) {
    int w = 0, h = 0;
    make(0xC0, 1024, 600, 0x22, 3, false);
    size_t plain = n;
    CHECK(!run(&w, &h) && w == 1024 && h == 600 && n == plain);
    make(0xC0, 1024, 600, 0x22, 3, true);
    put("more pictures follow", 20);
    CHECK(!run(&w, &h) && n == plain && !memmem(file, n, "GPS", 3) && !memmem(file, n, "comment", 7) && !memmem(file, n, "Photoshop", 9) && memmem(file, n, "JFIF", 4));
    make(0xC0, 450, 600, 0x11, 1, false); CHECK(!run(&w, &h) && w == 450);
    make(0xC2, 1024, 600, 0x22, 3, false); CHECK(refused("unsupported-jpeg"));   // progressive
    make(0xC1, 1024, 600, 0x22, 3, false); CHECK(refused("unsupported-jpeg"));
    make(0xC0, 1024, 600, 0x12, 3, false); CHECK(refused("unsupported-jpeg"));   // 4:4:0
    make(0xC0, 1024, 600, 0x41, 3, false); CHECK(refused("unsupported-jpeg"));   // 4:1:1
    make(0xC0, 1024, 600, 0x22, 4, false); CHECK(refused("unsupported-jpeg"));   // CMYK
    make(0xC0, 1025, 600, 0x22, 3, false); CHECK(refused("too-large"));
    make(0xC0, 1024, 601, 0x22, 3, false); CHECK(refused("too-large"));
    make(0xC0, 0, 600, 0x22, 3, false); CHECK(refused("unsupported-jpeg"));
    n = 0; put("\x89PNG\r\n\x1a\n0000", 12); CHECK(refused("not-a-jpeg"));
    n = 0; CHECK(refused("not-a-jpeg"));
    make(0xC0, 1024, 600, 0x22, 3, true);
    static uint8_t whole[4000];
    size_t len = n;
    memcpy(whole, file, n);
    for (size_t k = 0; k < len; k++) {   // cut off anywhere: never accepted, never read past (the sanitizer looks)
        uint8_t *part = malloc(k ? k : 1);
        size_t kk = k;
        memcpy(part, whole, k);
        const char *why = photo_check(part, &kk, &w, &h);
        CHECK(why != NULL);
        free(part);
    }
    srand(7);
    for (int i = 0; i < 20000; i++) {   // damaged anywhere: accepted or not, never read or written past
        uint8_t *part = malloc(len);
        size_t kk = len;
        memcpy(part, whole, len);
        for (int j = 0; j < 3; j++) part[rand() % len] = rand();
        if (!photo_check(part, &kk, &w, &h) && (kk > len || w > PHOTO_W || h > PHOTO_H || w < 16 || h < 16)) CHECK(false);
        free(part);
    }
}

// ---------------------------------------------------------------- the order
static photo_deck_t d;
static void test_deck(void) {
    photo_deck_make(&d, 0, true, -1, 5);
    CHECK(photo_deck_now(&d) == -1 && photo_deck_step(&d, 1) == -1 && photo_deck_step(&d, -1) == -1);
    photo_deck_make(&d, 3, false, 1, 5);
    CHECK(photo_deck_now(&d) == 1 && photo_deck_step(&d, 1) == 2 && photo_deck_step(&d, 1) == 0 && photo_deck_step(&d, -1) == 2);
    photo_deck_make(&d, 1, true, -1, 5);
    CHECK(photo_deck_step(&d, 1) == 0 && photo_deck_step(&d, 1) == 0);
    photo_deck_make(&d, 7, true, 4, 99);
    CHECK(photo_deck_now(&d) == 4);
    int last = -1, orders = 0;
    char was[8] = "", is[8];
    for (int round = 0; round < 200; round++) {
        int seen[7] = {0};
        for (int i = 0; i < 7; i++) {
            int now = photo_deck_now(&d);
            CHECK(now != last && now >= 0 && now < 7);
            seen[now]++; is[i] = '0' + now; last = now;
            photo_deck_step(&d, 1);
        }
        is[7] = 0;
        orders += strcmp(was, is) != 0;
        strcpy(was, is);
        for (int i = 0; i < 7; i++) CHECK(seen[i] == 1);
    }
    CHECK(orders > 190);
    photo_deck_make(&d, 9999, false, -1, 1); CHECK(d.n == PHOTO_MAX);
}

// ---------------------------------------------------------------- nobody touches it
static void test_rest(void) {
    rest_in_t i = {.clock_s = 120, .photos = 3, .time_known = true};   // as installed: nothing new
    i.idle_s = 119; CHECK(photo_rest(&i) == REST_NONE);
    i.idle_s = 120; CHECK(photo_rest(&i) == REST_CLOCK);
    i.saver_s = 60; CHECK(photo_rest(&i) == REST_CLOCK);   // a time but no screen saver
    i.stays = true; CHECK(photo_rest(&i) == REST_DIM);
    i.stays = false; i.time_known = false; CHECK(photo_rest(&i) == REST_NONE);
    i.time_known = true; i.clock_s = 0; CHECK(photo_rest(&i) == REST_NONE);
    i.clock_s = 120; i.off_s = 300; i.idle_s = 300; CHECK(photo_rest(&i) == REST_OFF);

    i = (rest_in_t){.clock_s = 120, .saver_s = 300, .off_s = 1800, .saver = SAVER_PHOTOS_CLOCK, .photos = 3, .time_known = true};
    i.idle_s = 200; CHECK(photo_rest(&i) == REST_NONE);    // it takes the clock's place, at its own time
    i.idle_s = 300; CHECK(photo_rest(&i) == REST_SAVER_PHOTOS);
    i.idle_s = 1800; CHECK(photo_rest(&i) == REST_OFF);    // and does not keep the screen on
    i.idle_s = 300; i.time_known = false; CHECK(photo_rest(&i) == REST_SAVER_PHOTOS);
    i.photos = 0; CHECK(photo_rest(&i) == REST_NONE);      // no photos, no time: nothing false, nothing empty
    i.time_known = true; CHECK(photo_rest(&i) == REST_SAVER_CLOCK);
    i.saver = SAVER_CLOCK; i.photos = 3; CHECK(photo_rest(&i) == REST_SAVER_CLOCK);
    i.busy = true; CHECK(photo_rest(&i) == REST_CLOCK);    // under a message: as without a screen saver
    i.idle_s = 60; CHECK(photo_rest(&i) == REST_NONE);
    i.idle_s = 300; i.busy = false; i.stays = true; CHECK(photo_rest(&i) == REST_DIM);
    i.stays = false; i.saver_s = 0; CHECK(photo_rest(&i) == REST_CLOCK);

    int x, y, px = 99, py = 99;
    for (unsigned m = 0; m < 50; m++) {
        photo_drift(m, &x, &y);
        CHECK((x != px || y != py) && abs(x) <= 16 && abs(y) <= 16);
        px = x; py = y;
    }
}

// ---------------------------------------------------------------- the store: a flash that can lose its power
#define SECTORS 24
static uint8_t chip[SECTORS * PF_SECTOR];
static bool cut_from_the_end;   // an erase that is cut leaves the first half, or the second
static int steps_left;   // -1: the power stays on
static bool power(void) {   // once it is cut (0), it stays off
    if (steps_left < 0) return true;
    if (steps_left > 0) steps_left--;
    return steps_left > 0;
}
static bool f_read(void *c, uint32_t at, void *to, size_t k) { (void)c; if (at + k > sizeof(chip)) return false; memcpy(to, chip + at, k); return true; }
static bool f_write(void *c, uint32_t at, const void *from, size_t k) {
    (void)c;
    if (at % 4 || k % 4 || at + k > sizeof(chip)) { CHECK(!"alignment"); return false; }
    bool was_on = steps_left != 0;
    size_t done = power() ? k : was_on ? k / 2 : 0;   // the one it is cut in is half written
    for (size_t i = 0; i < done; i++) chip[at + i] &= ((const uint8_t *)from)[i];   // flash: only from 1 to 0
    return done == k;
}
static bool f_erase(void *c, uint32_t at) {
    (void)c;
    if (at % PF_SECTOR || at >= sizeof(chip)) { CHECK(!"sector"); return false; }
    bool was_on = steps_left != 0, on = power();
    if (was_on) memset(chip + at + (!on && cut_from_the_end ? PF_SECTOR / 2 : 0), 0xFF, on ? PF_SECTOR : PF_SECTOR / 2);
    return on;
}
static const pf_dev_t dev = {.read = f_read, .write = f_write, .erase = f_erase};
static pf_t f;
static uint8_t A[9000], B[20000], C[12345], got[20000];
static bool same(const char *name, const uint8_t *want, size_t size) {
    int i = pf_find(&f, name);
    return i >= 0 && f.file[i].size == size && pf_read(&f, i, got) && !memcmp(got, want, size);
}

static void test_store(void) {
    for (size_t i = 0; i < sizeof(B); i++) { B[i] = i * 7 + (i >> 8); if (i < sizeof(A)) A[i] = i * 13; if (i < sizeof(C)) C[i] = i * 31 + 5; }
    steps_left = -1;
    for (size_t i = 0; i < sizeof(chip); i++) chip[i] = rand();   // whatever was there: free, and not believed
    pf_mount(&f, &dev, SECTORS, 5);
    CHECK(f.n_files == 0 && pf_free_sectors(&f) == SECTORS);
    CHECK(pf_sectors_for(0) == 1 && pf_sectors_for(4016) == 1 && pf_sectors_for(4017) == 2 && pf_sectors_for(4016 + 4064) == 2 && pf_sectors_for(4016 + 4065) == 3);
    CHECK(pf_put(&f, "a.jpg", 1, A, sizeof(A)) && pf_put(&f, "b.jpg", 2, B, sizeof(B)) && same("a.jpg", A, sizeof(A)) && same("b.jpg", B, sizeof(B)));
    CHECK(pf_find(&f, "c.jpg") == -1 && f.file[1].extra == 2);
    pf_mount(&f, &dev, SECTORS, 11);
    CHECK(f.n_files == 2 && same("a.jpg", A, sizeof(A)) && same("b.jpg", B, sizeof(B)) && !strcmp(f.file[0].name, "a.jpg") && f.file[1].extra == 2);
    CHECK(!pf_put(&f, "big.jpg", 0, B, 4016 + 4064 * 20) && f.n_files == 2);   // no room: refused before anything is written
    CHECK(pf_delete(&f, 0) && f.n_files == 1 && pf_free_sectors(&f) == SECTORS - pf_sectors_for(sizeof(B)));
    CHECK(pf_put(&f, "b.jpg", 3, C, sizeof(C)) && f.n_files == 1 && same("b.jpg", C, sizeof(C)));
    for (int i = 0; i < 300; i++) {   // full and empty again, many times: nothing leaks, and all sectors take part
        char name[20];
        snprintf(name, sizeof(name), "n%d.jpg", i);
        while (pf_free_sectors(&f) < pf_sectors_for(sizeof(A))) CHECK(pf_delete(&f, 0));
        CHECK(pf_put(&f, name, i, A, sizeof(A)));
    }
    int in_use = 0;
    for (int i = 0; i < f.n_files; i++) in_use += f.file[i].count;
    CHECK(in_use + pf_free_sectors(&f) == SECTORS);
    chip[0] ^= 1;   // (whatever sector 0 holds now)
    pf_mount(&f, &dev, SECTORS, 0);
    for (int i = 0; i < f.n_files; i++) CHECK(pf_read(&f, i, got));

    // The power is cut after every number of steps, while a photo is added, replaced and deleted.
    static uint8_t before[sizeof(chip)];
    memset(chip, 0xFF, sizeof(chip));
    pf_mount(&f, &dev, SECTORS, 20);
    CHECK(pf_put(&f, "a.jpg", 1, A, sizeof(A)) && pf_put(&f, "b.jpg", 2, B, sizeof(B)));
    memcpy(before, chip, sizeof(chip));
    int outcomes[6] = {0};
    for (int what = 0; what < 6; what++)
        for (int cut = 1;; cut++) {
            memcpy(chip, before, sizeof(chip));
            cut_from_the_end = what >= 3;
            steps_left = -1;
            pf_mount(&f, &dev, SECTORS, 20);
            steps_left = cut;
            bool ok = what % 3 == 0 ? pf_put(&f, "c.jpg", 3, C, sizeof(C)) : what % 3 == 1 ? pf_put(&f, "b.jpg", 3, C, sizeof(C)) : pf_delete(&f, pf_find(&f, "b.jpg"));
            bool finished = steps_left > 0;
            steps_left = -1;
            pf_mount(&f, &dev, SECTORS, 3);   // it starts again
            CHECK(same("a.jpg", A, sizeof(A)));
            bool c = pf_find(&f, "c.jpg") >= 0, b = pf_find(&f, "b.jpg") >= 0;
            if (what % 3 == 0) CHECK(same("b.jpg", B, sizeof(B)) && (!c || same("c.jpg", C, sizeof(C))) && (!ok || c));
            if (what % 3 == 1) CHECK((same("b.jpg", B, sizeof(B)) || same("b.jpg", C, sizeof(C))) && f.n_files == 2);
            if (what % 3 == 2) CHECK((!b || same("b.jpg", B, sizeof(B))) && (!ok || !b));
            CHECK(pf_put(&f, "next.jpg", 9, A, sizeof(A)) && same("next.jpg", A, sizeof(A)) && same("a.jpg", A, sizeof(A)));
            outcomes[what]++;
            if (finished) break;
        }
    CHECK(outcomes[0] > 50 && outcomes[1] > 50 && outcomes[2] >= 1);
}

void test_photos(void) {
    test_names();
    test_jpeg();
    test_deck();
    test_rest();
    test_store();
}
