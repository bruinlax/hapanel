// The mascot on a screen: mascot.c decides what it does, routine.c draws it, from the pack made of faces/*.json.
// It draws only while its screen is in front and lit. LVGL thread, except mascot_face_find and mascot_face_names.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "lvgl.h"
#include "mascot.h"

// scale: pixels per unit (the ball is 192 units across, 204 with its shoes). walks: it strolls about.
// `bg` is the colour behind it. NULL: no memory, or no pack.
lv_obj_t *mascot_view(lv_obj_t *parent, int w, int h, float scale, bool walks, uint32_t bg);
// The question on the screen was answered: it is pleased for a moment, on whichever screen it is seen.
void mascot_view_please(void);
void mascot_view_want(lv_obj_t *v, mascot_want_t want);
void mascot_view_face(lv_obj_t *v, int face, bool once, unsigned round);   // as mascot_face

typedef struct { float fps, ms, most_ms; } mascot_speed_t;
mascot_speed_t mascot_view_speed(void);

int mascot_face_find(const char *name);              // one of those offered by name, or -1
const char *mascot_face_name(int face);
void mascot_face_names(char *out, size_t size);      // "\"hello\",\"wave\"", for JSON

// What it wears on every screen (docs/WEAR.md), stored: "auto" (the default: by the day), "off", or a name. Any thread.
bool mascot_wear_set(const char *what);              // false: nothing is called that
const char *mascot_wear_get(void);
const char *mascot_wear_now(void);                   // the name of what it has on, or ""
int mascot_wear_count(void);
const char *mascot_wear_name(int i);
