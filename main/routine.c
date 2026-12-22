#include "routine.h"
#include <math.h>
#include <string.h>
#include "esp_heap_caps.h"

// "SGV1" 0xff 0x05, u16 names, u16 to wear, u16 colours, u16 nodes, u16 keys; names: 16 bytes text, u16 node, u16 (one round
// in 10 ms) * 2 + (offered by name) + 0x8000 (has a hat of its own); to wear: u16 name, u16 from, u16 to (month * 100 + day, or 0); colours: RGB565; nodes: u8 op, u8 arg, u16 p0, u32 ms, i16 p1..p4; keys: u16 ms, i16 x, y, rx,
// ry. Little endian. Children come before their parents.
enum { WAIT, ELLIPSE, RECT, VALUE, SEQUENCE, PARALLEL, APPLY, KEYED, CLIP, MOUNT, CURVE, MORPH, HEAD, OPS };
enum { CH_X, CH_Y, CH_ROLL, CH_SCALE, CH_FACE_X, CH_FACE_ROLL, CH_FRONT_X, CH_FRONT_ROLL, CHANNELS };
#define HEADER 16
#define WEAR 6
#define KEY 10
#define NAME_SIZE (ROUTINE_NAME + 4)
#define NODE 16
#define BENDS 8       // straight pieces in a curve
#define FINE 8.0f   // positions, sizes and angles are in eighths

static unsigned u16(const uint8_t *p) { return p[0] | p[1] << 8; }
static int i16(const uint8_t *p) { return (int16_t)u16(p); }
static uint32_t u32(const uint8_t *p) { return u16(p) | (uint32_t)u16(p + 2) << 16; }
static const uint8_t *node(const routine_t *r, unsigned i) { return r->nodes + NODE * i; }
static uint32_t ms_of(const routine_t *r, unsigned i) { return u32(node(r, i) + 4); }
static float param(const uint8_t *q, int i) { return i16(q + 8 + 2 * i) / FINE; }

typedef struct { uint8_t depth, shapes, motion; uint16_t work; } info_t;

static unsigned root(const routine_t *r, int i);
static const char *check(const routine_t *r, unsigned i, info_t *info) {
    const uint8_t *q = node(r, i);
    unsigned op = q[0], arg = q[1], a = u16(q + 2), b = u16(q + 8);
    uint32_t ms = u32(q + 4);
    unsigned depth = 1, work = 1, shapes = 0;
    bool motion = false;
    if (op >= OPS) return "operation";
    if (!ms || ms > ROUTINE_MAX_MS) return "duration";
    if (op == ELLIPSE || op == RECT) {
        if (a >= (unsigned)r->n_colors) return "colour";
        if (i16(q + 12) < 0 || i16(q + 14) < 0) return "size";
        for (int k = 0; k < 4; k++) if (i16(q + 8 + 2 * k) > 4096 || i16(q + 8 + 2 * k) < -4096) return "position";
        shapes = 1;
    } else if (op == VALUE) {
        if (arg > 1) return "easing";
        motion = true;
    } else if (op == KEYED || op == CURVE) {   // arg: 0 ellipse, 1 rect, or half the curve's thickness; b: its first key; p2: how many
        unsigned n = u16(q + 10);
        if (a >= (unsigned)r->n_colors || (op == KEYED && arg > 1) || !n || b + n > (unsigned)r->n_keys) return "keys";
        for (unsigned k = 0; k < n; k++) {
            const uint8_t *y = r->keys + KEY * (b + k);
            if (k ? u16(y) <= u16(y - KEY) : u16(y)) return "key time";
            if (u16(y) >= ms) return "key time";
            for (int j = 0; j < 4; j++) if (i16(y + 2 + 2 * j) > 4096 || i16(y + 2 + 2 * j) < (j < 2 || (op == CURVE && j == 3) ? -4096 : 0)) return "key";
        }
        shapes = op == CURVE ? BENDS : 1;
    } else if (op == MOUNT || op == HEAD) {
    } else if (op == MORPH) {
        if (a >= i || info[a].motion || ms != ms_of(r, a)) return "child";
        depth = 1 + info[a].depth; work = 1 + info[a].work; shapes = info[a].shapes;
    } else if (op >= SEQUENCE) {
        if (a >= i || b >= i) return "child";
        info_t l = info[a], h = info[b];
        uint32_t da = ms_of(r, a), db = ms_of(r, b);
        depth = 1 + (l.depth > h.depth ? l.depth : h.depth);
        if (op == SEQUENCE) {
            if (l.motion != h.motion || ms != da + db) return "sequence";
            motion = l.motion;
            work = 1 + (l.work > h.work ? l.work : h.work);
            shapes = l.shapes > h.shapes ? l.shapes : h.shapes;
        } else {   // both at once, each starting over when it ends
            if (op != APPLY ? l.motion || h.motion : !l.motion || h.motion || arg >= CHANNELS) return "group";
            if (ms % da || ms % db) return "loop";
            work = 1 + l.work + h.work;
            shapes = l.shapes + h.shapes + (op == CLIP);
        }
    }
    if (depth > ROUTINE_DEPTH || work > ROUTINE_WORK || shapes > ROUTINE_SHAPES) return "budget";
    info[i] = (info_t){depth, shapes, motion, work};
    return NULL;
}

