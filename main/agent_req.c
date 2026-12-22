#include "agent_req.h"
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "json_depth.h"

// Copies a string member. A missing one is "". False when it is not a string, too long or has control characters.
static bool copy(const cJSON *v, char *out, size_t size, bool lines) {
    out[0] = 0;
    if (!v) return true;
    if (!cJSON_IsString(v) || strlen(v->valuestring) >= size) return false;
    for (const unsigned char *p = (const unsigned char *)v->valuestring; *p; p++)
        if ((*p < 0x20 && !(lines && (*p == '\n' || *p == '\t'))) || *p == 0x7f) return false;
    strcpy(out, v->valuestring);
    return true;
}

static bool text(const cJSON *o, const char *name, char *out, size_t size, bool lines) {
    return copy(cJSON_GetObjectItemCaseSensitive(o, name), out, size, lines);
}

static bool expires(const cJSON *o, int none, int *out) {
    const cJSON *x = cJSON_GetObjectItemCaseSensitive(o, "expires");
    *out = none;
    if (!x) return true;
    if (!cJSON_IsNumber(x) || !(x->valuedouble >= 0 && x->valuedouble <= AGENT_EXPIRES_MAX)) return false;
    *out = x->valueint;
    return true;
}

const char *agent_question_parse(const char *json, size_t len, agent_question_t *q) {
    memset(q, 0, sizeof(*q));
    cJSON *o = json_parse(json, len);
    const cJSON *all = cJSON_GetObjectItemCaseSensitive(o, "choices"), *c;
    const char *why = NULL;
    int n = cJSON_IsArray(all) ? cJSON_GetArraySize(all) : 0, i = 0;
    if (!cJSON_IsObject(o)) why = "bad-json";
    else if (!text(o, "from", q->from, sizeof(q->from), false)) why = "bad-from";
    else if (!text(o, "text", q->text, sizeof(q->text), false)) why = "bad-text";
    else if (!q->text[strspn(q->text, " ")]) why = "no-text";
    else if (n < 2 || n > AGENT_CHOICES_MAX) why = "bad-choices";
    else if (!expires(o, AGENT_ASK_EXPIRES_S, &q->expires)) why = "bad-expires";
    if (!why) cJSON_ArrayForEach(c, all) {
        if (!copy(c, q->choices[i], sizeof(q->choices[i]), false) || !q->choices[i][strspn(q->choices[i], " ")]) { why = "bad-choices"; break; }
        i++;
    }
    cJSON_Delete(o);
    if (why) { memset(q, 0, sizeof(*q)); return why; }
    q->count = n;
    if (!q->from[0]) snprintf(q->from, sizeof(q->from), "An agent");
    return NULL;
}

static bool whole(const cJSON *o, const char *name, int least, int most, int *out) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, name);
    if (!cJSON_IsNumber(v) || !(v->valuedouble >= least && v->valuedouble <= most) || v->valuedouble != v->valueint) return false;
    *out = v->valueint;
    return true;
}

const char *agent_look_parse(const char *json, size_t len, bool watch, agent_look_t *l) {
    memset(l, 0, sizeof(*l));
    cJSON *o = json_parse(json, len);
    char id[9];
    unsigned client = 0;
    const char *why = NULL;
    if (!cJSON_IsObject(o)) why = "bad-json";
    else if (!text(o, "from", l->from, sizeof(l->from), false)) why = "bad-from";
    else if (!text(o, "text", l->text, sizeof(l->text), false)) why = "bad-text";
    else if (!l->text[strspn(l->text, " ")]) why = "no-text";
    else if (!expires(o, AGENT_ASK_EXPIRES_S, &l->expires)) why = "bad-expires";
    else if (!text(o, "client", id, sizeof(id), false) || strspn(id, "0123456789abcdef") != strlen(id)) why = "bad-client";
    else if (watch && !whole(o, "minutes", 1, AGENT_WATCH_MAX_MIN, &l->minutes)) why = "bad-minutes";
    else if (watch && !whole(o, "every", AGENT_WATCH_EVERY_MIN_S, 60 * AGENT_WATCH_MAX_MIN, &l->every)) why = "bad-every";
    cJSON_Delete(o);
    if (why) { memset(l, 0, sizeof(*l)); return why; }
    if (id[0]) sscanf(id, "%x", &client);
    l->client = client;
    if (!l->from[0]) snprintf(l->from, sizeof(l->from), "An agent");
    return NULL;
}

