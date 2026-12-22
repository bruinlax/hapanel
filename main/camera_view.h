// Live video of one camera: a sheet over the dashboard, or the whole screen. And the panel's JPEG decoder, which the
// dashboard's still pictures use too.
//
// The video is MJPEG, which the ESP32-P4 decodes and scales in hardware (it has no H.264 decoder). For camera.NAME the
// panel uses the first of these that gives pictures:
//   1. what the owner's list says for it (camera_src.h; Live video on the setup page), or else camera.NAME_panel, if
//      Home Assistant has that entity: a copy made for this screen (docs/CAMERA.md)
//   2. camera.NAME_panel_small, if there is one: also taken when the link is too slow for 1. Without it the stream stays:
//      pictures are passed over, and it is opened again now and then for the newest; under one a second, 4 takes over
//   3. the camera's own stream from Home Assistant. For many cameras that is a still picture twice a second
//   4. still pictures, one after the other, each asked for when the last has arrived: never an old one
// The pictures are read and decoded on the dashboard's task (dash.c), so its own still pictures wait meanwhile and there
// is never more than one stream.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lvgl.h"

// The screen: with the display lock held.
void camera_view_open(lv_obj_t *screen, const char *entity, const char *name, const uint16_t *still, int w, int h);
void camera_view_close(void);
bool camera_view_keeps_on(void);   // a live view is watched: no dimming, clock or screen off (clock.c)

// The dashboard's task.
void camera_view_run(void);        // plays until the view closes or is covered; returns at once when none is open
bool camera_view_wanted(void);
// One still picture from Home Assistant, scaled there to about w x h: the JPEG (free it) or NULL. Opening a live view
// cuts it short, unless it is the live view's own.
uint8_t *camera_still(const char *entity, int w, int h, size_t *len, int *status, bool own);
uint16_t *camera_decode_cover(uint8_t *jpg, size_t len, int w, int h);   // RGB565, w x h, cropped to fill it

// Settings, stored. Minutes without a touch that a live view keeps the screen on (0: it does not).
int camera_keep_on(void);
void camera_set_keep_on(int minutes);
void camera_map(char *out, size_t size);
bool camera_set_map(const char *map);      // false: a line is not understood
void camera_view_command(const char *args, bool usb, char *out, size_t size);   // console: LIVE ...
void camera_view_status(char *out, size_t size);    // JSON for STATUS: the speeds, source and lowest usable internal RAM
