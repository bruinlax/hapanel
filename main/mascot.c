#include "mascot.h"
#include <math.h>
#include <string.h>

#define FADE_MS 280          // from one face to another
#define TURN_MS 260.0f       // from facing the viewer to facing the way it walks
#define PACE 50.0f           // units a second: what the feet do in the "walk" scene (faces/20-body.json)
#define ANNOYED 4            // touches in quick succession
#define ANGRY 7
#define QUICK_MS 2500        // so soon after the last one
#define CALMS_MS 4000        // left alone: from angry to annoyed, and from there to normal
#define WOBBLE_MS 320
#define ROOM 24.0f           // less than this to walk in: it stays where it is

static uint32_t rnd(mascot_t *m, uint32_t n) {
    m->rng = (m->rng ^ m->last) * 1664525u + 1013904223u;
    return (m->rng >> 16) % n;
}
static int find(const mascot_t *m, const char *name) { int i = routine_find(m->r, name); return i < 0 ? 0 : i; }
static bool walk(const mascot_t *m, int scene) { return scene == find(m, "walk"); }

void mascot_init(mascot_t *m, const routine_t *r, float range, uint32_t seed) {
    memset(m, 0, sizeof(*m));
    m->r = r; m->range = range; m->rng = seed;
    m->chosen = m->from = m->reacting = m->last_reaction = m->worn = -1;
}
void mascot_want(mascot_t *m, mascot_want_t want) { m->want = want; }
void mascot_worn(mascot_t *m, int worn) { m->worn = worn; }
void mascot_face(mascot_t *m, int face, bool once, unsigned round) { m->chosen = face; m->once = once; m->round = round; }

static void later(mascot_t *m) { m->reacting = -1; m->touched = false; m->due = m->clock + 35000 + rnd(m, 55001); }

static void set_face(mascot_t *m, int scene) {
    if (m->started && scene == m->face) return;
    m->from = m->started ? m->face : -1;
    m->from_ms = m->clock - m->face_at;
    m->face = scene;
    m->face_at = m->clock;
}

static void set_out(mascot_t *m) {
    if (m->walking || m->range < ROOM) return;
    float side = rnd(m, 2) ? m->range : -m->range;
    m->to[0] = side; m->to[1] = -side; m->to[2] = 0;
    m->leg = 0; m->legs = 3;
    m->walking = true;
    m->walk_ms = 0;
}

// Each reaction once before any comes again, and never the same twice running.
static int next_reaction(mascot_t *m) {
    if (!m->n_bag) {
        const int no[] = {find(m, "hello"), find(m, "asleep"), find(m, "amber"), find(m, "red")};
        for (int i = 0; i < m->r->n_names && m->n_bag < MASCOT_BAG; i++) {
            if (!routine_listed(m->r, i) || i == no[0] || i == no[1] || i == no[2] || i == no[3]) continue;
            if ((walk(m, i) || i == find(m, "wave")) && m->range < ROOM) continue;   // they need room beside it
            m->bag[m->n_bag++] = i;
        }
        for (int i = m->n_bag; i > 1; i--) {
            int k = rnd(m, i);
            uint8_t t = m->bag[i - 1]; m->bag[i - 1] = m->bag[k]; m->bag[k] = t;
        }
        if (m->n_bag > 1 && m->bag[m->n_bag - 1] == m->last_reaction) {
            uint8_t t = m->bag[0]; m->bag[0] = m->bag[m->n_bag - 1]; m->bag[m->n_bag - 1] = t;
        }
    }
    return m->n_bag ? (m->last_reaction = m->bag[--m->n_bag]) : -1;
}

static int draw_reaction(mascot_t *m) {
    for (int i = 0; i < 2 * MASCOT_BAG; i++) {   // one hat at a time
        int k = next_reaction(m);
        if (k < 0 || m->worn < 0 || !routine_bare(m->r, k)) return k;
    }
    return -1;
}

static void go_home(mascot_t *m) { if (m->walking && m->legs == 3) { m->to[0] = 0; m->leg = 0; m->legs = 1; } }

int mascot_touch(mascot_t *m) {
    if (!m->started || m->want == MASCOT_ATTEND || m->want == MASCOT_LISTEN) return -1;
    m->hits++;
    m->hit_at = m->clock;
    m->wobble = WOBBLE_MS;
    if (m->hits >= ANNOYED) {
        later(m);
        go_home(m);
        return find(m, m->hits >= ANGRY ? "angry" : "annoyed");
    }
    int k = draw_reaction(m);
    if (k >= 0 && walk(m, k) && m->walking) k = draw_reaction(m);   // it is walking: something else
    if (k < 0) return -1;
    m->reacting = k;
    m->touched = true;
    if (walk(m, k)) set_out(m); else go_home(m);
    if (k == m->face) m->face_at = m->clock;
    return k;
}

void mascot_please(mascot_t *m, uint32_t into) {
    int k = find(m, "pleased");
    if (into >= routine_ms(m->r, k)) return;
    go_home(m);
    set_face(m, k);
    m->face_at = m->clock - into;
    m->reacting = k;
    m->touched = true;
    m->hits = 0;
}

