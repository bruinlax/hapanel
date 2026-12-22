// Small blocking HTTP requests to Home Assistant (esp_http_client). HTTPS uses the built-in certificate bundle.
#pragma once
#include <stddef.h>

// POST body (content_type) to url; bearer may be NULL. The reply body goes to resp (NUL-terminated, cut to fit).
// Returns the HTTP status, or -1 when there was no reply.
int http_post(const char *url, const char *content_type, const char *body, const char *bearer, char *resp,
              size_t resp_size);
// GET url with an optional bearer token; the body is discarded. Returns the HTTP status, or -1.
int http_get_status(const char *url, const char *bearer);
// Any request with a binary-safe body (body may be NULL). The reply goes to a buffer in PSRAM that grows up to cap
// bytes (NUL-terminated): *resp, free it with free(). Returns the HTTP status, or -1 when there was no reply.
int http_request(const char *method, const char *url, const char *content_type, const void *body, size_t len,
                 const char *bearer, int timeout_ms, char **resp, size_t *resp_len, size_t cap);
