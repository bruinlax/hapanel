# Joining a Tailscale tailnet

Status: built as an optional feature, **off unless the owner turns it on**. It is proven against a throwaway Headscale
in the emulator, and on a real board against a real Headscale (0.25.1, its own relay only) on 2026-12-21: see
"A worked example". It is **not yet proven against hosted Tailscale**, nor with a direct (unrelayed) connection.


**Headscale version:** hapanel before 0.14.12 is refused by Headscale 0.29.8 ("unsupported client version"), also when it
had joined earlier, at the latest after its next restart. Update the panel before the server. 0.14.12 works with 0.25.1, 0.28.0 and 0.29.8.

**Updating 0.14.9 or 0.14.10 while joined:** they can be too short of memory to take an update at full speed, and say
`ERR unsigned-command`. `tools/update.py` of 0.14.12 or later then starts again more slowly by itself. Nothing is lost by
a refused update: the panel goes on with the firmware it has.

## The short answer

- The panel runs a real tailnet client: [MicroLink](https://github.com/CamM2325/microlink) 2.3.0, a community C
  implementation of the Tailscale protocol for ESP-IDF. It is not made by Tailscale Inc. It is in
  `components/microlink`, with four patches (`patches/README.md` there), under `components/tailnet`, which holds the
  settings, the key and the states. Both are unchanged copies of a released library: `tools/kit.sh`.
- It joins like any other device: with an auth key, against hosted Tailscale or a Headscale server. It gets a 100.x
  address, other devices on the tailnet can reach it, and it can reach them.
- The WireGuard-only fallback (a fixed WireGuard peer that forwards into the tailnet) was not needed, so it was not
  built. Neither hosted Tailscale nor Headscale accepts a plain WireGuard peer (Headscale request #1545 is still
  open), so a fixed relay host would be the only route that way.

## Using it

On the panel's phone page, under **Remote access (Tailscale)**, open **Join a tailnet**:

1. Make an auth key:
   - **Tailscale:** on the admin console's Keys page. Make it pre-approved, and tagged (for example
     `tag:ha-panel`) so that the device's key does not expire.
   - **Headscale:** `headscale preauthkeys create --user <id> --tags tag:ha-panel` (not `--ephemeral`).
   - Do not use an ephemeral key: the panel would vanish from the tailnet each time it restarts.
