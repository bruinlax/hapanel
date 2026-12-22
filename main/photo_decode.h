// A photo's JPEG to pixels, with the chip's JPEG decoder. For photos no larger than the screen (photo_rules.h).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct { uint16_t *px; size_t cap; int w, h, stride; } photo_pic_t;   // RGB565; stride: pixels from one line to the next
uint8_t *photo_jpeg_alloc(size_t len);                       // in PSRAM, as the decoder wants it; free() it
bool photo_decode(uint8_t *jpg, size_t len, photo_pic_t *pic);   // changes the size in jpg's header; any task. pic->px is kept and used again
void photo_pic_free(photo_pic_t *pic);
