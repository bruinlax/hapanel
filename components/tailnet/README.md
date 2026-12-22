# tailnet

A device on a Tailscale network: hosted Tailscale, or a Headscale server of your own. The control server is a setting.

```c
#include "tailnet.h"

static bool network_up(void) { return got_ip; }

nvs_flash_init();
tailnet_start(&(tailnet_config_t){.device_name = "porch-light", .nvs_namespace = "app", .network_up = network_up});

const char *why;
if (!tailnet_join("https://headscale.example.com", key, &why)) show(why);   // "" for Tailscale
// later, when tailnet_state() is "connected": ordinary sockets to and from 100.x addresses
```

The auth key is needed once. After that the device comes back by itself after a restart, with the same address.

- While the tailnet is on, no packet for a 100.x address (100.64.0.0/10) leaves outside the tunnel: before the state is
  "connected" they are dropped, and connections begun then end with an error. **While it is off, lwIP sends them out through
  Wi-Fi like any other**: check `tailnet_on()` first. A socket tied to another interface (`SO_BINDTODEVICE`, `if_name`, or
  bound to its address), or opened while the tailnet was off, stays on that interface.
- All functions except `tailnet_join`, `_off`, `_resume` and `_forget` return at once. Those four wait for a client that is
  just stopping: up to some seconds.
- IPv4 only. No MagicDNS (`tailnet_find("name", ...)` looks a device up), no subnet routes, no exit nodes, no login link.
- What may reach the device is up to the network's access rules, which the device enforces.
- The device's identity is readable from its flash chip unless NVS is encrypted. Remove a lost device from your network.
- It must have PSRAM to be of much use; it builds without.

## Adding it

ESP-IDF 5.3 or later (built and tested with 6.1). Put `components/tailnet` and `components/microlink` into your project's
`components/`, and add `sdkconfig.tailnet` to `SDKCONFIG_DEFAULTS` or copy its lines: it says what each is for. The build
stops when a needed one is missing. `examples/device` is a whole project, with its `build.sh`.

`microlink` is MicroLink 2.3.0 with four patches: [where it comes from, and what they do](../microlink/patches/README.md).
Do not take the one from the component registry: it cannot open connections to most devices.

## Cost

Example app on an ESP32-S3 with PSRAM, in an emulator, TLS buffers in PSRAM (`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y`):

| | Usable internal RAM | PSRAM |
|---|---|---|
| Connected, compared with off | 32 KB | 201 KB |
| Of that, patches 01 to 03 (measured as all internal RAM) | 1 KB | 15 KB |
| While the relay of another region is in use too | under 1 KB more | 22 KB more |
| Off again after being on several times | 1.5 KB stays | none |

Usable is what drivers can take too: `heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)`. Plan with that one;
`MALLOC_CAP_INTERNAL` alone also counts memory that they cannot use. In this app: 289 KB (of 1000 bytes) when off, 256 when
connected. The lowest while joining is 73 KB less than when off. With much traffic, waiting packets take PSRAM (patch 04).

Flash: 97 KB for MicroLink and this component, of which the patches 1 KB; more if the app had no TLS client
before.

## Tests

- `test/run.sh`: the parsing of addresses, keys and the server's answer, on the host.
- `test/net.py`: the example app in Espressif's emulator, against throwaway Headscale servers with two relay regions, and
  an ordinary Tailscale client that has no direct path to it. Its header says what it needs. Around 17 minutes.

Not tested: hosted Tailscale, direct connections through real routers, a real board.
