#include "wifilist.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

void wl_init(wl_list_t *l) { memset(l, 0, sizeof(*l)); l->version = WL_VERSION; }

bool wl_valid(const wl_list_t *l) {
    if (l->version != WL_VERSION || l->count > WL_MAX) return false;
    for (int i = 0; i < l->count; i++)
        if (!l->net[i].ssid[0] || memchr(l->net[i].ssid, 0, sizeof(l->net[i].ssid)) == NULL ||
            memchr(l->net[i].pass, 0, sizeof(l->net[i].pass)) == NULL)
            return false;
    return true;
}

int wl_find(const wl_list_t *l, const char *ssid) {
    for (int i = 0; i < l->count; i++)
        if (!strcmp(l->net[i].ssid, ssid)) return i;
    return -1;
}

void wl_remember(wl_list_t *l, const char *ssid, const char *pass) {
    wl_net_t n;
    memset(&n, 0, sizeof(n));
    snprintf(n.ssid, sizeof(n.ssid), "%s", ssid);
    snprintf(n.pass, sizeof(n.pass), "%s", pass);
    int at = wl_find(l, ssid);
    if (at < 0) at = l->count < WL_MAX ? l->count++ : WL_MAX - 1;   // a new one; the oldest goes when full
    memmove(&l->net[1], &l->net[0], sizeof(wl_net_t) * at);
    l->net[0] = n;
    memset(&n, 0, sizeof(n));
}

bool wl_forget(wl_list_t *l, const char *ssid) {
    int at = wl_find(l, ssid);
    if (at < 0) return false;
    memmove(&l->net[at], &l->net[at + 1], sizeof(wl_net_t) * (l->count - at - 1));
    l->count--;
    memset(&l->net[l->count], 0, sizeof(wl_net_t));
    return true;
}

int wl_pick(const wl_list_t *l, const wl_seen_t *seen, size_t n_seen) {
    int best = -1, best_rssi = -1000;
    for (size_t i = 0; i < n_seen; i++) {
        int at = wl_find(l, seen[i].ssid);
        if (at >= 0 && seen[i].rssi > best_rssi) { best = at; best_rssi = seen[i].rssi; }
    }
    return best;
}

bool wl_check(const char *ssid, const char *pass) {
    size_t s = strlen(ssid), p = strlen(pass);
    if (!s || s > 32) return false;
    if (p == 0) return true;
    if (p == 64) {
        for (size_t i = 0; i < 64; i++) if (!isxdigit((unsigned char)pass[i])) return false;
        return true;
    }
    return p >= 8 && p <= 63;
}

const char *wl_reason_text(int reason) {
    switch (reason) {
    case 2: case 15: case 202: case 204: case 210: case 211: case 212: case 213:   // auth expire, handshake, SAE
        return "Wrong password";
    case 201: return "Network not found";
    case 203: return "The network refused this panel";
    case 205: return "Could not join (connection failed)";
    case 0: return "No answer from the network";
    default: return "Could not join";
    }
}

int wl_bars(int rssi) { return rssi >= -55 ? 4 : rssi >= -65 ? 3 : rssi >= -75 ? 2 : 1; }

size_t wl_tidy(wl_seen_t *seen, size_t n) {
    size_t out = 0;
    for (size_t i = 0; i < n; i++) {
        if (!seen[i].ssid[0]) continue;
        size_t j = 0;
        while (j < out && strcmp(seen[j].ssid, seen[i].ssid)) j++;
        if (j < out) {   // the same network from another access point: keep the strongest
            if (seen[i].rssi > seen[j].rssi) seen[j] = seen[i];
            continue;
        }
        seen[out++] = seen[i];
    }
    for (size_t i = 1; i < out; i++) {   // insertion sort, strongest first
        wl_seen_t v = seen[i];
        size_t j = i;
        while (j > 0 && seen[j - 1].rssi < v.rssi) { seen[j] = seen[j - 1]; j--; }
        seen[j] = v;
    }
    return out;
}
