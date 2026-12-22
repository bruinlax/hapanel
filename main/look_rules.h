// Who may look through the camera, when, and for how long: the states of one look, without the camera, the screen or a
// clock of its own. Pure C, host-tested (test/host/test_look.c). agent_look.c feeds it and does what it says.
//
//   one picture an assistant asked for     asking, live [, countdown], taking, review, sent, fetched
//   a watch an assistant asked for         asking, watching, stopped
//   a picture the person wants to show     live [, countdown], taking, review, sent, fetched
//
// There is one look at a time. What gives something away (Allow, Take picture, Send) counts only from a finger on the
// screen, never from a tap that came over the network; what ends it always counts.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "agent_req.h"

#define LOOK_S 1000000LL
#define LOOK_SETTLE (1000000LL)        // a finger already on its way to something else must not press Allow
#define LOOK_SEND_SETTLE (600000LL)    // nor Send, twice on Take picture
#define LOOK_COUNT (3 * LOOK_S)
#define LOOK_IDLE (180 * LOOK_S)       // nobody takes or sends a picture
#define LOOK_KEEP (120 * LOOK_S)       // sent, and the assistant that asked does not fetch it
#define LOOK_KEEP_SHOWN (300 * LOOK_S) // the same for a picture nobody asked for
#define LOOK_AFTER_NO (30 * LOOK_S)    // after Not now, no new request for this long
#define LOOK_NOTICE (3 * LOOK_S)       // how it ended stays on the screen
#define LOOK_NOTICE_SHOWN (8 * LOOK_S) // the same when the person's own picture was fetched: they may be looking away

typedef enum { LOOK_ONE, LOOK_WATCH, LOOK_SHOW } look_kind_t;
typedef enum {
    LOOK_NONE, LOOK_ASKING, LOOK_LIVE, LOOK_COUNTDOWN, LOOK_TAKING, LOOK_REVIEW, LOOK_SENT, LOOK_WATCHING,
    LOOK_FETCHED, LOOK_REFUSED, LOOK_CANCELLED, LOOK_EXPIRED, LOOK_STOPPED, LOOK_GONE, LOOK_FAILED,   // over
} look_state_t;
typedef enum { LOOK_ALLOW, LOOK_REFUSE, LOOK_TAKE, LOOK_COUNT3, LOOK_SEND, LOOK_AGAIN, LOOK_END, LOOK_HIDE } look_act_t;
extern const char *const look_kinds[], *const look_states[];

typedef struct {
    look_kind_t kind;
    look_state_t state;
    uint32_t id;
    uint32_t seq;              // changes with every state: the screen draws itself again
    int64_t since;             // when it entered this state
    int64_t refused_at;
    int64_t began, last;       // a watch: when it was allowed, and its last picture
    bool hidden;               // a watch or a waiting picture put aside: nothing of it on the screen
    agent_look_t req;
    char key[9];               // the key of the assistant that asked, or that began to fetch
    bool bound;                // key is set
    int pictures;              // that an assistant has got
} look_t;

bool look_active(const look_t *l);
bool look_busy(const look_t *l);         // holds the screen: no other request now
// Each is called with the time in microseconds. The request returns NULL, or an ERR word.
const char *look_request(look_t *l, bool watch, const agent_look_t *req, const char *key, uint32_t id, int64_t now);
bool look_show(look_t *l, uint32_t id, int64_t now);          // the person starts one
bool look_act(look_t *l, uint32_t id, look_act_t act, bool remote, int64_t now);
void look_unhide(look_t *l);
void look_tick(look_t *l, int64_t now, bool here);            // here: the assistant that asked is still connected
bool look_wants_camera(const look_t *l);                      // while its preview is on the screen
bool look_due(const look_t *l, int64_t now);                  // a picture must be taken now
void look_taken(look_t *l, bool ok, int64_t now);
void look_fail(look_t *l, int64_t now);
bool look_may_fetch(const look_t *l, uint32_t id, const char *key);
void look_fetching(look_t *l, const char *key);               // the first part goes out: from now on only to this key
bool look_done(look_t *l, uint32_t id, const char *key, bool drop, int64_t now);   // DROP (it has the picture) or CANCEL
int look_left(const look_t *l, int64_t now);                  // seconds of the prompt, the countdown, the watch or the wait; -1: no limit
bool look_on_screen(const look_t *l, int64_t now);
