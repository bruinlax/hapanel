// Pure string helpers for Home Assistant's sign-in (OAuth 2 authorization code flow, IndieAuth-style client ids).
// No ESP-IDF dependencies: unit-tested on the host (test/host).
//
// The flow (https://developers.home-assistant.io/docs/auth_api):
//   1. The browser goes to <ha>/auth/authorize?response_type=code&client_id=<device url>&redirect_uri=<device
//      url>/auth/callback&state=<random>.
//   2. After the person signs in, Home Assistant sends the browser to redirect_uri?code=...&state=....
//   3. The device POSTs grant_type=authorization_code&code=...&client_id=... to <ha>/auth/token and receives an
//      access token (valid 30 minutes) and a refresh token.
//   4. Later: grant_type=refresh_token&refresh_token=...&client_id=... gives a new access token.
// The client id is the device's own URL; Home Assistant accepts a redirect_uri on the same host and port.
#pragma once
#include <stdbool.h>
#include <stddef.h>

// Percent-encode everything except RFC 3986 unreserved characters. Returns false when it does not fit.
bool url_encode(const char *in, char *out, size_t size);
// Decode %XX and '+' (form encoding). Returns false on a malformed escape, a NUL byte, or overflow.
bool url_decode(const char *in, size_t len, char *out, size_t size);
// Find `name` in a query string (a=1&b=2, without '?') and decode its value.
bool query_param(const char *query, const char *name, char *out, size_t size);

// Clean up an address the person typed: trims spaces, requires http:// or https://, a host, an optional port and
// no user name/password, query or fragment; drops a trailing '/'. "homeassistant.local:8123" gets "http://".
bool ha_url_normalize(const char *in, char *out, size_t size);
// http://host:8123 -> ws://host:8123/api/websocket (https -> wss).
bool ha_ws_url(const char *base, char *out, size_t size);
// An absolute URL stays as it is; a path ("/api/tts_proxy/x.wav") is joined to base.
bool url_join(const char *base, const char *path_or_url, char *out, size_t size);
// True when url starts with base followed by '/' or the end (the same server).
bool url_same_origin(const char *base, const char *url);

bool oauth_authorize_url(const char *ha_base, const char *client_id, const char *redirect_uri, const char *state,
                         char *out, size_t size);
bool oauth_code_body(const char *code, const char *client_id, char *out, size_t size);
bool oauth_refresh_body(const char *refresh_token, const char *client_id, char *out, size_t size);
