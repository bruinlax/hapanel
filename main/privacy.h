// What may be capturing sound or pictures, and the sign on the screen that says so. This is
// the one place capture is allowed: the microphone is read only while the sign for that is drawn, and sound is kept or
// sent only while the red sign is drawn and the screen is lit. The camera goes through here as well.
//
//   off        the microphone is not read at all; the status bar shows it crossed out while the wake word is off
//   listening  read for the wake word only: the sound stays on the chip, frame by frame, and nothing is kept
//   recording  the sound is kept or sent (a voice turn, an assistant's recording after Allow)
//
// The sign is the microphone in the status bar, which every screen has, the clock and the assistants' prompts included:
// crossed out (off), an ear (listening for the wake word), red (recording). A screen without a bar would get it in the
// top-right corner, on LVGL's top layer.
// With the screen off, the panel can still listen for the wake word (nothing is kept); recording turns the screen on first.
//
// The camera has a red CAMERA ON sign on LVGL's top layer, over every screen: the camera starts only once it is drawn on a
// lit screen, a picture is used only while it is there, and it goes only after the sensor has stopped (agent_look.c).
#pragma once
#include <stdbool.h>

typedef enum { CAPTURE_OFF, CAPTURE_LISTENING, CAPTURE_RECORDING } capture_t;

void privacy_start(void);              // after the screens, with the display lock held
void privacy_want(capture_t c);        // the microphone task: what it needs now
bool privacy_shown(capture_t c);       // the sign for `c` (or a stronger one) is drawn, and for recording the screen is lit
capture_t privacy_state(void);         // what the sign shows now
bool privacy_wants_recording(void);
// Mute: the microphone is not read at all, the codec's input is muted too, and every request to listen or record is
// refused ("muted"). Stored: it stays muted after a restart. Only on the panel, the USB console and the full console
// (Settings > Panel, MUTE ON|OFF); never an assistant's key.
void privacy_init(void);               // before the microphone starts (reads the stored setting)
bool privacy_muted(void);
void privacy_set_muted(bool on);    // recording is asked for (the screen lights for it: clock.c)
const char *privacy_name(capture_t c);
void privacy_camera_want(bool on);     // the camera's task
bool privacy_camera_shown(void);       // the sign is drawn and the screen is lit: the camera may run
bool privacy_camera_on(void);          // for STATUS
