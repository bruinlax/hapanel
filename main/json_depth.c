#include "json_depth.h"
#include <stdio.h>
#include <string.h>

// Looks at all len bytes (cJSON gets the same length and could read past a NUL), and refuses any raw NUL: valid
// JSON never has one, and it would hide what follows it from a scan that stopped there.
bool json_depth_ok(const char *text, size_t len, int max_depth) {
    int depth = 0;
    bool in_string = false;
    for (size_t i = 0; i < len; i++) {
        char c = text[i];
        if (!c) return false;
        if (in_string) {
            if (c == '\\') i++;
            else if (c == '"') in_string = false;
        } else if (c == '"') in_string = true;
        else if (c == '[' || c == '{') { if (++depth > max_depth) return false; }
        else if (c == ']' || c == '}') depth--;
    }
    return true;
}

cJSON *json_parse(const char *text, size_t len) {
    if (!text || !json_depth_ok(text, len, JSON_MAX_DEPTH)) return NULL;
    return cJSON_ParseWithLength(text, len);
}

cJSON *json_parse_str(const char *text) { return text ? json_parse(text, strlen(text)) : NULL; }

size_t json_escape(char *out, size_t size, const char *in) {
    size_t n = 0;
    if (!size) return 0;
    for (const unsigned char *p = (const unsigned char *)(in ? in : ""); *p; p++) {
        char tmp[8];
        const char *r = tmp;
        if (*p == '"') r = "\\\"";
        else if (*p == '\\') r = "\\\\";
        else if (*p == '\n') r = "\\n";
        else if (*p == '\r') r = "\\r";
        else if (*p == '\t') r = "\\t";
        else if (*p < 0x20) snprintf(tmp, sizeof(tmp), "\\u%04x", *p);
        else { tmp[0] = (char)*p; tmp[1] = 0; }
        size_t k = strlen(r);
        if (n + k >= size) break;   // cut whole escapes only
        memcpy(out + n, r, k);
        n += k;
    }
    out[n] = 0;
    return n;
}
