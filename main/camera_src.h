// Where a camera's live video comes from (camera_view.c): the owner's list, and the lines between the pictures of an
// MJPEG stream. Pure: host-tested.
//
// The list has one entry a line, "camera.drive=SOURCE": another camera entity of Home Assistant, or the http(s) address
// of an MJPEG stream (a go2rtc server's /api/stream.mjpeg?src=NAME). "*" stands for every other camera, and {camera} in
// the source for the part of the entity's name after "camera.".
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CAMERA_MAP_MAX 512
bool camera_src_valid(const char *map);   // every line can be used ("" can)
bool camera_src_find(const char *map, const char *entity, char *out, size_t size);
long camera_part_length(const char *line);   // a part's "Content-Length: N" line: N; any other line: -1

// Not on the video any more: how many seconds to show still pictures before it is tried again. tries: how often it was tried in
// vain; lost_s: since a stream that played ended (-1: none did). Home Assistant takes up to about 90 s to start again.
int camera_retry_s(int tries, int lost_s);

// Reads the size of a baseline JPEG and, in its header, rounds it up to whole blocks. The picture's data always holds
// whole blocks, so nothing else changes; the hardware decoder refuses other sizes (375x257). *w, *h: the size to show;
// *sw, *sh: the size it decodes to. False for what the decoder cannot do: progressive, 4:4:0, 4:1:1, CMYK, over 4096.
typedef struct { int w, h, sw, sh; bool gray; } camera_jpeg_t;
bool camera_jpeg_fit(uint8_t *jpg, size_t len, camera_jpeg_t *out);