const char *routine_open(routine_t *r, const uint8_t *data, size_t len) {
    memset(r, 0, sizeof(*r));
    if (len < HEADER || memcmp(data, "SGV1\xff\x05", 6)) return "not a pack";
    int names = u16(data + 6), wear = u16(data + 8), colors = u16(data + 10), nodes = u16(data + 12), keys = u16(data + 14);
    if (!names || !nodes || nodes > ROUTINE_NODES || colors > ROUTINE_COLORS || keys > ROUTINE_KEYS) return "counts";
    if (len != (size_t)HEADER + names * NAME_SIZE + wear * WEAR + colors * 2 + (size_t)nodes * NODE + (size_t)keys * KEY) return "length";
    routine_t t = {.names = data + HEADER, .n_names = names, .n_wear = wear, .n_colors = colors, .n_nodes = nodes, .n_keys = keys};
    t.wear = t.names + names * NAME_SIZE;
    t.colors = t.wear + wear * WEAR;
    t.nodes = t.colors + colors * 2;
    t.keys = t.nodes + (size_t)nodes * NODE;
    info_t *info = heap_caps_malloc(nodes * sizeof(info_t), MALLOC_CAP_SPIRAM);
    if (!info) return "memory";
    const char *why = NULL;
    for (int i = 0; i < nodes && !why; i++) why = check(&t, i, info);
    for (int i = 0; i < names && !why; i++) {
        const uint8_t *n = t.names + i * NAME_SIZE;
        if (!n[0] || n[ROUTINE_NAME - 1] || u16(n + ROUTINE_NAME) >= (unsigned)nodes || info[u16(n + ROUTINE_NAME)].motion || (u16(n + ROUTINE_NAME + 2) & 0x7fff) < 2) why = "name";
    }
    for (int i = 0; i < wear && !why; i++) {   // it stands still: one more thing to draw, nothing more to compute
        unsigned n = u16(t.wear + i * WEAR), d = n < (unsigned)names ? root(&t, n) : 0;
        if (n >= (unsigned)names || info[d].shapes > ROUTINE_WEAR_SHAPES || ms_of(&t, d) != 1) why = "to wear";
    }
    heap_caps_free(info);
    if (!why) *r = t;
    return why;
}

