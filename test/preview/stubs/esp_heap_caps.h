#pragma once
#include <stdlib.h>
#define MALLOC_CAP_SPIRAM 1
#define heap_caps_malloc(n, c) malloc(n)
#define heap_caps_calloc(n, s, c) calloc(n, s)
#define heap_caps_free free
