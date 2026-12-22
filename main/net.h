// Networking: Wi-Fi through the ESP32-C6 co-processor (esp_hosted), the built-in Ethernet port, and a setup hotspot
// when no Wi-Fi network is known (or the known one keeps failing). Every other module only asks for an address
// (net_has_ip / net_device_url): a tunnel interface (docs/TAILSCALE.md) would slot in here.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

void net_start(void);
bool net_has_ip(void);                     // Wi-Fi or Ethernet has an address
bool net_ip(char out[16]);                 // the address of the default route
int net_addresses(char out[3][16]);        // every address the panel has now (Wi-Fi, Ethernet, setup hotspot)
bool net_setup_mode(void);                 // the setup hotspot is up
bool net_has_wifi_settings(void);          // a Wi-Fi network is stored
// Join a network (the touch screen, the setup page, the USB console). It is saved only once it works; if it does not,
// the panel says why (net_join_status) and goes back to the network it had. The password is never logged or shown.
esp_err_t net_set_wifi(const char *ssid, const char *password);
esp_err_t net_join_saved(const char *ssid);
esp_err_t net_forget(const char *ssid);    // forgetting the network in use moves on to another saved one

typedef enum { NET_JOIN_IDLE, NET_JOIN_TRYING, NET_JOIN_OK, NET_JOIN_FAILED } net_join_state_t;
typedef struct {
    net_join_state_t state;
    char ssid[33];
    char message[48];
} net_join_t;
net_join_t net_join_status(void);
int net_saved_names(char names[][33], int max);   // most recent first

// Scanning: request one, then read the results when net_scan_generation() changes.
typedef struct {
    char ssid[33];
    int rssi;
    bool secured, saved;
} net_seen_t;
void net_scan_request(void);
int net_scan_generation(void);
int net_scan_results(net_seen_t *out, int max);
const char *net_wifi_state(void);
// The console key (network console authentication), created on first boot or carried over.
const char *net_console_key(void);
