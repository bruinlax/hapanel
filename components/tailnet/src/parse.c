#include "parse.h"
#include <string.h>
#include <strings.h>

bool tailnet_parse_control(const char *in, char *host, size_t size, const char **why) {
    host[0] = 0;
    if (!in || !in[0]) return true;
    if (!strncasecmp(in, "http://", 7)) { *why = "The control server must use https."; return false; }
    const char *h = !strncasecmp(in, "https://", 8) ? in + 8 : in;
    size_t n = strlen(h);
    while (n && h[n - 1] == '/') n--;
    if (n && memchr(h, ':', n)) { *why = "The server must answer on the standard https port (443)."; return false; }
    bool ok = n && n < size;
    for (size_t i = 0; ok && i < n; i++)
        ok = (h[i] >= 'a' && h[i] <= 'z') || (h[i] >= 'A' && h[i] <= 'Z') || (h[i] >= '0' && h[i] <= '9') || h[i] == '-' || h[i] == '.';
    if (!ok) { *why = "Enter only the server's address, like https://headscale.example.com."; return false; }
    memcpy(host, h, n);
    host[n] = 0;
    return true;
}

bool tailnet_key_ok(const char *key, size_t size) {
    size_t n = key ? strlen(key) : 0;
    if (n < 16 || n >= size) return false;
    for (size_t i = 0; i < n; i++) if (key[i] <= ' ' || key[i] >= 127) return false;
    return true;
}

static int hex(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

bool tailnet_parse_server_key(const char *json, uint8_t key[32]) {
    const char *p = strstr(json, "\"publicKey\"");   // (there is a "legacyPublicKey" too)
    if (!p) return false;
    p += strlen("\"publicKey\"");
    p += strspn(p, " \t\r\n:");
    if (strncmp(p, "\"mkey:", 6)) return false;
    p += 6;
    uint8_t k[32];
    for (int i = 0; i < 32; i++) {
        int a = hex(p[2 * i]), b = a < 0 ? -1 : hex(p[2 * i + 1]);
        if (b < 0) return false;
        k[i] = a << 4 | b;
    }
    if (p[64] != '"') return false;
    memcpy(key, k, 32);
    return true;
}
