// The preview's faces are not packed.
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef struct { int none; } tinfl_decompressor;
#define tinfl_init(d) ((void)(d))
#define TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF 4
#define TINFL_STATUS_DONE 0
static inline int tinfl_decompress(tinfl_decompressor *d, const uint8_t *in, size_t *n, uint8_t *start, uint8_t *next, size_t *out, uint32_t flags) {
    (void)d; (void)in; (void)n; (void)start; (void)next; (void)out; (void)flags;
    return -1;
}
