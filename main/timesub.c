#include "timesub.h"

static void later(timesub_t *t, int64_t now_us) {
    if (t->backoff_s < TIMESUB_FIRST_S) t->backoff_s = TIMESUB_FIRST_S;
    t->retry_at_us = now_us + (int64_t)t->backoff_s * 1000000;
    t->backoff_s = t->backoff_s * 2 > TIMESUB_MAX_S ? TIMESUB_MAX_S : t->backoff_s * 2;
}

void timesub_tick(timesub_t *t, int64_t now_us, bool link_ready) {
    if (t->id && t->failed == t->id) {
        t->forget(t->id, t->ctx);   // frees its handler slot (a no-op when a lost link already did)
        t->id = 0;
        t->failed = 0;
        if (t->link_lost) t->retry_at_us = now_us;
        else later(t, now_us);
        t->link_lost = false;
    }
    if (t->id || !link_ready || now_us < t->retry_at_us) return;
    int id = t->subscribe(t->ctx);
    if (id) t->id = id;
    else later(t, now_us);
}

void timesub_failed(timesub_t *t, int id, bool link_lost) { t->link_lost = link_lost; t->failed = id; }
void timesub_ok(timesub_t *t) { t->backoff_s = TIMESUB_FIRST_S; }
