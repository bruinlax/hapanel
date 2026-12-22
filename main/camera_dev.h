// The camera at the front of the display (OV02C10, one MIPI lane): the sensor, the image processor, the JPEG encoder and
// the scaler. It knows nothing of who may look: agent_look.c opens it, and only while the red sign is drawn (privacy.h).
// Every call from one task, pinned to CPU 0: the camera shares an interrupt with the display, which was made there.
//
// The sensor is a chip of its own with no power switch on this board: closed, it is in standby, sends nothing and keeps
// no picture. Every buffer that held a picture is overwritten before it is freed.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CAMERA_W 1280          // the middle of the sensor's 1288 x 728
#define CAMERA_H 720

bool camera_dev_open(int mains_hz, char *why, size_t size);
bool camera_dev_close(void);                             // false: the sensor did not confirm that it stopped; call again
const uint16_t *camera_dev_frame(int timeout_ms);        // the newest picture (until the next call), or NULL
bool camera_dev_settled(void);                           // the light and the colours have been found
// For the screen: CAMERA_W x CAMERA_H times s16/16, RGB565, into `out` (128-byte aligned, in PSRAM).
bool camera_dev_preview(const uint16_t *frame, uint16_t *out, int s16);                  // mirrored, as in a mirror
bool camera_dev_still(const uint8_t *jpg, size_t len, uint16_t *out, int s16);           // a JPEG made here, as it is
uint8_t *camera_dev_jpeg(const uint16_t *frame, int s16, int quality, size_t *len);      // free with camera_dev_wipe
void camera_dev_wipe(void *p, size_t size);