static void decide(mascot_t *m) {
    bool calm = m->want == MASCOT_ASLEEP || m->want == MASCOT_AWAKE;
    if (m->round != m->round_seen) {   // asked for by name: now, instead of a reaction
        m->round_seen = m->round;
        later(m);
        if (m->chosen >= 0 && m->once) {
            m->reacting = m->chosen;
            m->face_at = m->clock;     // the same one again starts over
            if (walk(m, m->chosen)) set_out(m);
        }
    }
    if (m->want != m->was || !m->started) { m->hits = 0; if (m->reacting < 0 || !calm) later(m); m->was = m->want; }
    uint32_t alone = m->clock - m->hit_at;
    if (m->hits >= ANGRY ? alone > CALMS_MS : m->hits >= ANNOYED ? alone > CALMS_MS : alone > QUICK_MS) {
        m->hits = m->hits >= ANGRY ? ANNOYED : 0;
        m->hit_at = m->clock;
    }
    int hello = find(m, "hello");
    if (m->reacting >= 0 && (walk(m, m->reacting) ? !m->walking : m->face == m->reacting && m->clock - m->face_at >= routine_ms(m->r, m->reacting))) later(m);
    bool hold = m->chosen >= 0 && !m->once;
    if (m->want == MASCOT_AWAKE && m->reacting < 0 && !hold && m->hits < ANNOYED && (int32_t)(m->clock - m->due) >= 0) {
        m->reacting = draw_reaction(m);
        if (m->reacting < 0) later(m);
        else if (walk(m, m->reacting)) set_out(m);
    }
    int face = m->reacting >= 0 ? m->reacting : hold ? m->chosen : m->want == MASCOT_AWAKE ? hello : find(m, "asleep");
    if (walk(m, face)) { if (hold && calm) set_out(m); face = hello; }
    if (m->hits >= ANNOYED) face = find(m, m->hits >= ANGRY ? "angry" : "annoyed");
    else if (!(m->touched && m->reacting >= 0)) switch (m->want) {
    case MASCOT_ATTEND: face = find(m, "attend"); break;
    case MASCOT_LISTEN: face = find(m, "listen"); break;
    case MASCOT_MESSAGE: face = find(m, "amber"); break;
    case MASCOT_URGENT: face = find(m, "red"); break;
    default: if (m->walking && face == find(m, "asleep")) face = hello;   // home first, then to sleep
    }
    if (!calm || (m->want == MASCOT_ASLEEP && m->reacting < 0 && !hold)) go_home(m);   // something else is wanted
    set_face(m, face);
}

// The feet push it along as far as it has turned (face_x in the "walk" scene), so they never slide.
static void step(mascot_t *m, float dt, float round) {
    float left = m->to[m->leg] - m->x, stop = PACE / 1000 * TURN_MS * m->facing * m->facing / 2, aim = 0;
    if (fabsf(left) > 0.7f && (m->facing * left < 0 || fabsf(left) > stop)) aim = m->facing * left < 0 ? 0 : left > 0 ? 1 : -1;
    float by = dt / TURN_MS;
    if (m->facing < aim) m->facing = fminf(aim, m->facing + by); else m->facing = fmaxf(aim, m->facing - by);
    m->x += m->facing * PACE * dt / 1000;
    uint32_t before = m->walk_ms;
    m->walk_ms += (uint32_t)dt;
    if (m->facing == 0 && aim == 0 && fabsf(m->to[m->leg] - m->x) < 3) {
        if (m->leg + 1 < m->legs) m->leg++;
        else if ((uint32_t)(before / (round / 2)) != (uint32_t)(m->walk_ms / (round / 2))) {   // both feet are down
            m->walking = false; m->x = 0; m->walk_ms = 0;
        }
    }
}

void mascot_step(mascot_t *m, uint32_t now, mascot_frame_t *out) {
    uint32_t dt = m->started ? now - m->last : 0;
    m->last = now;
    if (dt > 100) dt = 100;   // it was not on the screen
    m->clock += dt;
    decide(m);
    m->started = true;
    // Another body only when both feet are down: at the start of a round.
    int still = find(m, "stand"), wanted = m->hits >= ANGRY ? find(m, "stamp") : m->hits >= ANNOYED ? find(m, "foot_tap") : still;
    if (!m->body || m->walking) { m->body = still; m->body_at = m->clock; }
    uint32_t round = routine_ms(m->r, m->body), into = m->clock - m->body_at;
    if (wanted != m->body && (m->body == still || into / round != (into - dt) / round)) { m->body = wanted; m->body_at = m->clock; }
    int body = m->walking ? find(m, "walk") : m->body;
    if (m->walking) step(m, dt, routine_ms(m->r, body));
    float fade = m->from < 0 ? 1 : (m->clock - m->face_at) / (float)FADE_MS;
    if (fade >= 1) { fade = 1; m->from = -1; }
    memset(out, 0, sizeof(*out));
    out->body = body;
    out->ms = m->walking ? m->walk_ms : m->clock - m->body_at;
    m->wobble = m->wobble > dt ? m->wobble - dt : 0;
    float wobble = 7.0f * m->wobble / WOBBLE_MS * sinf((WOBBLE_MS - m->wobble) * 0.0628f);   // ten a second, dying out
    out->pose = (routine_pose_t){.x = m->x + wobble, .scale = 1, .facing = m->facing};
    if (m->from >= 0) out->face[out->n_faces++] = (routine_mount_t){m->from, m->from_ms, 1 - fade * fade * (3 - 2 * fade)};
    out->face[out->n_faces++] = (routine_mount_t){m->face, m->clock - m->face_at, fade * fade * (3 - 2 * fade)};
    out->slow = !m->walking && fade == 1 && m->want == MASCOT_ASLEEP && m->reacting < 0 && !m->wobble && m->face == find(m, "asleep");
}

int mascot_wears(const routine_t *r, int set, int day) {
    int from, to;
    if (set != MASCOT_AUTO) return set;
    for (int i = 0; day && i < r->n_wear; i++) {
        int scene = routine_wear(r, i, &from, &to);
        if (from && (from <= to ? day >= from && day <= to : day >= from || day <= to)) return scene;
    }
    return MASCOT_BARE;
}
