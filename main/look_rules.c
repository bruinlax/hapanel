#include "look_rules.h"
#include <string.h>

const char *const look_kinds[] = {"look", "watch", "show"};
const char *const look_states[] = {"none", "asking", "live", "countdown", "taking", "review", "sent", "watching",
                                   "fetched", "refused", "cancelled", "expired", "stopped", "gone", "failed"};

static void enter(look_t *l, look_state_t s, int64_t now) {
    l->state = s;
    l->since = now;
    l->seq++;
    l->hidden = false;
}

bool look_active(const look_t *l) { return l->state > LOOK_NONE && l->state <= LOOK_WATCHING; }
bool look_busy(const look_t *l) {
    return look_active(l) && l->state != LOOK_WATCHING && !(l->state == LOOK_SENT && l->kind == LOOK_SHOW);
}

static void begin(look_t *l, look_kind_t kind, uint32_t id) {
    memset(&l->req, 0, sizeof(l->req));
    memset(l->key, 0, sizeof(l->key));
    l->kind = kind; l->id = id; l->bound = false; l->pictures = 0; l->began = l->last = 0;
}

const char *look_request(look_t *l, bool watch, const agent_look_t *req, const char *key, uint32_t id, int64_t now) {
    if (l->state == LOOK_SENT && l->kind == LOOK_SHOW) return "picture-waits";   // the person has one for it already
    if (look_active(l)) return "busy";
    if (l->refused_at && now - l->refused_at < LOOK_AFTER_NO) return "refused-recently";
    begin(l, watch ? LOOK_WATCH : LOOK_ONE, id);
    l->req = *req;
    strncpy(l->key, key, sizeof(l->key) - 1);
    l->bound = true;
    enter(l, LOOK_ASKING, now);
    return NULL;
}

bool look_show(look_t *l, uint32_t id, int64_t now) {
    if (look_active(l)) return false;
    begin(l, LOOK_SHOW, id);
    enter(l, LOOK_LIVE, now);
    return true;
}

bool look_act(look_t *l, uint32_t id, look_act_t act, bool remote, int64_t now) {
    if (l->id != id || !look_active(l)) return false;
    look_state_t s = l->state;
    if (remote && (act == LOOK_ALLOW || act == LOOK_TAKE || act == LOOK_COUNT3 || act == LOOK_SEND)) return false;
    switch (act) {
    case LOOK_ALLOW:
        if (s != LOOK_ASKING || now - l->since < LOOK_SETTLE) return false;
        l->began = now;
        enter(l, l->kind == LOOK_WATCH ? LOOK_WATCHING : LOOK_LIVE, now);
        return true;
    case LOOK_REFUSE:
        if (s != LOOK_ASKING) return false;
        l->refused_at = now;
        enter(l, LOOK_REFUSED, now);
        return true;
    case LOOK_TAKE:
        if (s != LOOK_LIVE && s != LOOK_COUNTDOWN) return false;
        enter(l, LOOK_TAKING, now);
        return true;
    case LOOK_COUNT3:
        if (s != LOOK_LIVE) return false;
        enter(l, LOOK_COUNTDOWN, now);
        return true;
    case LOOK_SEND:
        if (s != LOOK_REVIEW || now - l->since < LOOK_SEND_SETTLE) return false;
        enter(l, LOOK_SENT, now);
        return true;
    case LOOK_AGAIN:
        if (s != LOOK_REVIEW && s != LOOK_COUNTDOWN) return false;
        enter(l, LOOK_LIVE, now);
        return true;
    case LOOK_HIDE:
        if (s != LOOK_WATCHING && !(s == LOOK_SENT && l->kind == LOOK_SHOW)) return false;
        l->hidden = true;
        l->seq++;
        return true;
    case LOOK_END:
        enter(l, s == LOOK_WATCHING ? LOOK_STOPPED : LOOK_CANCELLED, now);
        return true;
    }
    return false;
}

