#include "photo_store.h"
#include "photo_decode.h"
#include "photo_flash.h"
#include "store.h"
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/unistd.h>
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_partition.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define ORDER "order"                         // built in: a file of this name; on the card: order.txt. One name a line
#define CARD_ORDER PHOTO_CARD_DIR "/order.txt"
#define CARD_NEW PHOTO_CARD_DIR "/upload.tmp"
#define ORDER_BYTES ((PHOTO_NAME_MAX + 1) * PHOTO_MAX + 1)
#define CARD_SPARE (1024 * 1024)              // left free on a card
#define PIECE 8192                            // a card shares its controller with Wi-Fi: short turns

static SemaphoreHandle_t files;               // one file job at a time
static SemaphoreHandle_t look;                // the list, for a moment
static photo_t *list, *next;                  // `next` is being made (files lock)
static volatile int count;
static volatile unsigned generation;
static pf_t *flash;
static const uint8_t *mapped;                 // the partition, readable like memory: also for tasks with their stack in PSRAM
static card_t card = CARD_OFF;
static int skipped;
static photo_space_t space[2];                // of each store, as of the last change (look)

static void lock(void) { xSemaphoreTakeRecursive(files, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGiveRecursive(files); }

// ---------------------------------------------------------------- the partition
static bool part_read(void *ctx, uint32_t at, void *to, size_t n) { (void)ctx; memcpy(to, mapped + at, n); return true; }
static bool part_write(void *ctx, uint32_t at, const void *from, size_t n) { return esp_partition_write(ctx, at, from, n) == ESP_OK; }
static bool part_erase(void *ctx, uint32_t at) { return esp_partition_erase_range(ctx, at, PF_SECTOR) == ESP_OK; }

// ---------------------------------------------------------------- the list
int photo_count(void) { return count; }
unsigned photo_generation(void) { return generation; }
card_t photo_card_state(void) { return card; }
int photo_card_skipped(void) { return skipped; }

bool photo_at(int i, photo_t *out) {
    xSemaphoreTake(look, portMAX_DELAY);
    bool ok = i >= 0 && i < count;
    if (ok) *out = list[i];
    xSemaphoreGive(look);
    return ok;
}

int photo_find(const char *name, photo_where_t where) {
    int found = -1;
    xSemaphoreTake(look, portMAX_DELAY);
    for (int i = 0; i < count && found < 0; i++)
        if (!strcasecmp(list[i].name, name) && (where == PHOTO_ANYWHERE || list[i].where == where)) found = i;   // a card's names are the same in either case
    xSemaphoreGive(look);
    return found;
}

void photo_mark(const photo_t *p, bool bad, int w, int h) {
    xSemaphoreTake(look, portMAX_DELAY);
    for (int i = 0; i < count; i++)
        if (list[i].where == p->where && !strcmp(list[i].name, p->name)) { list[i].bad = bad; list[i].w = w; list[i].h = h; }
    xSemaphoreGive(look);
}

static int by_name(const void *a, const void *b) { return strcasecmp(((const photo_t *)a)->name, ((const photo_t *)b)->name); }

// Puts next[from..n) in the order the text says; what it does not name stays as it is, after the rest.
static void arrange(int from, int n, const char *text) {
    while (text && *text) {
        size_t len = strcspn(text, "\n");
        for (int i = from; i < n; i++)
            if (strlen(next[i].name) == len && !strncmp(next[i].name, text, len)) {
                photo_t p = next[i];
                memmove(next + from + 1, next + from, (i - from) * sizeof(photo_t));
                next[from++] = p;
                break;
            }
        text += len + (text[len] == '\n');
    }
}

static char *read_order(photo_where_t where) {   // malloced; NULL: none
    char *t = NULL;
    if (where == PHOTO_BUILTIN) {
        int i = pf_find(flash, ORDER);
        if (i >= 0 && (t = heap_caps_calloc(1, flash->file[i].size + 1, MALLOC_CAP_SPIRAM)) && !pf_read(flash, i, (uint8_t *)t)) { free(t); t = NULL; }
        return t;
    }
    int fd = open(CARD_ORDER, O_RDONLY);
    if (fd < 0) return NULL;
    if ((t = heap_caps_calloc(1, ORDER_BYTES, MALLOC_CAP_SPIRAM))) {
        int n = read(fd, t, ORDER_BYTES - 1);
        if (n < 0) { free(t); t = NULL; }
    }
    close(fd);
    return t;
}

static void rebuild(void) {   // with the files lock
    int n = 0;
    for (int i = 0; i < flash->n_files && n < PHOTO_MAX; i++) {
        const pf_file_t *f = &flash->file[i];
        if (!photo_name_ok(f->name)) continue;
        next[n] = (photo_t){.where = PHOTO_BUILTIN, .w = f->extra >> 16, .h = f->extra & 0xFFFF, .bytes = f->size};
        strcpy(next[n++].name, f->name);
    }
    char *order = read_order(PHOTO_BUILTIN);
    arrange(0, n, order);
    free(order);
    int first = n;
    skipped = 0;
    int spare = pf_find(flash, ORDER) >= 0 ? 1 : 2, room = pf_free_sectors(flash) - spare;   // for the order file, and to replace it
    photo_space_t s[2] = {{.total = (uint64_t)flash->sectors * PF_SECTOR, .free_bytes = room > 0 ? (uint64_t)room * (PF_SECTOR - 32) - 48 : 0, .photos = n}};
    DIR *d = card == CARD_READY ? opendir(PHOTO_CARD_DIR) : NULL;
    if (d) {
        struct dirent *e;
        char path[sizeof(PHOTO_CARD_DIR) + 1 + PHOTO_NAME_MAX + 1];
        while ((e = readdir(d))) {
            struct stat st;
            if (e->d_type != DT_REG || !strcmp(e->d_name, "upload.tmp") || !strcasecmp(e->d_name, "order.txt")) continue;
            if (!photo_name_ok(e->d_name) || n == PHOTO_MAX) { skipped++; continue; }
            snprintf(path, sizeof(path), PHOTO_CARD_DIR "/%s", e->d_name);
            if (stat(path, &st)) continue;
            next[n] = (photo_t){.where = PHOTO_CARD, .bytes = st.st_size, .bad = st.st_size > PHOTO_BYTES_MAX};
            strcpy(next[n++].name, e->d_name);
        }
        closedir(d);
        qsort(next + first, n - first, sizeof(photo_t), by_name);
        order = read_order(PHOTO_CARD);
        arrange(first, n, order);
        free(order);
        photo_card_space(&s[PHOTO_CARD].total, &s[PHOTO_CARD].free_bytes);
        s[PHOTO_CARD].photos = n - first;
    }
    xSemaphoreTake(look, portMAX_DELAY);
    for (int i = first; i < n; i++)   // what is known of the card's photos stays known
        for (int j = 0; j < count; j++)
            if (list[j].where == PHOTO_CARD && list[j].bytes == next[i].bytes && !strcmp(list[j].name, next[i].name)) { next[i] = list[j]; break; }
    photo_t *was = list;
    list = next; next = was;
    count = n;
    memcpy(space, s, sizeof(space));
    generation++;
    xSemaphoreGive(look);
}

void photo_space(photo_where_t where, photo_space_t *out) {
    xSemaphoreTake(look, portMAX_DELAY);
    *out = space[where == PHOTO_CARD];
    xSemaphoreGive(look);
}

// ---------------------------------------------------------------- the card
static void card_gone(void) {   // with the files lock
    photo_card_close();
    card = CARD_NONE;
    printf("CARD taken out\n");
    rebuild();
}

bool photo_card_used(void) { return PHOTO_CARD_BUILT && store_get_int("photo_card", 0) != 0; }

card_t photo_card_look(void) {
    if (!flash) return card;
    lock();
    if (!photo_card_used()) {
        if (card != CARD_OFF) { photo_card_close(); card = CARD_OFF; rebuild(); }
    } else if (card != CARD_READY || !photo_card_there()) {
        card = photo_card_open();
        if (card == CARD_READY) unlink(CARD_NEW);   // an upload that was cut short
        rebuild();
    }
    unlock();
    return card;
}

void photo_card_use(bool on) { store_set_int("photo_card", on); photo_card_look(); }

card_t photo_card_erase(void) {
    if (!flash || !photo_card_used()) return card;
    lock();
    card = photo_card_format();
    rebuild();
    unlock();
    return card;
}

// ---------------------------------------------------------------- reading
static uint8_t *read_card(const photo_t *p, size_t *len) {
    char path[sizeof(PHOTO_CARD_DIR) + 1 + PHOTO_NAME_MAX + 1];
    snprintf(path, sizeof(path), PHOTO_CARD_DIR "/%s", p->name);
    int fd = photo_card_there() ? open(path, O_RDONLY) : -1;
    if (fd < 0) return NULL;
    uint8_t *jpg = photo_jpeg_alloc(p->bytes);
    size_t got = 0;
    while (jpg && got < p->bytes) {
        int n = read(fd, jpg + got, p->bytes - got > PIECE ? PIECE : p->bytes - got);
        if (n <= 0) break;
        got += n;
    }
    close(fd);
    if (jpg && got < p->bytes) { free(jpg); jpg = NULL; }
    *len = got;
    return jpg;
}

uint8_t *photo_read(const photo_t *p, size_t *len) {
    uint8_t *jpg = NULL;
    if (!flash || !p->bytes || p->bytes > PHOTO_BYTES_MAX) return NULL;
    lock();
    if (p->where == PHOTO_CARD) {
        if (card == CARD_READY) {
            jpg = read_card(p, len);
            if (!jpg && !photo_card_there()) card_gone();
        }
    } else {
        int i = pf_find(flash, p->name);
        if (i >= 0 && (jpg = photo_jpeg_alloc(flash->file[i].size))) {
            *len = flash->file[i].size;
            if (!pf_read(flash, i, jpg)) { free(jpg); jpg = NULL; }
        }
    }
    unlock();
    return jpg;
}

// ---------------------------------------------------------------- changing
static bool write_card(const char *path, const void *data, size_t len) {
    int fd = open(CARD_NEW, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return false;
    size_t done = 0;
    while (done < len) {
        int n = write(fd, (const uint8_t *)data + done, len - done > PIECE ? PIECE : len - done);
        if (n <= 0) break;
        done += n;
    }
    bool ok = done == len && fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    if (ok) { unlink(path); ok = rename(CARD_NEW, path) == 0; }   // (a photo never has the name of one that is there)
    if (!ok) unlink(CARD_NEW);
    return ok;
}

const char *photo_add(const char *name, const uint8_t *in, size_t len, photo_where_t where, photo_t *made) {
    if (!photo_name_ok(name)) return "bad-name";
    if (len > PHOTO_BYTES_MAX) return "too-large";
    if (!flash) return "no-storage";
    uint8_t *jpg = photo_jpeg_alloc(len + 1), *copy = photo_jpeg_alloc(len + 1);
    photo_pic_t pic = {0};
    int w = 0, h = 0;
    const char *why = jpg && copy ? NULL : "memory";
    if (!why) { memcpy(jpg, in, len); why = photo_check(jpg, &len, &w, &h); }
    if (!why) {
        memcpy(copy, jpg, len);   // decoding changes its header
        if (!photo_decode(copy, len, &pic)) why = pic.px ? "damaged" : "memory";
    }
    photo_pic_free(&pic);
    free(copy);
    if (!why) {
        lock();
        if (where == PHOTO_ANYWHERE) where = card == CARD_READY ? PHOTO_CARD : PHOTO_BUILTIN;
        if (where == PHOTO_CARD && card == CARD_READY && !photo_card_there()) card_gone();
        photo_space_t s;
        photo_space(where, &s);
        if (where == PHOTO_CARD && card != CARD_READY) why = "no-card";
        else if (photo_find(name, where) >= 0) why = "exists";
        else if (count >= PHOTO_MAX || len + (where == PHOTO_CARD ? CARD_SPARE : 0) > s.free_bytes) why = "full";
        else if (where == PHOTO_BUILTIN) { if (!pf_put(flash, name, (uint32_t)w << 16 | h, jpg, len)) why = "storage-failed"; }
        else {
            char path[sizeof(PHOTO_CARD_DIR) + 1 + PHOTO_NAME_MAX + 1];
            snprintf(path, sizeof(path), PHOTO_CARD_DIR "/%s", name);
            if (!write_card(path, jpg, len)) { why = "storage-failed"; if (!photo_card_there()) card_gone(); }
        }
        if (!why) {
            rebuild();
            photo_t p = {.where = where, .w = w, .h = h, .bytes = len};
            strcpy(p.name, name);
            if (where == PHOTO_CARD) photo_mark(&p, false, w, h);
            if (made) *made = p;
        }
        unlock();
    }
    free(jpg);
    printf("PHOTOS %s\n", why ? why : "added one");   // never its name
    return why;
}

// Flash is written by a task whose stack is not in PSRAM (store.c).
typedef struct { const char *name; photo_where_t where; int to; const char *why; } change_t;

static void delete_job(void *arg) {
    change_t *c = arg;
    int i = pf_find(flash, c->name);
    if (i < 0 || !pf_delete(flash, i)) c->why = "storage-failed";
}

const char *photo_delete(const char *name, photo_where_t where) {
    photo_t p;
    if (!flash) return "no-storage";
    lock();
    change_t c = {0};
    if (!photo_at(photo_find(name, where), &p)) c.why = "no-photo";
    else if (p.where == PHOTO_CARD) {
        char path[sizeof(PHOTO_CARD_DIR) + 1 + PHOTO_NAME_MAX + 1];
        snprintf(path, sizeof(path), PHOTO_CARD_DIR "/%s", p.name);
        if (!photo_card_there()) { card_gone(); c.why = "no-card"; }
        else if (unlink(path)) c.why = "storage-failed";
    } else {
        c.name = p.name;
        if (!store_run(delete_job, &c)) c.why = "memory";
    }
    if (!c.why) { rebuild(); printf("PHOTOS deleted one\n"); }
    unlock();
    return c.why;
}

static void order_job(void *arg) {
    change_t *c = arg;
    if (!pf_put(flash, ORDER, 0, (const uint8_t *)c->name, strlen(c->name))) c->why = "storage-failed";
}

const char *photo_move(const char *name, photo_where_t where, int to) {
    photo_t p;
    if (!flash) return "no-storage";
    char *text = heap_caps_calloc(1, ORDER_BYTES, MALLOC_CAP_SPIRAM);
    if (!text) return "memory";
    lock();
    change_t c = {.name = text};
    if (!photo_at(photo_find(name, where), &p)) c.why = "no-photo";
    else {
        size_t n = 0;
        int place = 0, last = 0;
        photo_t q;
        for (int i = 0; photo_at(i, &q); i++) last += q.where == p.where;
        if (to < 0) to = 0;
        if (to > last - 1) to = last - 1;
        for (int i = 0; photo_at(i, &q); i++) {
            if (q.where != p.where || !strcmp(q.name, p.name)) continue;
            if (place++ == to) n += snprintf(text + n, ORDER_BYTES - n, "%s\n", p.name);
            n += snprintf(text + n, ORDER_BYTES - n, "%s\n", q.name);
        }
        if (place <= to) snprintf(text + n, ORDER_BYTES - n, "%s\n", p.name);
        if (p.where == PHOTO_BUILTIN) { if (!store_run(order_job, &c)) c.why = "memory"; }
        else if (!write_card(CARD_ORDER, text, strlen(text))) { c.why = "storage-failed"; if (!photo_card_there()) card_gone(); }
        if (!c.why) rebuild();
    }
    unlock();
    free(text);
    return c.why;
}

void photo_store_start(void) {
    files = xSemaphoreCreateRecursiveMutex();
    look = xSemaphoreCreateMutex();
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, "storage");
    esp_partition_mmap_handle_t map;
    list = heap_caps_calloc(PHOTO_MAX, sizeof(photo_t), MALLOC_CAP_SPIRAM);
    next = heap_caps_calloc(PHOTO_MAX, sizeof(photo_t), MALLOC_CAP_SPIRAM);
    pf_t *f = heap_caps_calloc(1, sizeof(pf_t), MALLOC_CAP_SPIRAM);
    if (!part || !list || !next || !f || esp_partition_mmap(part, 0, part->size, ESP_PARTITION_MMAP_DATA, (const void **)&mapped, &map) != ESP_OK) {
        printf("PHOTOS no storage\n");
        return;
    }
    const pf_dev_t dev = {.ctx = (void *)part, .read = part_read, .write = part_write, .erase = part_erase};
    pf_mount(f, &dev, part->size / PF_SECTOR, esp_random());
    flash = f;
    rebuild();
    printf("PHOTOS %d built in, %d of %d sectors free\n", count, pf_free_sectors(flash), flash->sectors);
}