const char *routine_name(const routine_t *r, int i) { return (const char *)r->names + i * NAME_SIZE; }
static unsigned root(const routine_t *r, int i) { return u16(r->names + i * NAME_SIZE + ROUTINE_NAME); }
bool routine_listed(const routine_t *r, int i) { return u16(r->names + i * NAME_SIZE + ROUTINE_NAME + 2) & 1; }
bool routine_bare(const routine_t *r, int i) { return u16(r->names + i * NAME_SIZE + ROUTINE_NAME + 2) & 0x8000; }
uint32_t routine_ms(const routine_t *r, int i) { return ((u16(r->names + i * NAME_SIZE + ROUTINE_NAME + 2) & 0x7fff) >> 1) * 10; }
int routine_find(const routine_t *r, const char *name) {
    for (int i = 0; i < r->n_names; i++) if (!strcmp(routine_name(r, i), name)) return i;
    return -1;
}
int routine_wear(const routine_t *r, int i, int *from, int *to) {
    if (i < 0 || i >= r->n_wear) return -1;
    const uint8_t *p = r->wear + i * WEAR;
    *from = u16(p + 2); *to = u16(p + 4);
    return u16(p);
}

uint16_t routine_mix(uint16_t a, uint16_t b, float t) {
    int k = t <= 0 ? 0 : t >= 1 ? 32 : (int)(t * 32 + 0.5f);
    uint32_t x = (a | (uint32_t)a << 16) & 0x07e0f81f, y = (b | (uint32_t)b << 16) & 0x07e0f81f;   // the three parts, apart
    x = ((x * (32 - k) + y * k) >> 5) & 0x07e0f81f;
    return (uint16_t)(x | x >> 16);
}

// ---------------------------------------------------------------- evaluation
typedef struct { float x, y, cs, sn, scale; } place_t;
typedef struct {
    const routine_t *r; const routine_pose_t *pose; const routine_mount_t *mounts; int n_mounts;
    routine_shape_t *out; int n, max;
    bool mounted, morph;
    uint8_t alpha;
    int worn, before;         // what it wears, or -1; the shape it goes in front of: the first of the eyes
    float tilt_cs, tilt_sn;   // the head's in the face just drawn
    bool head, bare;          // that face said where; it wears nothing there
} eval_t;

static void emit(eval_t *e, const place_t *at, routine_kind_t kind, float x, float y, float rx, float ry, float corner, unsigned color) {
    if (e->n >= e->max) return;
    x *= at->scale; y *= at->scale;
    routine_shape_t s = {.x = at->x + x * at->cs - y * at->sn, .y = at->y + x * at->sn + y * at->cs,
                         .rx = rx * at->scale, .ry = ry * at->scale, .cs = at->cs, .sn = at->sn, .corner = corner * at->scale,
                         .color = u16(e->r->colors + 2 * color), .kind = kind, .alpha = e->alpha, .moves = e->morph};
    if (e->morph || (s.rx > 0.05f && s.ry > 0.05f)) e->out[e->n++] = s;
}

static place_t rolled(const place_t *at, float degrees) {
    float r = degrees * 0.01745329f, cs = cosf(r), sn = sinf(r);
    place_t p = *at;
    p.cs = at->cs * cs - at->sn * sn;
    p.sn = at->sn * cs + at->cs * sn;
    return p;
}

// A line of the same thickness all along, w to both sides of x, y and bent h down in the middle.
static void curve(eval_t *e, const place_t *at, float x, float y, float w, float h, float thick, unsigned color) {
    if (thick > w) thick = w;
    for (int i = 0; i < BENDS; i++) {
        float u = 2.0f * i / BENDS - 1, v = u + 2.0f / BENDS, dx = w * (v - u), dy = h * (u * u - v * v), len = sqrtf(dx * dx + dy * dy);
        float mx = (x + w * (u + v) / 2) * at->scale, my = (y + h * (1 - (u * u + v * v) / 2)) * at->scale;
        place_t p = rolled(at, atan2f(dy, dx) * 57.29578f);
        p.x += mx * at->cs - my * at->sn;
        p.y += mx * at->sn + my * at->cs;
        emit(e, &p, SHAPE_RECT, 0, 0, w > 0 ? len / 2 + thick : 0, thick, thick, color);
    }
}

