#include "web_auth.h"
#include <stdio.h>
#include <string.h>

static web_random_fn rnd;
static void (*lock_fn)(void), (*unlock_fn)(void);
static void u_end(void);
#define L() do { if (lock_fn) lock_fn(); } while (0)
#define U() do { if (unlock_fn) unlock_fn(); } while (0)
static struct {
    char code[7];
    uint32_t code_until, lockout_until, lockout_s, next_try;
    int wrong;
    char session[33], csrf[33];
    uint32_t session_seen;
} a;

static void hex(char *out, size_t bytes) {
    uint8_t b[32];
    rnd(b, bytes);
    for (size_t i = 0; i < bytes; i++) sprintf(out + 2 * i, "%02x", b[i]);
    memset(b, 0, sizeof(b));
}

// Compare without stopping at the first difference.
static bool same(const char *x, const char *y, size_t n) {
    unsigned char d = 0;
    for (size_t i = 0; i < n; i++) d |= (unsigned char)x[i] ^ (unsigned char)y[i];
    return d == 0;
}

void web_auth_init(web_random_fn random, void (*lock)(void), void (*unlock)(void)) {
    rnd = random; lock_fn = lock; unlock_fn = unlock;
    memset(&a, 0, sizeof(a));
}

static bool u_code_active(uint32_t now) { return a.code[0] && now < a.code_until; }

static void u_new_code(uint32_t now, char out[7]) {
    uint32_t r;
    rnd(&r, sizeof(r));
    unsigned v = (unsigned)(r % 1000000u);
    for (int i = 5; i >= 0; i--) { a.code[i] = (char)('0' + v % 10); v /= 10; }
    a.code[6] = 0;
    a.code_until = now + WEB_CODE_TTL_S;
    a.wrong = 0;
    a.lockout_until = a.next_try = 0;
    a.lockout_s = WEB_CODE_LOCKOUT_S;
    memcpy(out, a.code, 7);
}

static bool u_code(uint32_t now, char out[7]) {
    bool on = u_code_active(now);
    if (on) memcpy(out, a.code, 7);
    else out[0] = 0;
    return on;
}

static web_login_t u_login(const char *code, uint32_t now, uint32_t *wait_s) {
    if (wait_s) *wait_s = 0;
    if (!u_code_active(now)) return WEB_LOGIN_NO_CODE;
    if (now < a.lockout_until) { if (wait_s) *wait_s = a.lockout_until - now; return WEB_LOGIN_LOCKED; }
    if (now < a.next_try) return WEB_LOGIN_TOO_FAST;
    if (!code || strlen(code) != 6 || !same(code, a.code, 6)) {
        a.next_try = now + 1;
        if (++a.wrong >= WEB_CODE_TRIES) {
            a.wrong = 0;
            a.lockout_until = now + a.lockout_s;
            if (wait_s) *wait_s = a.lockout_s;
            a.lockout_s = a.lockout_s * 2 > WEB_CODE_LOCKOUT_MAX_S ? WEB_CODE_LOCKOUT_MAX_S : a.lockout_s * 2;
            return WEB_LOGIN_LOCKED;
        }
        return WEB_LOGIN_WRONG;
    }
    memset(a.code, 0, sizeof(a.code));   // one sign-in per code
    a.wrong = 0;
    a.lockout_until = a.next_try = 0;
    a.lockout_s = WEB_CODE_LOCKOUT_S;
    hex(a.session, 16);
    hex(a.csrf, 16);
    a.session_seen = now;
    return WEB_LOGIN_OK;
}

static void u_set_cookie(char *out, size_t size) {
    snprintf(out, size, WEB_COOKIE "=%s; Path=/; HttpOnly; SameSite=Strict", a.session);
}



static bool u_session_ok(const char *cookie, uint32_t now) {
    if (!a.session[0] || !cookie) return false;
    if (now - a.session_seen > WEB_SESSION_IDLE_S) { u_end(); return false; }   // the session only, not a code
    // Find "hp_session=" at the start or after "; ".
    const char *p = cookie;
    size_t kn = strlen(WEB_COOKIE);
    while ((p = strstr(p, WEB_COOKIE "="))) {
        if (p == cookie || p[-1] == ' ' || p[-1] == ';') {
            const char *v = p + kn + 1;
            size_t n = strcspn(v, "; ");
            if (n == 32 && same(v, a.session, 32)) { a.session_seen = now; return true; }
        }
        p += kn;
    }
    return false;
}

static bool u_csrf_ok(const char *token) {
    return a.csrf[0] && token && strlen(token) == 32 && same(token, a.csrf, 32);
}

static void u_end(void) {
    memset(a.session, 0, sizeof(a.session));
    memset(a.csrf, 0, sizeof(a.csrf));
}

static bool is_origin(const char *v, const char *host, bool prefix) {
    if (strncmp(v, "http://", 7)) return false;
    size_t n = strlen(host);
    if (strncmp(v + 7, host, n)) return false;
    char end = v[7 + n];
    return prefix ? (end == '/' || end == 0) : end == 0;
}

bool web_same_origin(const char *host, const char *origin, const char *referer) {
    if (!host || !host[0]) return false;
    if (origin && origin[0]) return is_origin(origin, host, false);
    if (referer && referer[0]) return is_origin(referer, host, true);
    return false;
}

bool web_host_ok(const char *host, const char *const *allowed, int n) {
    if (!host || !host[0]) return false;
    for (int i = 0; i < n; i++) {
        size_t k = strlen(allowed[i]);
        if (k && !strncmp(host, allowed[i], k) && (!host[k] || !strcmp(host + k, ":80"))) return true;
    }
    return false;
}

// Public: the same, under the caller's lock (the LVGL task shows codes, the web server checks them).
void web_auth_new_code(uint32_t now, char out[7]) { if (!rnd) { out[0] = 0; return; } L(); u_new_code(now, out); U(); }
bool web_auth_code(uint32_t now, char out[7]) { L(); bool r = u_code(now, out); U(); return r; }
web_login_t web_auth_login(const char *code, uint32_t now, uint32_t *wait_s) { L(); web_login_t r = u_login(code, now, wait_s); U(); return r; }
void web_auth_set_cookie(char *out, size_t size) { L(); u_set_cookie(out, size); U(); }
void web_auth_csrf(char out[33]) { L(); memcpy(out, a.csrf, 33); U(); }
bool web_auth_session_ok(const char *cookie, uint32_t now) { L(); bool r = u_session_ok(cookie, now); U(); return r; }
bool web_auth_csrf_ok(const char *token) { L(); bool r = u_csrf_ok(token); U(); return r; }
void web_auth_end(void) { L(); u_end(); U(); }
