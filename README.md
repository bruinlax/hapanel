# hapanel

A wall panel for Claude and for Home Assistant, on the **Guition JC1070P470C**: a 7" 1024 x 600 touch screen with an ESP32-P4, an ESP32-C6
for Wi-Fi, a microphone and a speaker. Use either app, or both:

- **Claude** (or another LLM with MCP): shows messages on the panel, speaks, and asks to listen or to see something through its camera. Tap **Claude** on the
  screen, open the page it shows, and copy the configuration into `.mcp.json`. See `docs/AGENT.md`.
- **Home Assistant**: its dashboards, and voice.

With Home Assistant, say **"Jarvis"**. The panel listens, sends what you said to Home Assistant's Assist, shows what it heard and the
answer, and speaks the answer.

From a shell or a script, **`esp32dash`** uses the same API: `esp32dash ask "Lunch?" "Pizza" "Salad"`. See [mcp/README.md](mcp/README.md).

**Just got one?** Plug it into a computer and start with [docs/USB.md](docs/USB.md): it works over USB with no network and no key.

## What it does

- **Dashboards**: once signed in, the panel draws a Home Assistant dashboard itself (no browser): the default one,
  or another chosen in Settings or on the phone page (kept after a restart). Its
  views as tabs along the top (or swipe left and right), each view scrolling up and down. Sections, masonry and panel
  views; entities (switches, buttons, states), heading, divider, grid, picture-glance (camera stills, refreshed
  about every 10 s on screen, with their entity icons), markdown (headings, bold, lists; templates rendered by Home
  Assistant), tile, button, glance, entity and sensor, gauge, thermostat (the target in a dial, - and + to change it;
  two set points are shown, not changed), weather forecast (now, humidity and wind, five days or hours from
  Home Assistant's forecast) and stacks. A tap toggles or opens a small details sheet (on/off, brightness for lights,
  a larger camera picture); a navigate action goes to another view or another dashboard (other Home Assistant pages,
  such as history, are not on the panel). Any other card shows as a labelled box naming its type.
  States update live, and an edit to the dashboard in Home Assistant reloads it. Camera pictures must be JPEG.
- **Remote access through Tailscale, if you like** (off unless you turn it on): on the phone page, under Remote
  access, paste an auth key (and a Headscale address if you run your own control server). The panel joins your
  tailnet as an ordinary device, gets a 100.x address, and uses the key only once; it then keeps its own identity.
  Use Home Assistant's 100.x address from then on, away from home. Over the tailnet the panel offers exactly what
  it offers at home: the setup page (behind the code on its screen) and the signed console. Names (MagicDNS) do not
  work on the panel, and it does not use other devices' subnet routes or exit nodes. Details: `docs/TAILSCALE.md`.