// The marked parts of the face it leaves (from..mid) and of the one it turns into (mid..e->n) become one, on its way.
static void blend(eval_t *e, int from, int mid, float t) {
    int a = from, b = mid, n = 0, na = 0;
    while (a < mid && !e->out[a].moves) a++;
    while (b < e->n && !e->out[b].moves) b++;
    while (b + n < e->n && e->out[b + n].moves) n++;
    while (a + na < mid && e->out[a + na].moves) na++;
    if (n != na) return;
    for (int i = 0; i < n; i++) if (e->out[a + i].kind != e->out[b + i].kind) return;
    for (int i = 0; i < n; i++) {
        routine_shape_t *p = &e->out[a + i], *q = &e->out[b + i];
#define TO(f) q->f = p->f + (q->f - p->f) * t
        if (q->rx <= 0.05f || q->ry <= 0.05f) {   // it goes: first it gets flat where it is, like a blink
            uint16_t c = q->color;
            *q = *p; q->color = c; q->ry *= t < 0.5f ? 1 - 2 * t : 0;
        } else if (p->rx <= 0.05f || p->ry <= 0.05f) q->ry *= t > 0.5f ? 2 * t - 1 : 0;   // new: then it opens where it will be
        else { TO(x); TO(y); TO(cs); TO(sn); TO(rx); TO(ry); TO(corner); }
        float l = sqrtf(q->cs * q->cs + q->sn * q->sn);
        if (l > 0.01f) { q->cs /= l; q->sn /= l; }
        q->color = routine_mix(p->color, q->color, t);
        q->alpha = 255;
    }
    memmove(&e->out[a], &e->out[a + n], (e->n - a - n) * sizeof(e->out[0]));
    e->n -= n;
}

static float eval(eval_t *e, unsigned id, uint32_t t, const place_t *at);

// Something to wear, on the head at `at`, before shape `where` of the picture so far.
static void put_on(eval_t *e, const place_t *at, int where) {
    int n = e->n;
    eval(e, root(e->r, e->worn), 0, at);
    int added = e->n - n;
    routine_shape_t s;
    for (int i = 0; i < added && where < n; i++) {   // they were drawn last: each to its place
        s = e->out[n + i];
        memmove(&e->out[where + i + 1], &e->out[where + i], (n - where) * sizeof(s));
        e->out[where + i] = s;
    }
}

