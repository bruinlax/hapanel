// Host tests for the review fixes: the websocket handler table's lifecycle, JSON nesting limits.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ha_ws_table.h"
#include "json_depth.h"
#include "ha_msg.h"
#include "dash_model.h"
#include "web_auth.h"
#include "timesub.h"

extern int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static int calls;
static void handler(const ha_msg_t *m, void *ctx) { (void)m; (void)ctx; calls++; }

// A module that, like the clock, subscribes again after every reconnect and never calls ha_ws_forget: the table
// must not fill up, because a lost connection empties it.
static void test_table_reconnects(void) {
    ws_table_t t; memset(&t, 0, sizeof(t));
    ws_slot_t gone[WS_TABLE_SLOTS];
    int id = 1, failed_adds = 0;
    for (int round = 0; round < 200; round++) {
        for (int k = 0; k < 5; k++) if (!ws_table_add(&t, id++, handler, NULL)) failed_adds++;   // five subscriptions
        int n = ws_table_take_all(&t, gone);   // the connection drops
        if (n != 5) failed_adds++;
        if (ws_table_count(&t) != 0) failed_adds++;
    }
    CHECK(failed_adds == 0);
    // Full table: the 49th add fails, nothing is overwritten; forgetting one frees one.
    for (int k = 0; k < WS_TABLE_SLOTS; k++) CHECK(ws_table_add(&t, 1000 + k, handler, NULL));
    CHECK(!ws_table_add(&t, 2000, handler, NULL));
    ws_table_remove(&t, 1000);
    CHECK(ws_table_add(&t, 2000, handler, NULL));
    ha_ws_handler_t fn; void *ctx;
    CHECK(ws_table_find(&t, 2000, &fn, &ctx) && fn == handler);
    CHECK(!ws_table_find(&t, 1000, &fn, &ctx));
    CHECK(!ws_table_find(&t, 0, &fn, &ctx));
    CHECK(!ws_table_add(&t, 0, handler, NULL));
}

static char *nested(int depth, const char *open, const char *close, const char *mid) {
    size_t n = strlen(open) * depth + strlen(close) * depth + strlen(mid) + 1;
    char *s = malloc(n), *p = s;
    if (!s) abort();
    for (int i = 0; i < depth; i++) p += sprintf(p, "%s", open);
    p += sprintf(p, "%s", mid);
    for (int i = 0; i < depth; i++) p += sprintf(p, "%s", close);
    return s;
}

static void test_json_depth(void) {
    CHECK(json_depth_ok("{\"a\":[1,{\"b\":2}]}", 17, 3));
    CHECK(!json_depth_ok("{\"a\":[1,{\"b\":2}]}", 17, 2));
    CHECK(json_depth_ok("{\"a\":\"[[[[[[[[\\\"[[[\"}", 21, 1));   // brackets in strings, escaped quotes
    char *deep = nested(100000, "[", "]", "1");
    CHECK(json_parse_str(deep) == NULL);
    free(deep);
    char *ok = nested(JSON_MAX_DEPTH, "[", "]", "1");
    cJSON *j = json_parse_str(ok);
    CHECK(j != NULL);
    cJSON_Delete(j); free(ok);
    // A hostile Home Assistant event: entity attributes nested 5000 deep. Refused, not parsed.
    char *attrs = nested(5000, "{\"x\":", "}", "1");
    char *msg = malloc(strlen(attrs) + 200);
    if (!msg) abort();
    sprintf(msg, "{\"id\":7,\"type\":\"event\",\"event\":{\"a\":{\"light.a\":{\"s\":\"on\",\"a\":%s}}}}", attrs);
    ha_msg_t m;
    CHECK(!ha_msg_parse(msg, strlen(msg), &m));
    free(attrs); free(msg);
    // F4: a raw NUL early in the message used to end the depth scan, while cJSON, given the length, read on.
    char *tail = nested(5000, "[", "]", "1");
    size_t tl = strlen(tail);
    char *bin = malloc(tl + 40);
    if (!bin) abort();
    memcpy(bin, "{\"id\":1,\"a\":\"x\0\",\"b\":", 21);   // {"id":1,"a":"x<NUL>","b":
    memcpy(bin + 21, tail, tl);
    memcpy(bin + 21 + tl, "}", 1);
    size_t bl = 22 + tl;
    CHECK(!json_depth_ok(bin, bl, JSON_MAX_DEPTH));
    CHECK(json_parse(bin, bl) == NULL);
    CHECK(!ha_msg_parse(bin, bl, &m));
    CHECK(!json_depth_ok("{\"a\":1}\0", 8, 4));   // any raw NUL inside the length
    CHECK(json_depth_ok("{\"a\":1}", 7, 4));
    free(tail); free(bin);
    // A dashboard configuration with cards nested deeper than the walker goes: no crash, the shallow entity found.
    char *cards = nested(30, "{\"type\":\"vertical-stack\",\"cards\":[", "]}", "{\"entity\":\"light.deep\"}");
    char *cfg = malloc(strlen(cards) + 100);
    if (!cfg) abort();
    sprintf(cfg, "{\"views\":[{\"cards\":[{\"entity\":\"light.top\"},%s]}]}", cards);
    cJSON *c = json_parse_str(cfg);
    CHECK(c == NULL);   // 2 + 30*2 + ... deeper than JSON_MAX_DEPTH: refused at parse
    cJSON_Delete(c);
    free(cards); free(cfg);
}

