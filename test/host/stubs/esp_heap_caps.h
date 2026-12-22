// Two pretend heaps for main/lv_mem_psram.c on the host (test_lvmem.c): either can be told to fail.
#pragma once
#include <stddef.h>
#include <stdint.h>
#define MALLOC_CAP_SPIRAM 1u
#define MALLOC_CAP_INTERNAL 2u
#define MALLOC_CAP_8BIT 4u
void *heap_caps_malloc(size_t size, uint32_t caps);
void *heap_caps_malloc_prefer(size_t size, size_t num, ...);
void heap_caps_free(void *p);
size_t heap_caps_get_allocated_size(void *p);