static float eval(eval_t *e, unsigned id, uint32_t t, const place_t *at) {
    const uint8_t *q = node(e->r, id);
    unsigned a = u16(q + 2), b = u16(q + 8);
    switch (q[0]) {
    case ELLIPSE: case RECT:
        emit(e, at, q[0] == RECT ? SHAPE_RECT : SHAPE_ELLIPSE, param(q, 0), param(q, 1), param(q, 2), param(q, 3), q[1] / FINE, a);
        return 0;
    case KEYED: case CURVE: {   // from each key to the next, and from the last back to the first
        const uint8_t *first = e->r->keys + KEY * b, *k = first, *end = first + KEY * u16(q + 10);
        while (k + KEY < end && u16(k + KEY) <= t) k += KEY;
        const uint8_t *next = k + KEY < end ? k + KEY : first;
        uint32_t t0 = u16(k), t1 = next == first ? u32(q + 4) : u16(next);
        float u = (float)(t - t0) / (t1 - t0), v[4];
        for (int j = 0; j < 4; j++) v[j] = (i16(k + 2 + 2 * j) + (i16(next + 2 + 2 * j) - i16(k + 2 + 2 * j)) * u) / FINE;
        if (q[0] == CURVE) curve(e, at, v[0], v[1], v[2], v[3], q[1] / FINE, a);
        else emit(e, at, q[1] ? SHAPE_RECT : SHAPE_ELLIPSE, v[0], v[1], v[2], v[3], 0, a);
        return 0;
    }
    case CLIP: {   // the first shape of a shows where b may; a clip inside a clip replaces it
        int n = e->n;
        eval(e, a, t % ms_of(e->r, a), at);
        if (e->n == n) return 0;   // nothing to look through
        e->n = n + 1;
        e->out[n].kind = e->out[n].kind == SHAPE_RECT ? SHAPE_CLIP_RECT : SHAPE_CLIP_ELLIPSE;
        eval(e, b, t % ms_of(e->r, b), at);
        if (e->n < e->max) e->out[e->n++] = (routine_shape_t){.kind = SHAPE_CLIP_OFF, .moves = e->morph};
        return 0;
    }
    case MORPH: {
        bool before = e->morph;
        e->morph = true;
        eval(e, a, t, at);
        e->morph = before;
        return 0;
    }
    case MOUNT: {
        if (e->mounted) return 0;   // one place for a face, and none inside a face
        e->mounted = true;
        int from = e->n, mid = from;
        float cs = 0, sn = 0, shown = 0, all = 0;   // the head's tilt and what it wears, between the two faces
        for (int i = 0; i < e->n_mounts; i++) {
            unsigned m = root(e->r, e->mounts[i].scene);
            mid = e->n;
            e->alpha = (uint8_t)(e->mounts[i].alpha * 255);
            if (!e->alpha) continue;
            e->head = e->bare = false; e->tilt_cs = at->cs; e->tilt_sn = at->sn;
            eval(e, m, e->mounts[i].ms % ms_of(e->r, m), at);
            if (!e->head) e->before = e->n;
            cs += e->tilt_cs * e->mounts[i].alpha; sn += e->tilt_sn * e->mounts[i].alpha;
            all += e->mounts[i].alpha;
            if (!e->bare) shown += e->mounts[i].alpha;
        }
        e->alpha = all > 0 ? (uint8_t)(shown / all * 255 + 0.5f) : 0;
        if (e->worn >= 0 && e->alpha) {
            place_t head = *at;
            float l = sqrtf(cs * cs + sn * sn);
            if (l > 0.01f) { head.cs = cs / l; head.sn = sn / l; }
            put_on(e, &head, e->before);
        }
        e->alpha = 255;
        if (e->n_mounts == 2) blend(e, from, mid, e->mounts[1].alpha);
        return 0;
    }
    case HEAD:   // 1: bare, for a face that brings a hat of its own. Only the tilt: he is a ball, and looks around inside it
        if (e->head) return 0;
        e->head = true; e->bare = q[1]; e->before = e->n;
        e->tilt_cs = at->cs; e->tilt_sn = at->sn;
        return 0;
    case VALUE: {
        float u = (float)t / u32(q + 4);
        if (q[1]) u = u * u * (3 - 2 * u);
        return param(q, 0) + (param(q, 1) - param(q, 0)) * u;
    }
    case SEQUENCE: {
        uint32_t d = ms_of(e->r, a);
        return t < d ? eval(e, a, t, at) : eval(e, b, t - d, at);
    }
    case PARALLEL:
        eval(e, a, t % ms_of(e->r, a), at);
        eval(e, b, t % ms_of(e->r, b), at);
        return 0;
    case APPLY: {
        float v = eval(e, a, t % ms_of(e->r, a), at), f = e->pose->facing;
        place_t p = *at;
        switch (q[1]) {
        case CH_FACE_X: v *= f; goto along;
        case CH_FRONT_X: v *= 1 - fabsf(f); goto along;
        case CH_X: along: p.x += v * p.scale * p.cs; p.y += v * p.scale * p.sn; break;
        case CH_Y: p.x -= v * p.scale * p.sn; p.y += v * p.scale * p.cs; break;
        case CH_SCALE: p.scale *= v <= 0 ? 0 : v >= 400 ? 4 : v / 100; break;
        case CH_FACE_ROLL: v *= f; goto turn;
        case CH_FRONT_ROLL: v *= 1 - fabsf(f); goto turn;
        default: turn: p = rolled(&p, v);
        }
        return eval(e, b, t % ms_of(e->r, b), &p);
    }
    }
    return 0;
}