static int seen;
static void count(const char *id, void *ctx) { (void)id; (void)ctx; seen++; }

static void test_walk_depth(void) {
    char *cards = nested(12, "{\"type\":\"vertical-stack\",\"cards\":[", "]}", "{\"entity\":\"light.deep\"}");
    char *cfg = malloc(strlen(cards) + 100);
    if (!cfg) abort();
    sprintf(cfg, "{\"views\":[{\"cards\":[{\"entity\":\"light.top\"},%s]}]}", cards);
    cJSON *c = json_parse_str(cfg);
    CHECK(c != NULL);
    seen = 0;
    dash_entities(c, count, NULL);
    CHECK(seen == 1);   // light.top; light.deep is below the walker's limit
    cJSON_Delete(c);
    free(cards); free(cfg);
}

static void test_escape(void) {
    char out[64];
    json_escape(out, sizeof(out), "a \"quoted\" \\ back\nslash\x01");
    CHECK(!strcmp(out, "a \\\"quoted\\\" \\\\ back\\nslash\\u0001"));
    char doc[160];
    snprintf(doc, sizeof(doc), "{\"problem\":\"%s\"}", out);
    cJSON *j = json_parse_str(doc);
    CHECK(j && !strcmp(cJSON_GetObjectItem(j, "problem")->valuestring, "a \"quoted\" \\ back\nslash\x01"));
    cJSON_Delete(j);
    char small[6];
    json_escape(small, sizeof(small), "ab\"cd");   // never cuts an escape in half
    CHECK(!strcmp(small, "ab\\\"c"));
    json_escape(small, sizeof(small), NULL);
    CHECK(!strcmp(small, ""));
}

static unsigned seed = 1;
static void fake_random(void *buf, size_t len) { for (size_t i = 0; i < len; i++) { seed = seed * 1103515245u + 12345u; ((unsigned char *)buf)[i] = (unsigned char)(seed >> 16); } }

static web_login_t login(const char *code, uint32_t now) { return web_auth_login(code, now, NULL); }

