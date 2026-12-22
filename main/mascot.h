// What the mascot does: from what the panel is doing (or a face an assistant chose) to a body and a face at each moment.
// Pure C, no LVGL, tested on the host; mascot_view.c draws it, faces/ holds the scenes.
//
// Scenes it needs in the pack: stand and walk (bodies, with a "mount" for the face); hello, asleep, attend, listen, pleased,
// amber, red, annoyed, angry (faces); foot_tap and stamp (bodies while annoyed and angry). Every other listed face, and the walk, is a reaction: played once now and then while awake.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "routine.h"

typedef enum {
    MASCOT_ASLEEP,    // nothing is connected
    MASCOT_AWAKE,     // an assistant is connected: hello, over and over, with a reaction every 35 to 90 s
    MASCOT_ATTEND,    // a prompt asks for something
    MASCOT_LISTEN,    // it records
    MASCOT_MESSAGE,   // a message waits until someone dismisses it: amber
    MASCOT_URGENT,    // an urgent one: red
} mascot_want_t;

#define MASCOT_BAG 32
typedef struct {
    const routine_t *r;
    float range;              // how far from the middle it may walk, in units; too little: it does not walk
    uint32_t rng, last, clock;   // clock: ms it has been drawn
    bool started;
    mascot_want_t want, was;
    int chosen;               // a face asked for by name, or -1
    unsigned round, round_seen;
    bool once;
    // The face, and the one it fades from:
    int face, from;
    uint32_t face_at, from_ms;   // when it began; where the other one stopped
    // Reactions:
    int reacting;             // the face or walk that plays once now, or -1
    bool touched;             // it was asked for by a touch: it plays even over amber and red
    int hits;                 // touches in quick succession: ANNOYED of them annoy it, ANGRY make it angry
    uint32_t hit_at, wobble;  // when the last one was; ms of wobbling left
    int body;                 // stand, foot_tap or stamp
    uint32_t body_at;
    uint32_t due;             // when the next one comes
    int worn;                 // what it wears, or -1: then no reaction with a hat of its own comes by itself or by touch
    uint8_t bag[MASCOT_BAG];
    int n_bag, last_reaction;
    // The walk: to each of these places in turn, the middle last.
    bool walking;
    float x, facing, to[3];
    int leg, legs;
    uint32_t walk_ms;
} mascot_t;

typedef struct { int body; uint32_t ms; routine_pose_t pose; routine_mount_t face[2]; int n_faces; bool slow; } mascot_frame_t;
// pose.x: units from the middle. slow: it sleeps, fewer pictures a second are enough.

void mascot_init(mascot_t *m, const routine_t *r, float range, uint32_t seed);
void mascot_want(mascot_t *m, mascot_want_t want);
// A face to show while nothing more important is on: `round` changes with every request. -1: none.
void mascot_face(mascot_t *m, int face, bool once, unsigned round);
// Someone touched it: a reaction at once, whatever it was doing, except while it attends or listens. The first few get
// any reaction from the mix; more in quick succession annoy it, then make it angry, until it is left alone for a while.
// Returns the face, or -1.
int mascot_touch(mascot_t *m);
void mascot_worn(mascot_t *m, int worn);   // from mascot_wears
// Someone answered: "pleased", once, over whatever is wanted, from `into` ms in (it began on another screen).
void mascot_please(mascot_t *m, uint32_t into);
void mascot_step(mascot_t *m, uint32_t now_ms, mascot_frame_t *out);

// What it wears ("wear" in the pack, with the days of each: faces/60-wear.json): MASCOT_AUTO, by the day; MASCOT_BARE,
// nothing; or a scene. `day`: month * 100 + day, 0 while the date is not known, and then Automatic is nothing.
#define MASCOT_BARE (-1)
#define MASCOT_AUTO (-2)
int mascot_wears(const routine_t *r, int set, int day);   // a scene, or -1
