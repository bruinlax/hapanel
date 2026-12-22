// The photos: a few in the display's own flash (the "storage" partition, photo_flash.h), and many on a memory card when
// one is in use (photo_card.h). One list of both, the built-in ones first. docs/PHOTOS.md.
//
// Everything that comes in is checked (photo_rules.h) and decoded once before it is stored. The list can be read from any
// task at any time; the rest does file work and takes its time: not from the LVGL task (photos_app.c has a task for it).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "photo_card.h"
#include "photo_rules.h"

typedef enum { PHOTO_BUILTIN, PHOTO_CARD, PHOTO_ANYWHERE } photo_where_t;
typedef struct {
    char name[PHOTO_NAME_MAX + 1];
    uint8_t where;
    bool bad;                // on the card, and not a photo this display can show
    uint16_t w, h;           // 0: on the card, not read yet
    uint32_t bytes;
} photo_t;
typedef struct { uint64_t total, free_bytes; int photos; } photo_space_t;

void photo_store_start(void);
int photo_count(void);
unsigned photo_generation(void);             // changes with the list
bool photo_at(int i, photo_t *out);
int photo_find(const char *name, photo_where_t where);     // -1: no such photo. ANYWHERE: built in first
void photo_space(photo_where_t where, photo_space_t *out);
card_t photo_card_state(void);
int photo_card_skipped(void);                // files in the card's folder that have a name we cannot use

// These return NULL, or the ERR word.
const char *photo_add(const char *name, const uint8_t *jpg, size_t len, photo_where_t where, photo_t *made);   // ANYWHERE: the card, if ready
const char *photo_delete(const char *name, photo_where_t where);
const char *photo_move(const char *name, photo_where_t where, int to);   // its place in its own store, from 0
uint8_t *photo_read(const photo_t *p, size_t *len);        // free() it; NULL: it cannot be read. A card that is gone is noticed here
void photo_mark(const photo_t *p, bool bad, int w, int h);  // what reading it showed

bool photo_card_used(void);                  // Settings > Photos > Memory card; off until the owner turns it on
void photo_card_use(bool on);
card_t photo_card_look(void);                // a card put in later: looks again
card_t photo_card_erase(void);               // formats it: only after a yes on the screen
