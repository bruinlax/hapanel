// Keeping one Home Assistant subscription alive (the clock's render_template) without leaking handler slots. A
// failed subscription is forgotten (ha_ws_forget) before a new one is made, and retries back off from 2 s to 5
// minutes; a lost link retries at once. The handler reports what happened; the owner's task calls timesub_tick.
// Pure (subscribe and forget are the caller's): host-tested.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define TIMESUB_FIRST_S 2
#define TIMESUB_MAX_S 300

typedef struct {
    int (*subscribe)(void *ctx);          // returns the new id, or 0
    void (*forget)(int id, void *ctx);
    void *ctx;
    volatile int id;                      // the live subscription, 0 when none
    volatile int failed;                  // an id the handler saw fail (may come before subscribe returns)
    volatile bool link_lost;
    int64_t retry_at_us;
    int backoff_s;
} timesub_t;

void timesub_tick(timesub_t *t, int64_t now_us, bool link_ready);
void timesub_failed(timesub_t *t, int id, bool link_lost);   // from the handler: an error result or error event
void timesub_ok(timesub_t *t);                               // from the handler: a good event
