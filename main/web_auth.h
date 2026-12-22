// Who may use the setup web page. Nothing but "enter the code shown on the panel" is served until the visitor enters
// a six-digit code that the touchscreen shows. A code is made only when someone asks for one in person: a touch on
// "Show code" (the first-run screen, Settings > Set up from a phone) or WEBCODE on the USB console. Never on a timer.
// A code is valid for 10 minutes and for one sign-in. Five wrong tries lock guessing out for a minute, then two, four
// and so on up to an hour; the code itself stays valid, so guesses from the network cannot take it from its owner.
// One wrong try a second at most. A new code (a touch) ends any lockout.
// A correct code opens one session, held in RAM only: a random cookie value plus a random form token (CSRF) that
// every POST must carry. One session at a time; it ends after 30 minutes without use, on a new sign-in, a sign-out
// or a restart. Ending a session never ends a code that is showing.
// Pure (time and randomness come from the caller): host-tested.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WEB_CODE_TTL_S 600
#define WEB_CODE_TRIES 5
#define WEB_CODE_LOCKOUT_S 60      // the first lockout; each next one doubles
#define WEB_CODE_LOCKOUT_MAX_S 3600
#define WEB_SESSION_IDLE_S 1800
#define WEB_COOKIE "hp_session"

typedef void (*web_random_fn)(void *buf, size_t len);
typedef enum { WEB_LOGIN_OK, WEB_LOGIN_WRONG, WEB_LOGIN_NO_CODE, WEB_LOGIN_LOCKED, WEB_LOGIN_TOO_FAST } web_login_t;

void web_auth_init(web_random_fn random, void (*lock)(void), void (*unlock)(void));   // lock may be NULL
void web_auth_new_code(uint32_t now, char out[7]);               // a touch on the panel: a fresh code, no lockout
bool web_auth_code(uint32_t now, char out[7]);                   // the code showing now, if any (never makes one)
// OK opens the session (and ends the code). LOCKED: too many wrong tries, wait (*wait_s) or make a new code.
// TOO_FAST: within a second of a wrong try; not counted.
web_login_t web_auth_login(const char *code, uint32_t now, uint32_t *wait_s);
// The cookie header value to send after a successful login: "hp_session=...; Path=/; HttpOnly; SameSite=Strict".
void web_auth_set_cookie(char *out, size_t size);
void web_auth_csrf(char out[33]);                                // the form token of the open session
bool web_auth_session_ok(const char *cookie_header, uint32_t now);   // and refreshes the idle timer
bool web_auth_csrf_ok(const char *token);
void web_auth_end(void);                                         // ends the session (not a code)
// Same-origin check for a POST: Origin (or, without one, Referer) must be http://<Host>. Both missing: refused.
bool web_same_origin(const char *host, const char *origin, const char *referer);
// The Host header must name the panel itself: one of its addresses (allowed, n of them), optionally with ":80".
// Anything else (a name that points at the panel, DNS rebinding) is refused.
bool web_host_ok(const char *host, const char *const *allowed, int n);
