// Optional remote access over a Tailscale tailnet (hosted Tailscale or a Headscale server), through MicroLink, a
// Tailscale-compatible client for ESP-IDF. Off until the owner enrols the panel with an auth key they made; the key
// is kept in NVS only until the panel has registered, never logged or shown. Limits: IPv4 only, no MagicDNS (use
// Home Assistant's 100.x address), other nodes' subnet routes are not used. See docs/TAILSCALE.md.
#pragma once
#include <stdbool.h>
#include <stddef.h>

void tailnet_init(void);
// Enrol: control is "" for Tailscale, or a Headscale address (https://host). Starts joining. False with *why.
bool tailnet_enrol(const char *control, const char *auth_key, const char **why);
void tailnet_off(void);               // stop; the panel keeps its tailnet identity
void tailnet_forget(void);            // stop and erase the identity and settings
bool tailnet_on(void);
const char *tailnet_state(void);      // "off", "starting", "joining", "connected", "key-refused", "needs-login", "error"
void tailnet_ip(char *out, size_t size);   // 100.x.y.z, or ""
const char *tailnet_control(void);    // "Tailscale" or the Headscale host