const char *agent_req_parse(agent_req_kind_t kind, const char *json, size_t len, agent_req_t *r) {
    memset(r, 0, sizeof(*r));
    cJSON *o = json_parse(json, len);
    const char *why = NULL;
    if (!cJSON_IsObject(o)) why = "bad-json";
    else if (!text(o, "from", r->from, sizeof(r->from), false)) why = "bad-from";
    else if (!text(o, "title", r->title, sizeof(r->title), false)) why = "bad-title";
    else if (!text(o, "text", r->text, kind == AGENT_REQ_SAY ? AGENT_SAY_MAX + 1 : sizeof(r->text), true)) why = "bad-text";
    else if (kind != AGENT_REQ_LISTEN && !r->text[0]) why = "no-text";
    if (!why && kind == AGENT_REQ_SHOW) {
        const cJSON *s = cJSON_GetObjectItemCaseSensitive(o, "sound");
        const cJSON *u = cJSON_GetObjectItemCaseSensitive(o, "urgent");
        if (s && !cJSON_IsBool(s)) why = "bad-sound";
        else if (u && !cJSON_IsBool(u)) why = "bad-urgent";
        r->sound = cJSON_IsTrue(s);
        r->urgent = cJSON_IsTrue(u);
    }
    if (!why && kind == AGENT_REQ_LISTEN) {
        const cJSON *s = cJSON_GetObjectItemCaseSensitive(o, "seconds");
        if (s && (!cJSON_IsNumber(s) || s->valuedouble < 1 || s->valuedouble > AGENT_LISTEN_MAX_S)) why = "bad-seconds";
        else r->seconds = s ? s->valueint : AGENT_LISTEN_DEFAULT_S;
    }
    if (!why && kind != AGENT_REQ_SAY && !expires(o, 0, &r->expires)) why = "bad-expires";   // none, or 0: no limit
    if (!why && !r->from[0]) snprintf(r->from, sizeof(r->from), "An agent");
    cJSON_Delete(o);
    return why;
}

static const char *number(const char *s, uint32_t *v) {
    uint64_t n = 0;
    const char *p = s;
    while (*p >= '0' && *p <= '9' && p - s < 10) n = n * 10 + (uint64_t)(*p++ - '0');
    if (p == s || n > UINT32_MAX) return NULL;
    *v = (uint32_t)n;
    return p;
}

bool agent_two_numbers(const char *s, uint32_t *a, uint32_t *b) {
    const char *p = number(s, a);
    if (!p || *p != ' ') return false;
    p = number(p + 1, b);
    return p && !*p;
}

void agent_screen_text(const char *in, char *out, size_t size, bool lines) {
    static const struct { const char *from, *to; } swap[] = {
        {"\xE2\x80\x98", "'"}, {"\xE2\x80\x99", "'"}, {"\xE2\x80\x9C", "\""}, {"\xE2\x80\x9D", "\""}, {"\xE2\x80\x93", "-"},
        {"\xE2\x80\x94", "-"}, {"\xE2\x80\xA6", "..."}, {"\xC2\xA0", " "}, {"\xC2\xB0", "\xC2\xB0"}, {"\xE2\x80\xA2", "\xE2\x80\xA2"}};
    size_t n = 0;
    if (!size) return;
    for (const unsigned char *p = (const unsigned char *)in; *p;) {
        char one[2] = {0};
        const char *put = one;
        if (*p < 0x80) {
            if (*p == '\n' && lines) one[0] = '\n';
            else if (*p == '\n' || *p == '\t') one[0] = ' ';
            else if (*p >= 0x20 && *p != 0x7f) one[0] = (char)*p;   // the rest, "\r" included, is dropped
            p++;
        } else {
            size_t i = 0, count = sizeof(swap) / sizeof(swap[0]);
            while (i < count && strncmp((const char *)p, swap[i].from, strlen(swap[i].from))) i++;
            if (i < count) { put = swap[i].to; p += strlen(swap[i].from); }
            else {   // one "?" for a character of any length
                one[0] = '?';
                p++;
                while ((*p & 0xC0) == 0x80) p++;
            }
        }
        size_t len = strlen(put);
        if (n + len >= size) break;
        memcpy(out + n, put, len);
        n += len;
    }
    out[n] = 0;
}
