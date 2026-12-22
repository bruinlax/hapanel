// The time, the clock screen and the screen's brightness over the day.
//
// The time comes from Home Assistant when it is connected (a render_template subscription that it re-renders every
// minute): its local time. Without it, from an internet time server, or from a computer that connects to the panel, in
// the time zone chosen in Settings (the first phone or computer that opens the setup page sets it).
//
// After a while with no touch the clock replaces whatever is on screen, dimmed (brighter by day, darker at night);
// a tap on it goes back to the dashboard. Optionally the screen turns off later; a touch turns it on again. A screen
// saver (photos, or this clock; Settings > Photos, docs/PHOTOS.md) can take the clock's place, with a time of its own.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include "lvgl.h"

void clock_start(void);                       // after ui_start, with the display lock held
bool clock_local(struct tm *out);             // false until something has told the time
void clock_date(char *out, size_t size);      // "Monday 21 December"; "" until the time is known
const lv_font_t *clock_big_font(void);
const lv_font_t *clock_date_font(void);
void clock_hint(int64_t epoch);               // the time from a connected computer: used when there is none yet
const char *clock_zone(void);                 // the stored zone's name (timezone.h), "" when none was chosen
bool clock_set_zone(const char *iana);        // false: not in the list
bool clock_text(char *out, size_t size);      // "9:41" (12-hour, no leading zero); false until the time is known
void clock_show(void);                        // show the clock now (the clock tile in the status bar)
bool clock_showing(void);
bool clock_saver(void);                       // the clock is shown as the screen saver
void clock_leave(void);                       // from the clock or the screen saver to what was there before
void clock_leave_on_touch(lv_event_t *e);     // the same for a touch, which is used up by it
lv_obj_t *clock_behind(lv_obj_t *active);     // `active`, or what is behind it when it is the clock or the screen saver; NULL: the app's own screen
void clock_test_off(int seconds);
void clock_test_saver(int seconds);           // tests: a shorter time before the screen saver; 0: the setting

// Settings, stored: seconds without a touch before the clock shows (0: never) and before the screen turns off.
int clock_after(void);
void clock_set_after(int seconds);
int screen_off_after(void);
void screen_set_off_after(int seconds);

// The screen, for Home Assistant's controls and the console: on/off, brightness 1..100, wake (on and back from the
// clock). Any thread.
void screen_set_on(bool on);
void screen_set_brightness(int percent);
int screen_brightness(void);
void screen_slide_brightness(int percent);   // while a slider moves (brightness.c): on the screen at once, not stored. Display lock held
void screen_save_brightness(void);           // the slider was let go
int screen_level(void);   // the backlight now, 0-100 (-1 before the first tick)
bool screen_on(void);
void screen_wake(void);
