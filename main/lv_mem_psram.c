// LVGL's memory in PSRAM (CONFIG_LV_USE_CUSTOM_MALLOC): a dashboard makes thousands of small objects, which with the
// C library's malloc would all land in internal RAM (the IDF keeps allocations under 16 KB there), which Wi-Fi,
// TLS and audio need. PSRAM is plenty fast for widgets; LVGL's draw buffers are allocated by esp_lvgl_port itself.
#include "lvgl.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include <string.h>

#if LV_USE_STDLIB_MALLOC == LV_STDLIB_CUSTOM
#define PSRAM (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define INTERNAL (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
// LVGL's share of internal RAM: small blocks (widgets, styles) up to this much, everything else in PSRAM. Small
// widgets in internal RAM keep drawing fast (an all-PSRAM LVGL slowed the emulated board enough to miss Wi-Fi
// handshakes); the cap keeps the rest of internal RAM for Wi-Fi, TLS and audio.
#define INTERNAL_CAP (24 * 1024)
#define SMALL 1024

static size_t internal_used;   // only the LVGL task allocates

// Counted by where each block actually is (a PSRAM request can fall back to internal RAM), the same test give() uses.
static void *take(size_t size) {
    void *p = NULL;
    if (size <= SMALL && internal_used + size <= INTERNAL_CAP) p = heap_caps_malloc(size, INTERNAL);
    if (!p) p = heap_caps_malloc_prefer(size, 2, PSRAM, INTERNAL);
    if (p && esp_ptr_internal(p)) internal_used += heap_caps_get_allocated_size(p);
    return p;
}

static void give(void *p) {
    if (!p) return;
    if (esp_ptr_internal(p)) {
        size_t n = heap_caps_get_allocated_size(p);
        internal_used = n > internal_used ? 0 : internal_used - n;
    }
    heap_caps_free(p);
}

size_t lv_mem_internal_used(void) { return internal_used; }

void lv_mem_init(void) {}
void lv_mem_deinit(void) {}
lv_mem_pool_t lv_mem_add_pool(void *mem, size_t bytes) { LV_UNUSED(mem); LV_UNUSED(bytes); return NULL; }
void lv_mem_remove_pool(lv_mem_pool_t pool) { LV_UNUSED(pool); }
void *lv_malloc_core(size_t size) { return take(size); }
void *lv_realloc_core(void *p, size_t new_size) {
    if (!p) return take(new_size);
    size_t old = heap_caps_get_allocated_size(p);
    if (new_size <= old && !(esp_ptr_internal(p) && new_size > SMALL)) return p;   // it fits where it is
    void *n = take(new_size);
    if (!n) return NULL;
    memcpy(n, p, old < new_size ? old : new_size);
    give(p);
    return n;
}
void lv_free_core(void *p) { give(p); }
void lv_mem_monitor_core(lv_mem_monitor_t *mon_p) { LV_UNUSED(mon_p); }
lv_result_t lv_mem_test_core(void) { return LV_RESULT_OK; }
#endif
