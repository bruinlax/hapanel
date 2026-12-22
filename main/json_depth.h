// Parse JSON from outside the panel (Home Assistant, OpenAI, a sign-in server) without trusting its shape: cJSON
// parses, copies and frees recursively, so one message nested a thousand levels deep would overflow a task's stack.
// Text nested deeper than JSON_MAX_DEPTH is refused before cJSON sees it. Pure: host-tested.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"

#define JSON_MAX_DEPTH 32

bool json_depth_ok(const char *text, size_t len, int max_depth);   // brackets outside strings, at most max_depth deep
cJSON *json_parse(const char *text, size_t len);                    // NULL when too deep or not JSON
cJSON *json_parse_str(const char *text);                            // the same for a C string (NULL-safe)
// in as the inside of a JSON string ("" for NULL), cut to fit size; returns the length written.
size_t json_escape(char *out, size_t size, const char *in);