static void test_web_auth(void) {
    web_auth_init(fake_random, NULL, NULL);
    char code[7], cookie[120], csrf[33], header[200], again[7], wrong[12];
    // F1: no code exists until someone asks in person, and none is made by looking.
    CHECK(login("123456", 100) == WEB_LOGIN_NO_CODE);
    CHECK(!web_auth_code(100, code) && code[0] == 0);
    CHECK(!web_auth_code(100000, code));                                   // not on a timer either
    web_auth_new_code(100, code);
    CHECK(strlen(code) == 6);
    CHECK(web_auth_code(200, again) && !strcmp(code, again));            // the same code while it is valid
    CHECK(!web_auth_session_ok("hp_session=", 200));
    snprintf(wrong, sizeof(wrong), "%06d", (atoi(code) + 1) % 1000000);
    CHECK(login(wrong, 200) == WEB_LOGIN_WRONG);
    CHECK(login("12345", 200) == WEB_LOGIN_TOO_FAST);                   // F2: a second between wrong tries, not counted
    CHECK(login(code, 200) == WEB_LOGIN_TOO_FAST);
    CHECK(login(code, 201) == WEB_LOGIN_OK);
    CHECK(login(code, 202) == WEB_LOGIN_NO_CODE);                       // one sign-in per code
    CHECK(!web_auth_code(202, again));
    web_auth_set_cookie(cookie, sizeof(cookie));
    CHECK(strstr(cookie, "HttpOnly") && strstr(cookie, "SameSite=Strict") && strstr(cookie, "Path=/"));
    char value[40]; sscanf(cookie, "hp_session=%32[0-9a-f]", value);
    CHECK(strlen(value) == 32);
    snprintf(header, sizeof(header), "theme=dark; hp_session=%s; x=1", value);
    CHECK(web_auth_session_ok(header, 300));
    snprintf(header, sizeof(header), "xhp_session=%s", value);
    CHECK(!web_auth_session_ok(header, 300));                            // only the cookie of that name
    char keep = value[0];
    value[0] = keep == 'a' ? 'b' : 'a';
    snprintf(header, sizeof(header), "hp_session=%s", value);
    CHECK(!web_auth_session_ok(header, 300));
    web_auth_csrf(csrf);
    CHECK(strlen(csrf) == 32 && web_auth_csrf_ok(csrf) && !web_auth_csrf_ok("") && !web_auth_csrf_ok(NULL));
    char bad[33]; memcpy(bad, csrf, 33); bad[5] = bad[5] == '0' ? '1' : '0';
    CHECK(!web_auth_csrf_ok(bad));
    // Idle for 30 minutes: the session ends. F10: a code showing meanwhile stays.
    value[0] = keep;
    snprintf(header, sizeof(header), "hp_session=%s", value);
    CHECK(web_auth_session_ok(header, 300 + WEB_SESSION_IDLE_S));
    web_auth_new_code(300 + 2 * WEB_SESSION_IDLE_S, code);
    CHECK(!web_auth_session_ok(header, 301 + 2 * WEB_SESSION_IDLE_S));
    CHECK(!web_auth_csrf_ok(csrf));
    CHECK(web_auth_code(302 + 2 * WEB_SESSION_IDLE_S, again) && !strcmp(again, code));
    web_auth_end();                                                      // signing out leaves it too
    CHECK(web_auth_code(303 + 2 * WEB_SESSION_IDLE_S, again) && !strcmp(again, code));
    // A code expires after 10 minutes.
    web_auth_new_code(5000, code);
    CHECK(login(code, 5000 + WEB_CODE_TTL_S) == WEB_LOGIN_NO_CODE);
    // Five wrong tries lock guessing out for 60 s, then 120, 240... (to an hour at most); the right code waits too.
    web_auth_new_code(9000, code);
    uint32_t t = 9000, wait = 0, expect = WEB_CODE_LOCKOUT_S;
    int guesses = 0, rounds = 0;
    while (t + WEB_CODE_TRIES < 9000 + WEB_CODE_TTL_S) {
        web_login_t r = WEB_LOGIN_WRONG;
        for (int i = 0; i < WEB_CODE_TRIES; i++) {
            snprintf(wrong, sizeof(wrong), "%06d", (atoi(code) + 1 + guesses++) % 1000000);
            r = web_auth_login(wrong, t++, &wait);
        }
        CHECK(r == WEB_LOGIN_LOCKED && wait == expect);
        CHECK(login(code, t) == WEB_LOGIN_LOCKED);
        t += wait;
        expect = expect * 2 > WEB_CODE_LOCKOUT_MAX_S ? WEB_CODE_LOCKOUT_MAX_S : expect * 2;
        rounds++;
    }
    CHECK(rounds == 4 && guesses == 20);   // at most 20 guesses at one code in its 10 minutes
    // A touch on the panel: a usable code at once, the lockout and its doubling gone.
    web_auth_new_code(t, code);
    CHECK(login(code, t) == WEB_LOGIN_OK);
    web_auth_new_code(t, code);
    for (int i = 0; i < WEB_CODE_TRIES; i++) { snprintf(wrong, sizeof(wrong), "%06d", (atoi(code) + 1 + i) % 1000000); web_auth_login(wrong, t + 1 + i, &wait); }
    CHECK(wait == WEB_CODE_LOCKOUT_S);
    // Without a new code the code survives the guesses (until its 10 minutes end).
    web_auth_new_code(20000, code);
    for (int i = 0; i < WEB_CODE_TRIES; i++) { snprintf(wrong, sizeof(wrong), "%06d", (atoi(code) + 1 + i) % 1000000); login(wrong, 20000 + i); }
    CHECK(login(code, 20010) == WEB_LOGIN_LOCKED);
    CHECK(login(code, 20004 + WEB_CODE_LOCKOUT_S) == WEB_LOGIN_OK);
    // Same origin.
    CHECK(web_same_origin("192.168.4.1", "http://192.168.4.1", NULL));
    CHECK(web_same_origin("10.0.0.5:8080", NULL, "http://10.0.0.5:8080/"));
    CHECK(!web_same_origin("10.0.0.5", "http://10.0.0.5.evil.example", NULL));
    CHECK(!web_same_origin("10.0.0.5", "http://evil.example", "http://10.0.0.5/"));   // Origin wins
    CHECK(!web_same_origin("10.0.0.5", "null", NULL));
    CHECK(!web_same_origin("10.0.0.5", NULL, "http://10.0.0.5.evil/"));
    CHECK(!web_same_origin("10.0.0.5", NULL, NULL));
    CHECK(!web_same_origin("", "http://", NULL));
    // F1: the Host must be one of the panel's own addresses (DNS rebinding sends the attacker's name).
    const char *mine[] = {"10.0.0.5", "192.168.4.1"};
    CHECK(web_host_ok("10.0.0.5", mine, 2) && web_host_ok("10.0.0.5:80", mine, 2) && web_host_ok("192.168.4.1", mine, 2));
    CHECK(!web_host_ok("evil.example", mine, 2) && !web_host_ok("10.0.0.50", mine, 2) && !web_host_ok("10.0.0.5:8080", mine, 2));
    CHECK(!web_host_ok("10.0.0.5.evil.example", mine, 2) && !web_host_ok("", mine, 2) && !web_host_ok(NULL, mine, 2));
    CHECK(!web_host_ok("10.0.0.5", mine, 0));
}

