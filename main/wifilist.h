// Saved Wi-Fi networks and the choices made with them. Pure logic (no ESP-IDF), host-tested.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WL_MAX 8

typedef struct {
    char ssid[33];
    char pass[65];
} wl_net_t;

typedef struct {
    uint8_t version;   // WL_VERSION
    uint8_t count;
    wl_net_t net[WL_MAX];   // most recently used first
} wl_list_t;

#define WL_VERSION 1

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool secured;
} wl_seen_t;

void wl_init(wl_list_t *l);
bool wl_valid(const wl_list_t *l);                      // a blob read back from storage is usable
int wl_find(const wl_list_t *l, const char *ssid);      // index, or -1
// Add or update a network and make it the most recent. The oldest is dropped when the list is full.
void wl_remember(wl_list_t *l, const char *ssid, const char *pass);
bool wl_forget(wl_list_t *l, const char *ssid);
// The saved network to join from a scan: the strongest one seen, or -1 when none is in range.
int wl_pick(const wl_list_t *l, const wl_seen_t *seen, size_t n_seen);
// Is this a usable network name and password? (WPA needs 8 to 63 characters, or 64 hex digits; empty = open.)
bool wl_check(const char *ssid, const char *pass);
// Plain words for an ESP-IDF Wi-Fi disconnect reason, for the screen.
const char *wl_reason_text(int reason);
// Signal bars 1..4 from an RSSI.
int wl_bars(int rssi);
// Sort scan results: strongest first, duplicates (same name, several access points) merged, hidden names dropped.
size_t wl_tidy(wl_seen_t *seen, size_t n);