void look_unhide(look_t *l) { if (l->hidden) { l->hidden = false; l->seq++; } }

void look_tick(look_t *l, int64_t now, bool here) {
    int64_t age = now - l->since;
    if (!look_active(l)) return;
    if (l->kind != LOOK_SHOW && l->req.client && !here) { enter(l, LOOK_GONE, now); return; }
    switch (l->state) {
    case LOOK_ASKING: if (l->req.expires > 0 && age > l->req.expires * LOOK_S) enter(l, LOOK_EXPIRED, now); break;
    case LOOK_COUNTDOWN: if (age >= LOOK_COUNT) enter(l, LOOK_TAKING, now); break;
    case LOOK_LIVE: case LOOK_TAKING: case LOOK_REVIEW: if (age > LOOK_IDLE) enter(l, LOOK_EXPIRED, now); break;
    case LOOK_SENT: if (age > (l->kind == LOOK_SHOW ? LOOK_KEEP_SHOWN : LOOK_KEEP)) enter(l, LOOK_EXPIRED, now); break;
    case LOOK_WATCHING: if (now - l->began >= l->req.minutes * 60 * LOOK_S) enter(l, LOOK_STOPPED, now); break;
    default: break;
    }
}

bool look_wants_camera(const look_t *l) {
    return !l->hidden && (l->state == LOOK_LIVE || l->state == LOOK_COUNTDOWN || l->state == LOOK_TAKING || l->state == LOOK_WATCHING);
}

bool look_due(const look_t *l, int64_t now) {
    if (l->state == LOOK_WATCHING) return !l->hidden && (!l->last || now - l->last >= l->req.every * LOOK_S);
    return l->state == LOOK_TAKING;
}

void look_taken(look_t *l, bool ok, int64_t now) {
    if (l->state == LOOK_WATCHING) l->last = now;   // one that failed: the next one, in its time
    else if (l->state == LOOK_TAKING) enter(l, ok ? LOOK_REVIEW : LOOK_FAILED, now);
}

void look_fail(look_t *l, int64_t now) { if (look_active(l)) enter(l, LOOK_FAILED, now); }

bool look_may_fetch(const look_t *l, uint32_t id, const char *key) {
    if (l->id != id || (l->state != LOOK_SENT && l->state != LOOK_WATCHING)) return false;
    return !l->bound || !strcmp(l->key, key);
}

void look_fetching(look_t *l, const char *key) {
    if (l->bound) return;
    strncpy(l->key, key, sizeof(l->key) - 1);
    l->bound = true;
}

bool look_done(look_t *l, uint32_t id, const char *key, bool drop, int64_t now) {
    if (l->id != id || !look_active(l) || !l->bound || strcmp(l->key, key)) return false;
    if (drop && l->state != LOOK_SENT) return false;
    if (drop) l->pictures++;
    enter(l, drop ? LOOK_FETCHED : l->state == LOOK_WATCHING ? LOOK_STOPPED : LOOK_CANCELLED, now);
    return true;
}

int look_left(const look_t *l, int64_t now) {
    int64_t total = l->state == LOOK_ASKING ? l->req.expires * LOOK_S : l->state == LOOK_COUNTDOWN ? LOOK_COUNT
                  : l->state == LOOK_SENT ? (l->kind == LOOK_SHOW ? LOOK_KEEP_SHOWN : LOOK_KEEP)
                  : l->state == LOOK_WATCHING ? l->req.minutes * 60 * LOOK_S : 0;
    if (total <= 0) return -1;
    int64_t left = total - (now - l->since);
    return left <= 0 ? 0 : (int)((left + LOOK_S - 1) / LOOK_S);
}

bool look_on_screen(const look_t *l, int64_t now) {
    int64_t notice = l->kind == LOOK_SHOW && l->state == LOOK_FETCHED ? LOOK_NOTICE_SHOWN : LOOK_NOTICE;
    return !l->hidden && (look_active(l) || (l->state > LOOK_WATCHING && now - l->since < notice));
}
