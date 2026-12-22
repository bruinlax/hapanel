// Home Assistant sign-in (OAuth 2 authorization code flow, see oauth.h) and access tokens.
// The refresh token and the client id are stored in NVS; access tokens live only in RAM. Nothing here is logged.
#pragma once
#include <stdbool.h>
#include <stddef.h>

void ha_auth_init(void);
bool ha_auth_configured(void);                       // a stored sign-in exists
bool ha_auth_base(char *out, size_t size);           // the Home Assistant address, e.g. http://homeassistant.local:8123
// Start a sign-in: ha_typed is the Home Assistant address the panel uses; signin_typed (may be empty) is a different
// address for the phone's browser, for set-ups whose sign-in page lives elsewhere (an https address behind a proxy,
// a custom sign-in integration). device_base is the device's own URL as the browser reached it
// (http://192.168.1.50). Writes the URL to send the browser to. Returns false with *why set on bad input.
bool ha_auth_begin(const char *ha_typed, const char *signin_typed, const char *device_base, char *authorize_url,
                   size_t size, const char **why);
// The advanced route: a long-lived access token made in the Home Assistant profile. It is checked against
// <address>/api/, then stored (NVS) and used as is. Returns false with *why set.
bool ha_auth_set_token(const char *ha_typed, const char *token, const char **why);
// The browser came back with code and state: exchange them. Returns false with *why set.
bool ha_auth_finish(const char *code, const char *state, const char **why);
// A valid access token (refreshed when it is about to expire). False when signed out or unreachable.
bool ha_auth_token(char *out, size_t size);
void ha_auth_token_rejected(void);                   // the websocket said auth_invalid: refresh next time
void ha_auth_sign_out(void);