int routine_eval(const routine_t *r, int i, uint32_t ms, const routine_pose_t *pose, const routine_mount_t *mounts, int n_mounts,
                 int worn, routine_shape_t *out, int max) {
    if (i < 0 || i >= r->n_names) return 0;
    eval_t e = {.r = r, .pose = pose, .mounts = mounts, .n_mounts = n_mounts, .out = out, .max = max, .alpha = 255, .worn = worn < r->n_names ? worn : -1};
    place_t at = {pose->x, pose->y, 1, 0, pose->scale};
    eval(&e, root(r, i), ms % ms_of(r, root(r, i)), &at);
    return e.n;
}

// ---------------------------------------------------------------- the picture
static void extent(const routine_shape_t *s, float *hw, float *hh) {
    *hw = fabsf(s->cs) * s->rx + fabsf(s->sn) * s->ry;
    *hh = fabsf(s->sn) * s->rx + fabsf(s->cs) * s->ry;
}

static routine_box_t bounds(const routine_shape_t *s) {
    float hw, hh;
    extent(s, &hw, &hh);
    return (routine_box_t){(int)floorf(s->x - hw), (int)floorf(s->y - hh), (int)ceilf(s->x + hw) + 1, (int)ceilf(s->y + hh) + 1};
}
static routine_box_t overlap(routine_box_t a, routine_box_t b) {
    if (b.x0 > a.x0) a.x0 = b.x0;
    if (b.y0 > a.y0) a.y0 = b.y0;
    if (b.x1 < a.x1) a.x1 = b.x1;
    if (b.y1 < a.y1) a.y1 = b.y1;
    return a;
}
static bool clips(const routine_shape_t *s) { return s->kind >= SHAPE_CLIP_ELLIPSE; }

// The box around shapes from..to of a picture, as far as their clips let them show.
static void around(const routine_shape_t *s, int from, int to, routine_box_t *all) {
    const routine_box_t open = {-10000, -10000, 10000, 10000};
    routine_box_t clip = open;
    for (int i = 0; i < to; i++) {
        routine_box_t b = s[i].kind == SHAPE_CLIP_OFF ? open : bounds(&s[i]);
        if (clips(&s[i])) clip = b;
        if (i < from || s[i].kind == SHAPE_CLIP_OFF) continue;
        b = overlap(b, clip);
        if (b.x1 <= b.x0 || b.y1 <= b.y0) continue;
        if (b.x0 < all->x0) all->x0 = b.x0;
        if (b.y0 < all->y0) all->y0 = b.y0;
        if (b.x1 > all->x1) all->x1 = b.x1;
        if (b.y1 > all->y1) all->y1 = b.y1;
    }
}

routine_box_t routine_changed(const routine_shape_t *a, int na, const routine_shape_t *b, int nb, int w, int h) {
    routine_box_t all = {10000, 10000, -10000, -10000};
    int from = 0;
    while (from < na && from < nb && !memcmp(&a[from], &b[from], sizeof(*a))) from++;
    while (na > from && nb > from && !memcmp(&a[na - 1], &b[nb - 1], sizeof(*a))) na--, nb--;
    if (na == nb) {   // the same shapes, some of them moved
        for (int i = from; i < na; i++) if (memcmp(&a[i], &b[i], sizeof(*a))) { around(a, i, i + 1, &all); around(b, i, i + 1, &all); }
    } else { around(a, from, na, &all); around(b, from, nb, &all); }
    all = overlap(all, (routine_box_t){0, 0, w, h});
    return all.x1 > all.x0 && all.y1 > all.y0 ? all : (routine_box_t){0, 0, 0, 0};
}

