// The camera for assistants: "look" (one picture), "watch" (a picture every few seconds for a while), and a picture the
// person takes to show them (docs/AGENT.md, Camera). The rules are look_rules.c, the camera camera_dev.c, the screens
// agent_look_ui.c. agent.c hands the commands over.
//
// The camera runs only while its live picture and the red CAMERA ON sign are on a lit screen (privacy.h): covered by
// something else, or with the screen off, it is closed and a watch waits. Pictures are in memory only, leave only
// sealed, and are overwritten when they were fetched, thrown away, or not fetched in time.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "look_rules.h"
#include "lvgl.h"

void agent_look_start(void);
bool agent_look_allowed(void);            // Settings > Dashboard > Camera for assistants
void agent_look_set_allowed(bool on);     // off ends what is going on

// For agent.c. `key`: the id of the assistant's key. Each returns NULL, or the ERR word.
const char *agent_look_request(const char *json, size_t len, bool watch, const char *key, uint32_t id);
const char *agent_look_get(const char *args, int fd, const char *key, const uint8_t seal_key[32]);   // seal_key NULL: base64
bool agent_look_done(uint32_t id, const char *key, const char *by, bool drop);   // by: that assistant's name
void agent_look_forget_key(const char *key);   // NULL: all
int agent_look_state(char *out, size_t size);  // JSON for AGENT STATE; returns its length
bool agent_look_busy(void);                    // no other request now
bool agent_look_view(uint32_t *seq, int *left, bool *aside);   // on the screen now; aside: other things come in front

// For the screen.
bool agent_look_open(void);                    // the person: a new picture to show, or back to what was put aside
void agent_look_act(uint32_t id, look_act_t act);
typedef enum { LOOK_IDLE_NOW, LOOK_WATCH_ASIDE, LOOK_PICTURE_ASIDE } look_aside_t;
look_aside_t agent_look_aside(void);
void agent_look_get_rules(look_t *out, int *left);
void agent_look_seen(bool on);                 // the screen says, several times a second, whether the look is in front
bool agent_look_keeps_on(void);                // no clock and no screen off meanwhile (clock.c)

// agent_look_ui.c, on the agents' screen (agent_ui.c); with the display lock held.
void agent_look_draw(lv_obj_t *scr, int top);
void agent_look_draw_tick(int left);
void agent_look_picture(const uint16_t *px, int w, int h);   // the next live picture, or the still one; NULL: none
// The size of the picture on the screen, in sixteenths of the camera's.
#define LOOK_LARGE 10                          // 800 x 450
#define LOOK_SMALL 8                           // 640 x 360: a watch
