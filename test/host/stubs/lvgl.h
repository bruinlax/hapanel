// Just enough of LVGL for main/lv_mem_psram.c on the host (test_lvmem.c).
#pragma once
#include <stddef.h>
#define LV_STDLIB_CUSTOM 255
#define LV_USE_STDLIB_MALLOC LV_STDLIB_CUSTOM
#define LV_UNUSED(x) (void)(x)
#define LV_RESULT_OK 1
typedef void *lv_mem_pool_t;
typedef int lv_result_t;
typedef struct { int unused; } lv_mem_monitor_t;
void *lv_malloc_core(size_t size);
void *lv_realloc_core(void *p, size_t new_size);
void lv_free_core(void *p);
size_t lv_mem_internal_used(void);
