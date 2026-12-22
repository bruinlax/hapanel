// Compiled into the esp_hosted component (top-level CMakeLists.txt), around one of its functions (linker --wrap). In
// streaming mode esp_hosted reads everything the C6 has waiting in one SDIO transfer, up to 30 KB. In the emulator
// (esp-emu 1.3.0, ESP-IDF 6.1) such a read of 21267 bytes came back without an error but with zeros from byte 16566 on, and
// the link did not recover; in pieces of 8 KB, up to 28 KB arrived whole. ESP-IDF's SD driver has DMA descriptors for 16 KB
// and refills them during a longer transfer; whether the fault is there or in the emulator is not known, nor whether a real
// board has it. Reading in pieces, each at its own address, is what the SDIO slave protocol allows anyway.
#include <stdbool.h>
#include <stdint.h>

#define PIECE 8192   // whole 512-byte blocks

int __real_hosted_sdio_read_block(void *ctx, uint32_t reg, uint8_t *data, uint16_t size, bool lock);

int __wrap_hosted_sdio_read_block(void *ctx, uint32_t reg, uint8_t *data, uint16_t size, bool lock) {
    int err = 0;
    for (uint32_t at = 0; at < size && !err; at += PIECE)
        err = __real_hosted_sdio_read_block(ctx, reg + at, data + at, size - at > PIECE ? PIECE : size - at, lock);
    return err;
}
