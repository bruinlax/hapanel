// The brightness control: a small panel with a slider, over whatever is on the screen. There is one brightness for the whole display
// (screen_brightness() in clock.h, the same that Home Assistant and an assistant set), so there is one control: the status bar, a
// full-screen app's own buttons and Settings all call brightness_open(). A touch outside closes it, and so does time.
#pragma once
#include <stdbool.h>
#include "lvgl.h"

#define BRIGHTNESS_MIN 10          // the slider's lowest: dark, but it can still be found. Home Assistant and assistants can set less
void brightness_open(void);        // with the display lock held (an event callback has it)
void brightness_opener(lv_event_t *e);   // the same as an event callback, for a button
bool brightness_showing(void);     // while it is there the screen has the true brightness, not the dimmed one (clock.c)
