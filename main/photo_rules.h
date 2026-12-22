// The rules of the Photos app that need no hardware: which names and which JPEG files are taken, the order the photos
// come in, and what the screen does while nobody touches it. Pure: host-tested. The store is photo_store.c.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PHOTO_NAME_MAX 40
#define PHOTO_MAX 500                    // in the list, both stores together
#define PHOTO_BYTES_MAX (1024 * 1024)    // one photo's file
#define PHOTO_W 1024                     // a photo is at most the size of the screen: a computer makes it so
#define PHOTO_H 600

// Letters, digits, dot, dash and underscore, not starting with a dot, ending in .jpg or .jpeg: no way out of the folder.
bool photo_name_ok(const char *name);

// Checks a JPEG the whole way through, for what the hardware decoder can do (baseline, one scan, no CMYK), and takes out
// everything that is not the picture: camera data, places, thumbnails, comments, and what follows its end. *len is the
// new length. NULL: good; otherwise the ERR word: "not-a-jpeg", "damaged", "unsupported-jpeg", "too-large".
const char *photo_check(uint8_t *jpg, size_t *len, int *w, int *h);

// ---- the order of a show: every photo once, then again. Shuffled, each round has a new order, and the same photo does
// not come twice in a row between two rounds.
typedef struct { uint16_t at[PHOTO_MAX]; int n, pos; bool shuffle; uint32_t seed; } photo_deck_t;
void photo_deck_make(photo_deck_t *d, int n, bool shuffle, int first, uint32_t seed);   // first: shown first; -1: any
int photo_deck_now(const photo_deck_t *d);           // -1: there are none
int photo_deck_step(photo_deck_t *d, int by);        // +1 next, -1 previous

// ---- the screen saver. One idle time decides everything (clock.c): touch, then the screen saver after saver_s, or
// without one the clock after clock_s, then the screen off after off_s. Off always wins.
typedef enum { SAVER_OFF, SAVER_PHOTOS, SAVER_PHOTOS_CLOCK, SAVER_CLOCK } saver_t;
typedef enum { REST_NONE, REST_DIM, REST_CLOCK, REST_SAVER_PHOTOS, REST_SAVER_CLOCK, REST_OFF } rest_t;
typedef struct {
    uint32_t idle_s;
    int clock_s, saver_s, off_s;         // 0: never
    saver_t saver;
    int photos;                          // how many there are to show
    bool time_known;                     // until then no clock is shown
    bool stays;                          // the screen is made to be left on (Dashboard, a slideshow): only dimmed
    bool busy;                           // a message, a question, video, a voice, an update or setup: no screen saver
} rest_in_t;
rest_t photo_rest(const rest_in_t *in);

// A clock that does not stay in one place: its offset, a few pixels, in the given minute.
void photo_drift(unsigned minute, int *dx, int *dy);