// F3: a Home Assistant that refuses the clock's subscription every time. Before: the refused id was never forgotten
// and a retry came every 2 s, so the 48 handler slots filled in about 90 s. Now: forgotten, and backing off.
static ws_table_t fake_table;
static int fake_next = 1, fake_subscribes;
static int fake_subscribe(void *ctx) {
    (void)ctx;
    fake_subscribes++;
    int id = fake_next++;
    if (!ws_table_add(&fake_table, id, handler, NULL)) return 0;
    timesub_failed((timesub_t *)ctx, id, false);   // the refusal arrives before subscribe even returns
    return id;
}
static void fake_forget(int id, void *ctx) { (void)ctx; ws_table_remove(&fake_table, id); }
static int good_subscribe(void *ctx) { (void)ctx; int id = fake_next++; return ws_table_add(&fake_table, id, handler, NULL) ? id : 0; }

static void test_timesub(void) {
    memset(&fake_table, 0, sizeof(fake_table));
    timesub_t t; memset(&t, 0, sizeof(t));
    t.subscribe = fake_subscribe; t.forget = fake_forget; t.ctx = &t;
    int64_t now = 0;
    for (int s = 0; s < 24 * 3600; s++, now += 1000000) {   // a day, ticking every second
        timesub_tick(&t, now, true);
        if (ws_table_count(&fake_table) > 1) break;
    }
    CHECK(ws_table_count(&fake_table) <= 1);
    CHECK(fake_subscribes < 24 * 3600 / TIMESUB_MAX_S + 20);   // backed off to once in 5 minutes
    // A subscription that works, then a lost link: subscribed again as soon as the link is back, no waiting.
    timesub_t u; memset(&u, 0, sizeof(u));
    u.subscribe = good_subscribe; u.forget = fake_forget; u.ctx = &u;
    memset(&fake_table, 0, sizeof(fake_table));
    timesub_tick(&u, 0, false);
    CHECK(u.id == 0);                                      // no link, no try
    timesub_tick(&u, 1000000, true);
    int first = u.id;
    CHECK(first && ws_table_count(&fake_table) == 1);
    timesub_ok(&u);
    ws_slot_t gone[WS_TABLE_SLOTS];
    ws_table_take_all(&fake_table, gone);                  // the link drops: every handler gets an error event
    timesub_failed(&u, first, true);
    timesub_tick(&u, 2000000, false);
    CHECK(u.id == 0);
    timesub_tick(&u, 2000001, true);
    CHECK(u.id && u.id != first && ws_table_count(&fake_table) == 1);
}

void test_safety(void) {
    test_timesub();
    test_escape();
    test_web_auth();
    test_table_reconnects();
    test_json_depth();
    test_walk_depth();
}
