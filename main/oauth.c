#include "oauth.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

static bool unreserved(unsigned char c) {
    return isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~';
}

bool url_encode(const char *in, char *out, size_t size) {
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p; p++) {
        if (unreserved(*p)) {
            if (n + 1 >= size) return false;
            out[n++] = (char)*p;
        } else {
            if (n + 3 >= size) return false;
            out[n++] = '%'; out[n++] = hex[*p >> 4]; out[n++] = hex[*p & 15];
        }
    }
    if (n >= size) return false;
    out[n] = 0;
    return true;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool url_decode(const char *in, size_t len, char *out, size_t size) {
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        int c = (unsigned char)in[i];
        if (c == '+') c = ' ';
        else if (c == '%') {
            if (i + 2 >= len) return false;
            int hi = hexval(in[i + 1]), lo = hexval(in[i + 2]);
            if (hi < 0 || lo < 0) return false;
            c = hi * 16 + lo;
            i += 2;
        }
        if (c == 0 || n + 1 >= size) return false;
        out[n++] = (char)c;
    }
    if (size == 0) return false;
    out[n] = 0;
    return true;
}

bool query_param(const char *query, const char *name, char *out, size_t size) {
    size_t name_len = strlen(name);
    const char *p = query;
    while (p && *p) {
        const char *end = strchr(p, '&');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len > name_len && !strncmp(p, name, name_len) && p[name_len] == '=')
            return url_decode(p + name_len + 1, len - name_len - 1, out, size);
        p = end ? end + 1 : NULL;
    }
    return false;
}

bool ha_url_normalize(const char *in, char *out, size_t size) {
    while (*in == ' ' || *in == '\t') in++;
    size_t len = strlen(in);
    while (len && (in[len - 1] == ' ' || in[len - 1] == '\t' || in[len - 1] == '/')) len--;
    if (!len) return false;
    const char *scheme = "";
    if (!strncmp(in, "http://", 7) || !strncmp(in, "https://", 8)) scheme = "";
    else if (strstr(in, "://")) return false;   // another scheme
    else scheme = "http://";
    int n = snprintf(out, size, "%s%.*s", scheme, (int)len, in);
    if (n < 0 || (size_t)n >= size) return false;
    const char *sep = strstr(out, "://");
    if (!sep || (strncmp(out, "http://", 7) && strncmp(out, "https://", 8))) return false;
    const char *host = sep + 3;
    if (!*host) return false;
    for (const char *p = host; *p; p++) {
        unsigned char c = (unsigned char)*p;
        // A path is allowed (a reverse proxy may serve Home Assistant under one); credentials, queries,
        // fragments, spaces and quotes are not.
        if (c <= ' ' || c == '@' || c == '?' || c == '#' || c == '"' || c == '\'' || c == '<' || c == '>' || c == '\\'
            || c >= 0x7f)
            return false;
    }
    if (*host == '/' || *host == ':') return false;
    return true;
}

bool ha_ws_url(const char *base, char *out, size_t size) {
    int n;
    if (!strncmp(base, "https://", 8)) n = snprintf(out, size, "wss://%s/api/websocket", base + 8);
    else if (!strncmp(base, "http://", 7)) n = snprintf(out, size, "ws://%s/api/websocket", base + 7);
    else return false;
    return n > 0 && (size_t)n < size;
}

bool url_join(const char *base, const char *path_or_url, char *out, size_t size) {
    int n;
    if (!strncmp(path_or_url, "http://", 7) || !strncmp(path_or_url, "https://", 8))
        n = snprintf(out, size, "%s", path_or_url);
    else if (path_or_url[0] == '/') {
        // A path is relative to the server root, not to a sub-path in base.
        const char *host = strstr(base, "://");
        if (!host) return false;
        const char *slash = strchr(host + 3, '/');
        int origin = slash ? (int)(slash - base) : (int)strlen(base);
        n = snprintf(out, size, "%.*s%s", origin, base, path_or_url);
    } else return false;
    return n > 0 && (size_t)n < size;
}

bool url_same_origin(const char *base, const char *url) {
    const char *host = strstr(base, "://");
    if (!host) return false;
    const char *slash = strchr(host + 3, '/');
    size_t origin = slash ? (size_t)(slash - base) : strlen(base);
    return !strncmp(base, url, origin) && (url[origin] == '/' || url[origin] == 0);
}

bool oauth_authorize_url(const char *ha_base, const char *client_id, const char *redirect_uri, const char *state,
                         char *out, size_t size) {
    char cid[256], ruri[320], st[96];
    if (!url_encode(client_id, cid, sizeof(cid)) || !url_encode(redirect_uri, ruri, sizeof(ruri)) ||
        !url_encode(state, st, sizeof(st)))
        return false;
    int n = snprintf(out, size, "%s/auth/authorize?response_type=code&client_id=%s&redirect_uri=%s&state=%s",
                     ha_base, cid, ruri, st);
    return n > 0 && (size_t)n < size;
}

bool oauth_code_body(const char *code, const char *client_id, char *out, size_t size) {
    char c[256], cid[256];
    if (!url_encode(code, c, sizeof(c)) || !url_encode(client_id, cid, sizeof(cid))) return false;
    int n = snprintf(out, size, "grant_type=authorization_code&code=%s&client_id=%s", c, cid);
    return n > 0 && (size_t)n < size;
}

bool oauth_refresh_body(const char *refresh_token, const char *client_id, char *out, size_t size) {
    char t[400], cid[256];
    if (!url_encode(refresh_token, t, sizeof(t)) || !url_encode(client_id, cid, sizeof(cid))) return false;
    int n = snprintf(out, size, "grant_type=refresh_token&refresh_token=%s&client_id=%s", t, cid);
    return n > 0 && (size_t)n < size;
}
