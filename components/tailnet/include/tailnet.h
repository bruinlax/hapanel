// A device on a Tailscale network: hosted Tailscale, or a Headscale server of your own. The control server is a setting.
// Off until the owner joins with an auth key. The key is used once: it is kept in NVS only until the server has accepted
// or refused it, and is never logged. After that the device has keys of its own and comes back by itself after a restart.
//
// Once "connected", ordinary sockets reach the other devices by their 100.x addresses, and they reach this one, as far
// as the network's access rules allow. While it is on but not connected, packets for 100.64.0.0/10 are dropped, never
// sent through Wi-Fi. While it is off they go there like any other. IPv4 only, no MagicDNS (tailnet_find looks a name up), no subnet routes.
#pragma once
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *device_name;      // what the other devices see
    const char *nvs_namespace;    // where the settings go: keys ts_on, ts_ctrl, ts_auth and ts_srvkey
    bool (*network_up)(void);     // is there Wi-Fi or Ethernet? Joining waits for it.
} tailnet_config_t;

// At boot, after nvs_flash_init() and esp_netif_init(): joins again if it was on. Never blocks. The strings are copied.
void tailnet_start(const tailnet_config_t *config);
// control: "" for Tailscale, or a Headscale address (https://host). Starts joining; false with *why if it cannot.
bool tailnet_join(const char *control, const char *auth_key, const char **why);
void tailnet_off(void);               // stop; the device keeps its identity
bool tailnet_resume(void);            // on again with that identity, without a key; false: the setting was not saved
void tailnet_forget(void);            // stop, and erase the identity and settings here (the server still lists the device)

bool tailnet_on(void);
const char *tailnet_state(void);      // "off", "starting", "joining", "connected", "key-refused", "needs-login", "error"
void tailnet_ip(char *out, size_t size);              // 100.x.y.z, or ""
const char *tailnet_control(void);                    // "Tailscale" or the server's name
bool tailnet_find(const char *name, char *ip, size_t size);   // another device's address by its name

#ifdef __cplusplus
}
#endif
