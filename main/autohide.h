// Buttons over a full-screen picture (the slideshow, a camera's live video): not there until a tap, and gone again
// AUTOHIDE_MS after the last touch. They stay while a finger is down and while the brightness slider is open.
#pragma once
#include <stdbool.h>
#include "lvgl.h"

#define AUTOHIDE_MS 1500
void autohide_add(lv_obj_t *bar);              // hides it, and looks after it until it is deleted. One call for each bar
void autohide_show(lv_obj_t *bar, bool on);    // now
bool autohide_shown(lv_obj_t *bar);