// Where the line y = v crosses the shapes, relative to their centre. False: it does not.
static bool span_ellipse(float rx, float ry, float cs, float sn, float v, float *lo, float *hi) {
    float a = cs * cs * ry * ry + sn * sn * rx * rx, b = v * cs * sn * (ry * ry - rx * rx);
    float c = v * v * (sn * sn * ry * ry + cs * cs * rx * rx) - rx * rx * ry * ry, d = b * b - a * c;
    if (d <= 0 || a <= 0) return false;
    d = sqrtf(d);
    *lo = (-b - d) / a;
    *hi = (-b + d) / a;
    return true;
}
static bool span_box(float rx, float ry, float cs, float sn, float v, float *lo, float *hi) {
    *lo = -1e6f; *hi = 1e6f;
    for (int k = 0; k < 2; k++) {   // |p x + q| <= r for both sides of the box
        float p = k ? -sn : cs, q = k ? v * cs : v * sn, r = k ? ry : rx;
        if (fabsf(p) < 1e-4f) { if (fabsf(q) > r) return false; continue; }
        float x0 = (-r - q) / p, x1 = (r - q) / p;
        if (x0 > x1) { float x = x0; x0 = x1; x1 = x; }
        if (x0 > *lo) *lo = x0;
        if (x1 < *hi) *hi = x1;
    }
    return *hi > *lo;
}
static bool span(const routine_shape_t *s, float v, float *lo, float *hi) {
    if (s->kind == SHAPE_ELLIPSE || s->kind == SHAPE_CLIP_ELLIPSE) return span_ellipse(s->rx, s->ry, s->cs, s->sn, v, lo, hi);
    float r = s->corner;
    if (r > s->rx) r = s->rx;
    if (r > s->ry) r = s->ry;
    if (r < 0.3f) return span_box(s->rx, s->ry, s->cs, s->sn, v, lo, hi);
    // A rounded box is convex, so its span is the widest of its parts': two boxes and four round corners.
    bool any = false;
    float l, h;
    *lo = 1e6f; *hi = -1e6f;
#define WIDEN(ok, dx) if (ok) { any = true; if (l + (dx) < *lo) *lo = l + (dx); if (h + (dx) > *hi) *hi = h + (dx); }
    WIDEN(span_box(s->rx - r, s->ry, s->cs, s->sn, v, &l, &h), 0)
    WIDEN(span_box(s->rx, s->ry - r, s->cs, s->sn, v, &l, &h), 0)
    for (int k = 0; k < 4; k++) {
        float cx = k & 1 ? s->rx - r : r - s->rx, cy = k & 2 ? s->ry - r : r - s->ry;
        float x = cx * s->cs - cy * s->sn, y = v - (cx * s->sn + cy * s->cs), d = r * r - y * y;
        if (d <= 0) continue;
        h = sqrtf(d); l = -h;
        WIDEN(true, x)
    }
    return any;
}

#define ROWS 4   // lines looked at in each row of pixels; across a line, the cover is exact

