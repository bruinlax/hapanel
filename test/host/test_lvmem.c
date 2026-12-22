// main/lv_mem_psram.c: LVGL's count of its internal RAM must match where its blocks really are, also when a PSRAM
// request falls back to internal RAM (review F11).
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include "lvgl.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"

extern int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

#define MAX_BLOCKS 64
static struct { void *p; size_t size; bool internal; } blocks[MAX_BLOCKS];
static bool psram_full;

static void *fake(size_t size, bool internal) {
    if (!internal && psram_full) return NULL;
    for (int i = 0; i < MAX_BLOCKS; i++)
        if (!blocks[i].p) {
            blocks[i].p = malloc(size); blocks[i].size = size; blocks[i].internal = internal;
            return blocks[i].p;
        }
    return NULL;
}
static int find(const void *p) { for (int i = 0; i < MAX_BLOCKS; i++) if (blocks[i].p == p) return i; return -1; }

void *heap_caps_malloc(size_t size, uint32_t caps) { return fake(size, (caps & MALLOC_CAP_INTERNAL) != 0); }
void *heap_caps_malloc_prefer(size_t size, size_t num, ...) {
    va_list a; va_start(a, num);
    void *p = NULL;
    for (size_t i = 0; i < num && !p; i++) p = fake(size, (va_arg(a, uint32_t) & MALLOC_CAP_INTERNAL) != 0);
    va_end(a);
    return p;
}
void heap_caps_free(void *p) { int i = find(p); if (i >= 0) { free(p); blocks[i].p = NULL; } }
size_t heap_caps_get_allocated_size(void *p) { int i = find(p); return i >= 0 ? blocks[i].size : 0; }
bool esp_ptr_internal(const void *p) { int i = find(p); return i >= 0 && blocks[i].internal; }

void test_lvmem(void) {
    void *small = lv_malloc_core(100);                    // a widget: internal RAM, counted
    CHECK(small && esp_ptr_internal(small) && lv_mem_internal_used() == 100);
    psram_full = true;
    void *big = lv_malloc_core(5000);                     // PSRAM full: falls back to internal RAM
    CHECK(big && esp_ptr_internal(big) && lv_mem_internal_used() == 5100);
    lv_free_core(big);
    CHECK(lv_mem_internal_used() == 100);                 // was 0: the fallback had been freed but never counted
    psram_full = false;
    void *grown = lv_realloc_core(small, 3000);           // grows past "small": moves to PSRAM
    CHECK(grown && !esp_ptr_internal(grown) && lv_mem_internal_used() == 0);
    lv_free_core(grown);
    CHECK(lv_mem_internal_used() == 0);
}