- **Clock and status bar**: every screen's top bar (the first-run screen's too) shows, from the right, the time (tap:
  the clock), Settings, the volume, the network (or the setup network's icon), Home Assistant (only while the link is down) and the microphone. After two minutes without a
  touch (Settings: Never to 30 minutes) a large clock with the date replaces the dashboard, dimmed: 60 % by day and 8 %
  at night (day is 07:00 to 19:00). A tap on it goes back to the dashboard. The screen can also turn off after a
  longer time (Settings, off by default). The time is Home Assistant's own local time, so no time server or time
  zone is set on the panel.
- **The panel as a device in Home Assistant** (optional, off until you choose it on the phone page): through Home
  Assistant's own sign-in (recommended: needs Home Assistant's MQTT integration and an administrator's sign-in), or
  through your own MQTT broker. Home Assistant then has a device with View (select), Screen (light), Volume, Say
  (notify) and Wake screen, for automations ("doorbell: show the Porch view"). See `docs/HA-MQTT.md`. The microphone
  is never offered to Home Assistant.
- **Home**: four apps, **Dashboard**, **Home Assistant**, **Photos** and **Settings**, each with its state. The status bar shows
  Wi-Fi, the VPN (when it is on), volume and the time; every other screen has a Home button at its top left, and Back
  goes to the screen you came from. Settings > Panel > **Start with** chooses the app shown after a restart.
- **Dashboard**: the assistant's face: the clock on a solid green circle (#00FF00 while an assistant is connected, a deeper green while idle) and what is connected (an assistant through MCP: [docs/AGENT.md](docs/AGENT.md)), with
  **Connect** while nothing is. The time comes from Home Assistant, else from the internet, in the time zone from
  Settings (set by the first browser that signs in). On some holidays the mascot wears a hat ([docs/WEAR.md](docs/WEAR.md)).
- **Home Assistant**: its dashboard once signed in; before that, the sign-in QR code and what it heard and answered.
- **Photos**: a picture frame, and a screen saver with or without a clock. Add photos from a computer, a phone or an assistant;
  about ten fit on the display: [docs/PHOTOS.md](docs/PHOTOS.md).
- **Microphone**: its state is always in the status bar: an ear while it listens for "Jarvis", red while it records,
  crossed out when off; Settings > Panel > **Mute the microphone** turns it off at the lowest level.
- **Settings**: a section each for the panel, the Dashboard (the assistants, each with its own key), Home Assistant, Photos, and
  About. How an app is made: [docs/APPS.md](docs/APPS.md).
- **Wake word "Jarvis"**: Home Assistant answers while it is up, otherwise OpenAI with a saved key ([docs/VOICE.md](docs/VOICE.md)).
- **Wi-Fi setup**: with no Wi-Fi settings, it opens a hotspot named `hapanel-XXXXXX`. Scan the QR code on screen,
  open `http://192.168.4.1` and choose your network.
- **Settings on the screen** (the cog, top right): Wi-Fi networks in range with their signal, the password typed on
  an on-screen keyboard (hidden unless you show it), saved networks and Forget; volume; the wake word; who answers.
  A network you pick is tried first: if it fails, the panel says why and goes back to the one before.
- **Home Assistant sign-in from a phone**: scan the QR code on screen, or open the panel's address. The simplest way,
  which works with any sign-in set-up: make a long-lived access token in your Home Assistant profile and paste it.
  Or sign in on Home Assistant's own page (the panel never sees your password and keeps a refresh token); if your
  phone opens Home Assistant at another address (an https address behind a proxy, a custom sign-in), enter that
  as the phone's sign-in address.
- **Voice**: the "Jarvis" wake word is detected on the device (ESP-SR WakeNet). Only after the wake word does audio
  go to Home Assistant, and a red microphone shows while it does. Nothing shows while it only listens for the wake
  word. A dimmed crossed-out microphone shows when the wake word is off. Audio and transcripts are never logged.
- **OpenAI instead of Home Assistant, if you like**: save an OpenAI API key on the phone page and the answers come
  from OpenAI (speech to text, a chat model that answers with speech). Home commands ("turn on the kitchen light")
  still go to Home Assistant: the model calls Home Assistant's own conversation agent, so your exposed entities and
  its rules apply. In this mode what you say after "Jarvis" is sent to OpenAI; nothing is sent before it. The last
  few exchanges are remembered in memory for five minutes, never stored. The key is kept on the panel and never shown
  or logged. Models, voice and the API address are settings (`AICONFIG`), so another OpenAI-compatible service works
  too; one whose chat models cannot speak can use a separate speech model (`AICONFIG speech <model>`).
- **An LLM on the panel, if you like**: an MCP server on your computer (`mcp/`) lets an assistant such as Claude show a
  message, speak, or ask to listen. It hears you only after you press Allow on the panel, each time. See `docs/AGENT.md`.
- **Speaker**: 48 kHz output. `PLAY <url>` plays a WAV or an MP3 as it downloads (any rate, mixed to mono),
  `STOP` stops it, and `SAY <text>` speaks a sentence. Answers come from Home Assistant's text to speech. The
  volume has a cap. The microphone is filtered and decimated to 16 kHz for the wake word and speech-to-text.
- **Updates with a way back**: updates are signed and sent over the network. A new firmware must start properly
  and reach the network within three minutes, or the panel returns to the previous one by itself. `GOBACK` returns
  to the previous firmware on request.

## Using it

1. Power it on. If it shows **Set up Wi-Fi**, join the hotspot shown (the QR code does it on a phone), open
   `http://192.168.4.1`, tap **Show code** on the panel, enter that code, and enter your Wi-Fi network.
2. For Claude, tap the **Claude** card and follow it (`docs/AGENT.md`). For Home Assistant, under **Set up**, tap **Show code**, then scan the QR code with a phone on the same network (the
   code is filled in; press Continue).
   Enter your Home Assistant address (the https one if it has one), tap **Open my Home Assistant profile**, create a
   long-lived access token named Panel, copy it, paste it, and tap **Connect**.
3. Say "Jarvis", wait for the red microphone, and ask something ("what time is it?", "turn on the kitchen light").

Home Assistant needs an Assist pipeline with speech to text and text to speech (Settings > Voice assistants). The
panel uses the preferred pipeline. If a voice turn fails, the panel says why in plain words ("Home Assistant has no
speech-to-text set up") on the screen and in `STATUS`.

Later, to change something on the phone page: Settings > **Set up from a phone** shows a new code and QR code. A
code works once, for 10 minutes. See [docs/SECURITY.md](docs/SECURITY.md) for what protects the page and what does
not.

The phone page shows the result of Connect ("Connected to Home Assistant at ... as ...", or what went wrong), a
**Test again** button, and once connected folds the form away behind **Change**.

The dashboard shown is Home Assistant's default one. If that is still Home Assistant's automatic dashboard, take
control of it (or make your own) first: the automatic one has no configuration to read.

## Console

Step by step over USB, for any computer: [docs/USB.md](docs/USB.md).

Commands work on the USB serial port (115200, any terminal) and on the network console (TCP 3232, which needs the
console key; `KEY` on USB shows it; every network command is signed, see docs/SECURITY.md). Use `tools/update.py`:

```
tools/update.py status  --host PANEL_IP --key-file console.key
tools/update.py command "SAY Hello" --host PANEL_IP --key-file console.key
tools/update.py update  dist/hapanel-vX.Y.Z-signed.bin --host PANEL_IP --key-file console.key
tools/update.py goback  --host PANEL_IP --key-file console.key
```

| Command | What it does |
|---|---|
| `STATUS` | one JSON line: version, slot, update state, previous firmware, why it last restarted, Wi-Fi, Home Assistant, voice state and the last turn's timings and error (no words, no audio), the link to the Wi-Fi co-processor since the start (`link_bad_reads` = arrived damaged, `link_late_reads` = thrown away because the one before was still being read, `link_no_answer` = requests without an answer, `link_restarts`), the dashboard (views, the view shown, cards, pictures, entities, a problem in words, which dashboard, forecast entries), the Home Assistant device link (`mqtt`), the tailnet (`tailnet`: state and 100.x address, never the key), the clock and backlight, memory (`heap_internal`, `heap_internal_min` = the lowest since start, `heap_internal_largest`; `heap_usable`, `heap_usable_min`, `heap_usable_largest` = the same without the 39 KB that DMA cannot reach, the figures to watch; `lvgl_internal`), `crashes` (crash resets in a row), `rtc_boots` (starts since the last power cut, from RTC memory). The log also has `MEM` lines: internal RAM after each start-up step, each time its lowest point drops by 4 KB (`MEM lower`), and each time the largest free block does (`MEM block`) |
| `VOLUME 0..100` | speaker volume (capped by `CONFIG_HAPANEL_SPEAKER_VOLUME_MAX`) |
| `WAKE ON` / `WAKE OFF` | the wake word |
| `ASK` | start a voice turn without the wake word |
| `SAY <text>` | speak a sentence through Home Assistant's text to speech |
| `PLAY <url>` | play a WAV or MP3 from a URL |
| `STOP` | stop what plays |
| `TONES` | a short test melody |
| `GOBACK` | restart into the previous firmware |
| `SIGNOUT` | forget the Home Assistant sign-in |
| `REBOOT` | restart |
| `AGENT ...` | network only: messages, sounds and requests to listen from an LLM (`docs/AGENT.md`) |
| `ASSISTANT HA` / `ASSISTANT OPENAI` | who answers after the wake word (OpenAI needs a saved key) |
| `AICONFIG <name> [value]` | OpenAI settings: `base` (API address), `chat`, `stt`, `voice`, `speech`; no value restores the default |
| `AIKEY REMOVE` | forget the OpenAI key |
| `TAILNET OFF` / `TAILNET FORGET` | leave the tailnet (keeping the panel's identity for later) / also forget that identity |
| `TAILNET <hex server or -> <hex auth key>` | USB only: join a tailnet (`-` for Tailscale itself) |
| `TAP <x> <y>`, `UI` | touch the screen at a point; name the screen shown (tests, remote help) |
| `VIEW <n>` | show dashboard view n (from 0), as if its tab were tapped |
| `CLOCK` | show the clock now |
| `SCREEN ON` / `SCREEN OFF` | the backlight, as Home Assistant's screen switch sets it |
| `WEBCODE` | USB only: a new setup-page code, like a touch on Show code |
| `WIFI <hex ssid> <hex password>`, `KEY` | USB only: try a Wi-Fi network (kept only if it works); show the console key |
| `TYPE <hex text>`, `AIKEY <hex key>`, `CRASHTEST` | USB only, for tests: type into the password field; save an OpenAI key; crash on purpose (the crash-loop guard) |

## Building

You need Docker. The build runs in Espressif's ESP-IDF 6.1 image.

```
openssl ecparam -name prime256v1 -genkey -noout -out ~/.config/hapanel/signing-key.pem   # once
tools/build.sh 0.1.0
```

This writes `dist/hapanel-v0.1.0.bin` (the app), `-signed.bin` (what updates send), `-factory.bin` (the same firmware
without the wake word, small enough for the factory slot) and `-flash.bin` (a whole flash image for a blank board or the
emulator: the app in the first update slot, which starts, and `-factory.bin` in the factory slot). The panel accepts only updates signed with the key it was built with.

A blank board is flashed once over USB. This writes the whole start of the flash, settings included, so use it only
on a board that has nothing to keep; after that, use `tools/update.py update`:

```
esptool.py --chip esp32p4 -p /dev/ttyACM0 write_flash 0x0 dist/hapanel-v0.1.0-flash.bin
```

The flash layout is in `partitions.csv`: factory 3 MB, two 6 MB update slots, NVS. The factory
image runs only when neither update slot does; it keeps the settings, and an update or `GOBACK` leads back.

## Tests

- `test/host/run.sh`: unit tests for the parts with no hardware (URL and OAuth building, Home Assistant messages,
  WAV reading and resampling, the dashboard model: configuration, layout, entity states, icons, markdown), with
  AddressSanitizer.
- `test/ha/`: a throwaway Home Assistant with Wyoming Whisper and Piper (`start.sh`, `setup.py`), and a host-side
  client that runs a voice turn the way the firmware does (`client.py`).
- `test/ha/dashboard.py`: gives the test Home Assistant its demo entities, `test/fixtures/dashboard.json` (invented
  names) as the default dashboard and `test/fixtures/dashboard-extras.json` as a second one.
- `test/tailnet/`: a throwaway Headscale and one Tailscale client in Docker (`start.sh`; `PEERS=45` for a tailnet of that many,
  `SECOND=1` for another server to move to), for the emulator's
  `tailnet` scenario. That scenario needs an image built with `test/tailnet/insecure.sdkconfig` added
  (`HAPANEL_SDKCONFIG_EXTRA`), because the test server's certificate comes from a private CA; never ship one.
- `test/emulator/`: the whole board in Espressif's esp-emu (P4, C6 Wi-Fi, display, codec, microphone and speaker):
  booting and the setup screen, updates and the way back, an update over the cable (`cable`), sign-in plus voice against the test Home Assistant, and
  the dashboard (`dash`: views, live states, a toggle from the screen, camera pictures; `dashshot`: pictures of every
  view of whatever dashboard the test Home Assistant has; `extras`: choosing a dashboard, thermostats, weather and
  navigation), and the panel as a Home Assistant device (`mqtt`: through
  Home Assistant, then an own broker with `MQTT_BROKER`/`MQTT_PASS`; `MQTT_LEAVE_ON=1` checks the last will), and
  the setup page in real browsers (`browser`: Chromium, WebKit as on an iPhone, and Firefox, from
  `test/emulator/browser_check.py` in Playwright's image, sign in through the actual form, use guarded forms, sign
  out, follow the QR link and sign in to Home Assistant in the browser). Scripted clients send whatever headers they
  are told to; only a browser shows what browsers send, so a release runs every scenario, `browser` included, on the
  exact image before it is sent.
- `test/host/run_ha_mqtt.sh`: the MQTT messages, in C and against the `server/` package.

## A display with somebody else's key

A display accepts network updates only from the key its firmware was built with. To move one to your own build, keeping
its Wi-Fi and settings, update it once over the USB cable: [docs/CABLE_UPDATE.md](docs/CABLE_UPDATE.md).

## Going back to the firmware that was there before

hapanel's updater writes whichever update slot it is not running from, so after two updates the firmware that
came before hapanel is gone from the panel; GOBACK then only switches between hapanel versions. To put that firmware
back, send its image with hapanel's own updater:

    tools/update.py update OTHER-FIRMWARE-signed.bin --host PANEL --key-file console.key --expect-mac MAC

This works when the image is an ESP-IDF app for this chip, signed with the same key hapanel was built with
(`HAPANEL_UPDATE_PUBKEY`), and ends with a signature trailer (the DER ECDSA P-256 signature padded to 72 bytes, one length byte, then the magic
`HAPSIG1` or `GSISIG1`), as tools/build.sh writes it. It lands in the other slot, boots pending verification, and must confirm itself, as any
update does. Settings survive: hapanel keeps its own settings in its own NVS namespace and only ever reads the
namespace named by `HAPANEL_IMPORT_NVS_NAMESPACE`, so the earlier firmware finds its Wi-Fi and keys where it left
them. Proven in the emulator (hapanel 0.3.0 to an earlier signed firmware, which booted and confirmed itself).

## Layout

```
main/            firmware
  main.c         start-up order
  display.c      panel, touch, backlight      ui.c       the status screen
  net.c          Wi-Fi, Ethernet, hotspot     web.c      the device's web page (Wi-Fi, sign-in)
  ha_auth.c      OAuth sign-in and tokens     ha_ws.c    the Home Assistant websocket
  assist.c       voice turns                  wake.c     microphone and wake word
  audio.c        ES8311 codec                 player.c   WAV/MP3 playback from URLs
  console.c      USB and network console      update.c   updates, confirmation, going back
  dash.c         dashboard data (config, states, pictures, taps)
  dash_ui.c      the dashboard screen         lv_mem_psram.c  LVGL's memory in PSRAM
  clock.c        time, clock, brightness      statusbar.c     the top bar's status items
  brightness.c   the brightness slider
  mqtt_link.c, mqtt_via_ha.c, panel_mqtt.c, ha_mqtt.c   the panel as a Home Assistant device
  agent.c, agent_ui.c, agent_req.c   an LLM's messages and requests to listen
  web_auth.c     the setup page's code and session
  oauth.c, ha_msg.c, wav.c, dash_model.c, ha_ws_table.c, json_depth.c, web_auth.c   pure logic with host tests
components/      libraries copied from tagged releases of a shared collection: tailnet (Tailscale and Headscale) on microlink.
                 Never edited here: tools/kit.sh checks them and copies a newer release
tools/           build, sign, update, fonts
test/            host tests, test Home Assistant, emulator, throwaway tailnet
docs/            USB.md, PHOTOS.md, CABLE_UPDATE.md, SECURITY.md, ROADMAP.md, TAILSCALE.md, HA-MQTT.md, HA-ENTITIES.md, WEAR.md
mcp/             the MCP server for an LLM (docs/AGENT.md)
spec/, server/   the Home Assistant device's command set, and a Python package that checks and drives it
```

## Licence

MIT: see `LICENSE`. Third-party parts keep their own licences: see `THIRD_PARTY.md`.
