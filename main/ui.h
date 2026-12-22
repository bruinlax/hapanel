// The status screen (1024 x 600, landscape). It redraws itself from the status snapshot (status.h) every 250 ms.
#pragma once
#include <stdbool.h>

void ui_start(void);
bool ui_ready(void);   // the screen has been drawn at least once
#include "lvgl.h"

// The apps. Home lists them; Home Assistant is its dashboard once there is one, and until then the status screen (ui.c).
// Settings is not a place to come back to: it closes to the app it was opened from.
typedef enum { APP_HOME, APP_DASHBOARD, APP_HA, APP_SETTINGS, APP_PHOTOS } ui_app_t;
void ui_open(ui_app_t app);           // LVGL thread
void ui_focus(ui_app_t app);          // from outside (an assistant): to the front, and the screen wakes; LVGL thread
ui_app_t ui_app(void);                // the app in front, or behind the settings or the clock
bool ui_open_named(const char *name); // "home", "dashboard", "ha", "photos", "photos list", "settings[ panel|dashboard|ha|photos|about]"
lv_obj_t *ui_main_screen(void);       // that app's screen: where the clock, a message and Settings go back to
lv_obj_t *ui_status_screen(void);
int ui_start_app(void);               // the app shown after a restart (0 to 2), stored
void ui_set_start_app(int app);
// A touch at (x, y) for about 150 ms, as if from the touch screen (console TAP: tests and remote help).
// `usb`: from the USB console (physical access), not the network.
void ui_tap(int x, int y, bool usb);
void ui_swipe(int x, int y, int to_x, int to_y);   // the same for a finger that moves (console SWIPE: tests, USB only)
bool ui_touch_is_remote(void);   // in an event: it comes from a network TAP, not from a finger (or USB)