2. Leave **Headscale address** empty for Tailscale, or enter your server, like `https://headscale.example.com`.
   It must be https on the standard port 443.
   The panel is reached through one relay: region 17 (Tailscale's, in Los Angeles) if the server has it, else the first one
   the server offers. A Headscale with only its own relay needs no setting. Choose a region near the panel with
   `CONFIG_ML_DERP_REGION` in `HAPANEL_SDKCONFIG_EXTRA`.
3. Paste the key and tap **Join**. After a few seconds the page and the settings screen show the panel's 100.x
   address.

Then:

- **Turn off** leaves the tailnet but keeps the panel's identity. Joining again needs a key, but the panel comes back
  with the same identity and address.
- **Forget** also deletes that identity. Remove the device in your admin console, too.
- On the panel: Settings > Panel > VPN > **Sign out** (tap twice) is **Forget**. **Join** there opens the setup page.
- The console has `TAILNET OFF` and `TAILNET FORGET`. Over USB only, `TAILNET <hex server or -> <hex key>` joins.
- To reach Home Assistant from away, use its **100.x address** as the panel's Home Assistant address. Home Assistant
  must itself be on the tailnet (for example through its Tailscale add-on), and your ACLs must let the panel reach
  port 8123.

## A worked example: an agent's computer reaches a panel on guest Wi-Fi

Guest Wi-Fi keeps its devices apart, so a computer on the office network cannot open a connection to a panel there. Both
can reach a Headscale server, so the panel joins the tailnet and the computer uses its 100.x address. The steps, as done
on 2026-12-21 (Headscale 0.25.1; `<...>` is yours to fill in):

1. **The relay:** nothing to do. (That board had an older version, which had to be built with the region of the server's
   only relay. Without that it said `connected`, but `tailscale status --json` had an empty `Relay` for it, and nobody
   could reach it.)
2. **Give the panel its own user and tag, and one narrow rule.** In the policy file:

   ```json
   "tagOwners": { "tag:ha-panel": ["<you>"] },
   "acls": [
     { "action": "accept", "src": ["<the computer's 100.x address>/32"], "dst": ["tag:ha-panel:80,3232"] }
   ]
   ```

   Port 3232 is the console that agents use, 80 the setup page. Use the tag in no rule's `src`: the panel then can open
   nothing on the tailnet. (To use Home Assistant over the tailnet, add a rule from the tag to its port 8123.) The
   panel has room for **64 peers**: it learns of every device that a rule connects it with, so with a rule like `*` to
   `*` that is the whole tailnet. Beyond 64, later devices are refused and cannot reach it. Keep a copy of the old policy, and reload with
   `docker kill -s SIGHUP headscale`; the log then says whether the policy was accepted.
3. **Make a key** that is used once, soon, and gives the tag:

   ```
   headscale users create svc-hapanel
   headscale preauthkeys create --user svc-hapanel --tags tag:ha-panel --expiration 2h
   ```
4. **Join**: on the panel's phone page as under "Using it", or over USB with `TAILNET <hex address> <hex key>`.
5. **Check** from the computer: `tailscale ping <100.x>` answers (`via DERP` means through the relay), and
   `http://<100.x>/` shows the code page. From another device on the tailnet the panel must not be there at all.
6. **Connect an assistant** with that address: open `http://<100.x>/connect` on the computer (`AGENT.md`).

To undo it: `TAILNET FORGET` on the console or **Forget** on the page, `headscale nodes delete`, and take the rule, the
tag and the user out again.

Measured there, through the relay: a ping takes about 0.1 s, a message is on the screen in 0.5 s. With the tunnel up the
board had 132 KB of internal RAM free, the largest block 88 KB.

## What happens to the key

- The auth key is stored in the panel's NVS only until the server has accepted or refused it, then deleted. From then on the
  panel uses its own machine and node keys, which MicroLink keeps in NVS.
- The key is never logged, never shown again on the page, and not in STATUS. STATUS reports only
  `"tailnet":{"state","ip"}`. The state is one of `off`, `starting`, `joining`, `connected`, `key-refused`,
  `needs-login` or `error`.
- MicroLink's keys are **not encrypted** in flash unless NVS encryption and flash encryption are turned on, which
  hapanel does not do. Someone holding the board can read them off the flash chip. Remove a lost panel from your
  tailnet.
- Joining, turning off and forgetting are forms on the phone page, so they need the code shown on the panel's screen,
  like every other setting there. Nobody can read the key back.

## What the tailnet can reach on the panel

Exactly what the home network can, and nothing more. The panel's own listeners are the setup page (port 80) and the
network console (port 3232), and MicroLink adds none: its own configuration web server is compiled out
(`CONFIG_ML_ENABLE_CONFIG_HTTPD` off) and its update rollback too (`CONFIG_ML_OTA_ROLLBACK` off). Proven from a
tailnet peer in the emulator:

- TCP ports 1–1024, 1883, 3232, 8080 and 8123: only 80 and 3232 are open.
- The setup page answers by the panel's 100.x address (it is added to the addresses the page accepts as its own),
  shows only the code page, and refuses a form sent without the code (403).
- The console answers only with its challenge; an unsigned `STATUS` gets `ERR authentication`.
- Who may reach the panel at all is up to the tailnet's ACLs; MicroLink enforces the packet filter the control server
  sends.

## When something is wrong

- **A wrong or used-up key:** the state becomes `key-refused`; the page says "The key was refused by ..." and the
  settings screen "key refused". Turn it off and join again with a new key.
- **A control server that does not answer, or whose certificate is not trusted:** the state becomes `error`, the page
  says "Cannot reach (still trying)", and the panel tries again every 30 s. The log says which (for example "No
  matching trusted root certificate").
- In both cases Home Assistant, the dashboard, voice and the MQTT device link carry on (checked in the emulator).

## What works and what does not

| | |
|---|---|
| Hosted Tailscale and Headscale as the control server | yes (Headscale proven here; Tailscale is the library's main target, but not tested here) |
| Auth-key enrolment, staying registered across restarts | yes |
| Direct connections (STUN/disco) and the DERP relay | yes; the relay is taken from the control server's DERP map |
| Reaching the panel from the tailnet (ping, its web page, its console) | yes |
| Reaching other tailnet devices by their 100.x address, also through another relay region than the panel's | yes, once the state is `connected` |
| IPv6 tunnel addresses | no, IPv4 only |
| MagicDNS names (`homeassistant.tailnet.ts.net`) | **no**; use 100.x addresses |
| Other devices' subnet routes and exit nodes | **no** |
| Interactive login (a login URL instead of a key) | not offered; `needs-login` shows if the server asks for it |
| Control servers on a port other than 443, or plain http | refused on purpose |
| Renewing an expired node key | no; use a tagged key so it does not expire |

## Cost

Measured in the emulator with the dashboard and the MQTT device link on. The emulator has less free internal RAM than
the board (about 106 KB against 176 KB at idle), so the differences are what count:

| | free internal RAM | lowest since start |
|---|---|---|
| Tailscale off (linked in, never turned on) | 105.9 KB (about 8 KB less than without MicroLink) | 89.6 KB |
| Tunnel up, idle | 72.4 KB | 56.0 KB |
| Tunnel up, after a Home Assistant voice turn | 72.1 KB | 56.0 KB |
| Tunnel up, after an OpenAI turn | 72.1 KB | 51.5 KB |
| Tunnel up, after a restart | 73.7 KB | 57.6 KB |
| Turned off again | 103.4 KB | |
| Off after 3 more on/off cycles | 102.9 KB (no leak beyond noise) | |

- **Now (2026-12-21, with live video in the firmware; same emulator scenario, one run each):** connected and idle 48.7 KB
  free, the largest block 31 KB. The lowest point was 9.6 KB in a Home Assistant voice turn and **2.0 KB in an OpenAI
  turn**. With the panel's own older Tailscale code it was 49.7, 9.6 and 5.9 KB: the library takes 1 KB more, and the
  shortage was there before. It needs memory freed elsewhere.
- **Flash:** about +137 KB. The image is 2.93 MB, with 3.36 MB free in a 6 MB update slot and 215 KB in the 3 MB
  factory slot.
- **Internal RAM, connected:** about 33 KB at idle. MicroLink's packet and relay-sender tasks (22 KB of stack) run
  from PSRAM (`components/tailnet/src/ml_stacks.h`). Without that the tunnel costs about 56 KB. Its other two tasks save keys and peers to flash, which a
  task with its stack in PSRAM must not do, so they stay in internal RAM.
- **Largest free block:** it drops to about 31 KB once the tunnel has been up, and stays there after turning it off
  (57 KB before; the heap is split up, not used up). Nothing on the panel needs a larger single block today, but it
  is the number to watch: `STATUS` has `heap_usable_largest`, and the log prints a `MEM block` line each time it
  drops by 4 KB.
- **PSRAM:** about 130 KB once connected.
- TLS buffers stay in internal RAM (`CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC` off): with it on, the emulator's Wi-Fi join in
  setup mode failed in 3 of 6 runs in an earlier test, for a reason not found.

## Many peers

The panel has 64 places for peers (`CONFIG_ML_MAX_PEERS`). MicroLink never fails when they run out: it logs "Peer table
full" and leaves the new device out, unless it is online and an offline one without a session can make room. A device
left out cannot open a connection to the panel, nor the panel to it. The tables are in PSRAM. The list a control server
sends may be up to 512 KB, enough for about 300 devices.

`PEERS=45 test/tailnet/start.sh DIR` makes a tailnet of 45 online clients for the `tailnet` scenario; the one registered
last does its checks, and every other one opens the console too.

## Two things the build needs

They are in `components/tailnet/sdkconfig.tailnet`, which `tools/build.sh` adds; without the first the build stops.

- **`CONFIG_ESP_NETIF_BRIDGE_EN=y`.** MicroLink's WireGuard interface keeps its own data in lwIP's `netif->state`.
  ESP-IDF 6's esp_netif looks there for its own handle on every interface, and the panel crashed the moment the
  tunnel came up (a load fault in `esp_netif_is_netif_up`, called from `netif_set_up` in MicroLink's
  `wg_netif_bring_up_in_tcpip`). With the bridge option on, esp_netif keeps its handle in the netif's client data
  instead (`LWIP_ESP_NETIF_DATA` in lwipopts.h), so it skips foreign interfaces. No bridge is created; it costs
  about 0.4 KB. Worth reporting upstream.
- **`CONFIG_ML_OTA_ROLLBACK=n`.** hapanel confirms its own updates. MicroLink's rollback would also try to.

Certificates are checked against ESP-IDF's bundle for the control server (`CONFIG_ML_CTRL_TLS_VERIFY_CERT`), the
DERP relays (`CONFIG_ML_DERP_VERIFY_CERT`) and the `/key` request. A Headscale with a private-CA certificate
therefore needs a certificate the bundle trusts, such as one from Let's Encrypt.

## How it was proven

`test/tailnet/start.sh` starts a throwaway Headscale (0.29.8, with its embedded DERP relay and STUN, and a
private-CA certificate) and one ordinary Tailscale client, in labelled in-memory containers on the test network. The
emulator's `tailnet` scenario (`test/emulator/emulate.sh tailnet OUT HA_STATE MIC TAILNET_DIR`), with Home Assistant,
the dashboard and the MQTT device link running:

1. checks Tailscale is off by default, and measures memory;
2. checks the page refuses an http:// server, a non-443 port and a key that is too short;
3. joins a server that does not answer (`error`, retried), then with a key the server does not know (`key-refused`),
   with Home Assistant still connected each time;
4. joins from the phone page, with the key pasted with stray spaces, and waits for `connected` with a 100.x address
   (about 12 s);
5. has the Tailscale client ping the panel, open its page, send a form without the code and an unsigned console
   command, and scan its TCP ports (see "What the tailnet can reach");
6. measures memory with the tunnel up at idle, after a Home Assistant voice turn and after an OpenAI turn (a fake
   OpenAI service);
7. restarts the panel and checks it comes back on the same address without the auth key (it was deleted after
   registering);
   With 45 clients (0.13.1): internal RAM 54 KB free at idle, 27 KB at its lowest, largest block 31 KB; every client
   reached the panel, and the one registered last used the assistant's commands;
8. turns it off and on three more times and checks the memory comes back;
9. checks the key is nowhere in the log, STATUS or the page; turns it off from the page and forgets the identity
   from the console;
10. with `SECOND=1`: joins another control server, and checks that no key of the first identity is used there, that
   the first server sees the panel offline, and that a restart returns to the second one.

The scenario needs an image built with `test/tailnet/insecure.sdkconfig`, which turns certificate checks off for
the private CA. The release image is run with `TAILNET_SECURE=1`: it refuses the test server's certificate ("No
matching trusted root certificate") and never connects, which shows the checks are on.