// Where one shape is in one row of pixels. False: it is not.
static bool find_row(routine_part_t *p, int y, const routine_box_t *box, const routine_shape_t *s, const routine_shape_t *clip) {
    float left = 1e6f, right = -1e6f, in0 = -1e6f, in1 = 1e6f;
    int hit = 0;
    for (int k = 0; k < ROWS; k++) {
        float l, h, at = y + (k + 0.5f) / ROWS;
        if (!span(s, at - s->y, &l, &h)) continue;
        l += s->x; h += s->x;
        if (clip) {
            float cl, ch;
            if (!span(clip, at - clip->y, &cl, &ch)) continue;
            if (cl + clip->x > l) l = cl + clip->x;
            if (ch + clip->x < h) h = ch + clip->x;
            if (h <= l) continue;
        }
        p->lo[hit] = l; p->hi[hit++] = h;
        if (l < left) left = l;
        if (h > right) right = h;
        if (l > in0) in0 = l;
        if (h < in1) in1 = h;
    }
    p->hit = hit;
    if (!hit || right <= box->x0 || left >= box->x1) return false;
    p->x0 = left < box->x0 ? box->x0 : (int)left;
    p->x1 = right >= box->x1 ? box->x1 : (int)ceilf(right);
    p->s0 = in0 < box->x0 ? box->x0 : (int)ceilf(in0);
    p->s1 = in1 >= box->x1 ? box->x1 : (int)floorf(in1);
    if (hit < ROWS || p->s1 <= p->s0 || s->alpha < 255) p->s0 = p->s1 = p->x1;
    return true;
}
static void run(uint16_t *row, int from, int to, uint16_t color) {
    if (from >= to) return;
    if (from & 1) row[from++] = color;
    uint32_t two = color | (uint32_t)color << 16;
    for (; from + 1 < to; from += 2) memcpy(&row[from], &two, 4);
    if (from < to) row[from] = color;
}
// The same, without what will be covered from hide0 to hide1 anyway.
static void run_seen(uint16_t *row, int from, int to, int hide0, int hide1, uint16_t color) {
    if (hide1 <= from || hide0 >= to) { run(row, from, to, color); return; }
    run(row, from, hide0, color);
    run(row, hide1, to, color);
}
static void edge(uint16_t *row, const routine_part_t *p, int from, int to, const routine_shape_t *s) {
    float part = s->alpha / 255.0f / ROWS;
    for (int x = from; x < to; x++) {
        float cover = 0;
        for (int k = 0; k < p->hit; k++) {
            float l = p->lo[k] > x ? p->lo[k] : x, h = p->hi[k] < x + 1 ? p->hi[k] : x + 1;
            if (h > l) cover += h - l;
        }
        if (cover > 0) row[x] = routine_mix(row[x], s->color, cover * part);
    }
}

// Row by row, all shapes in each, and hardly a pixel twice: the picture is in PSRAM, which is what takes the time.
void routine_fill(routine_canvas_t *c, routine_box_t box, uint16_t bg, const routine_shape_t *shapes, int n) {
    box = overlap(box, (routine_box_t){0, 0, c->w, c->h});
    const routine_shape_t *clip = NULL;
    routine_box_t inside = box;
    routine_part_t *first = c->parts, *end = first;
    for (int i = 0; i < n && end < first + c->n_parts; i++) {
        const routine_shape_t *s = &shapes[i];
        if (clips(s)) {
            clip = s->kind == SHAPE_CLIP_OFF ? NULL : s;
            inside = clip ? overlap(bounds(clip), box) : box;
            continue;
        }
        routine_box_t b = overlap(bounds(s), inside);
        if (b.x1 > b.x0 && b.y1 > b.y0) *end++ = (routine_part_t){.y0 = b.y0, .y1 = b.y1, .shape = i, .clip = clip ? clip - shapes : -1};
    }
    for (int y = box.y0; y < box.y1; y++) {
        int hide0 = 0, hide1 = 0, top = -1;   // the widest stretch one shape covers: nothing under it is drawn
        for (routine_part_t *p = first; p < end; p++) {
            p->hit = 0;
            if (y < p->y0 || y >= p->y1) continue;
            if (!find_row(p, y, &box, &shapes[p->shape], p->clip >= 0 ? &shapes[p->clip] : NULL)) { p->hit = 0; continue; }
            if (p->s1 - p->s0 > hide1 - hide0) { hide0 = p->s0; hide1 = p->s1; top = p - first; }
        }
        uint16_t *row = c->px + y * c->w;
        run_seen(row, box.x0, box.x1, hide0, hide1, bg);
        for (const routine_part_t *p = first; p < end; p++) {
            if (!p->hit) continue;
            const routine_shape_t *s = &shapes[p->shape];
            edge(row, p, p->x0, p->s0, s);
            if (p - first < top) run_seen(row, p->s0, p->s1, hide0, hide1, s->color); else run(row, p->s0, p->s1, s->color);
            edge(row, p, p->s1, p->x1, s);
        }
    }
}
