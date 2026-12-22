// The photo full screen, one after another: the slideshow of the Photos app, and the screen saver (which clock.c starts
// and ends). Also the task that reads and decodes photos, so that the screen never waits for a file.
#pragma once
#include <stdbool.h>
#include "lvgl.h"
#include "photo_rules.h"
#include "photo_store.h"

typedef enum { PC_BOTTOM_LEFT, PC_BOTTOM_RIGHT, PC_TOP_LEFT, PC_TOP_RIGHT, PC_CENTER } photo_corner_t;
typedef struct {
    int interval_s;            // 5 to 86400
    int shuffle, clock;        // clock: also in the slideshow
    int saver, saver_s;        // saver_t; after this long without a touch (60 to 7200)
    int corner, large;         // of the clock on a photo
    int by_hand;               // 1: a photo stays until a touch or a command (`auto` off). Last, and stored by itself (photo_settings_set)
} photo_settings_t;
extern const char *const photo_corner_names[5], *const photo_saver_names[4];   // for the API
photo_settings_t photo_settings(void);
bool photo_settings_set(const photo_settings_t *s);      // false: a value out of range, nothing changed

void photo_show_start(void);                             // with the display lock held, once
bool photo_work(void (*job)(void *), void *arg);         // runs on the photo task (its stack is in PSRAM); false: too much waits
int photo_playable(void);                                // photos that can be shown

// With the display lock held:
lv_obj_t *photo_show_screen(void);
bool photo_show_active(void);                            // on the screen, as the slideshow or the screen saver
bool photo_saver_active(void);
void photo_saver_begin(void);                            // the show is about to be the screen saver
void photo_show_begin(int first);                        // it is about to be the slideshow, from photo `first` (-1: go on)
void photo_show_step(int by);
void photo_show_pause(bool on);
bool photo_show_paused(void);
void photo_show_now(char *name, size_t size);            // the photo on the screen ("": none)
