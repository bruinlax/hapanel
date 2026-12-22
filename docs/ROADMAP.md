# Roadmap

## Milestone 1: "Jarvis answers out loud" (this release)

- Status screen at 1024 x 600: Wi-Fi, the Home Assistant link, what it heard, what it answered.
- Wi-Fi from settings already on the device, or a setup hotspot with a small web page.
- Sign in to Home Assistant from a phone (OAuth authorization code, no typed token). The device keeps the refresh
  token and renews its own access tokens.
- "Jarvis" wake word on the device (ESP-SR WakeNet9). Speech goes to the Assist pipeline over the websocket. The
  answer is fetched as WAV and played through the ES8311.
- `PLAY <url>` for WAV, and `SAY <text>` through Home Assistant's text to speech.
- Signed over-the-network updates, automatic return to the previous firmware, and `GOBACK`.
- Serial and network console with `STATUS`.

## Milestone 2: the dashboard

The goal is to show a Home Assistant dashboard natively in LVGL, without a browser, reusing the websocket that
already carries Assist.

### Data

- Read the dashboard with `lovelace/config` (with `url_path` for a named dashboard, or none for the default). The
  config is JSON: views, then sections or cards.
- Get live state with `subscribe_entities`. Home Assistant sends compressed state: a full set first (`a`), then
  changes (`c`) and removals (`r`). Keep a small entity store in PSRAM, keyed by entity id, holding only the
  entities that the current view uses.
- Send actions with `call_service` (`light.toggle`, `climate.set_temperature`, and so on).
- Get camera snapshots from `/api/camera_proxy/<entity>` with the bearer token, as JPEG. Decode them with
  `esp_new_jpeg` (already a dependency) or the P4's hardware JPEG decoder, and refresh them slowly (every 10 s or
  on tap).

### Where it fits in the code

- `ha_ws.c` already carries request/response calls and event handlers by id. It needs one more feature: a handler
  that stays registered for a subscription and is sent again after a reconnect.
- New modules:
  - `dash_config.c` parses `lovelace/config` into a small card tree. It is pure and gets host tests, like `ha_msg.c`.
  - `entities.c` holds the entity store and applies `subscribe_entities` messages. It is also pure and host-tested.
  - `dash_ui.c` renders the cards. It has one function per card type, and each card subscribes to the entities it
    shows.
- The status screen stays as a page of its own, reached by a swipe or the top-bar icon. The privacy rules for the
  microphone icon apply on every page.

### Card types, in order

| Card | Native rendering |
|---|---|
| `tile` | icon, name, state; tap = the entity's default action |
| `button` | large icon and name; tap action |
| `entities` | rows of name and state, with toggles for switch and light rows |
| `glance` | a grid of small icon, name and state cells |
| `grid`, `sections`, `vertical-stack`, `horizontal-stack` | LVGL flex/grid containers |
| `heading` | a title row with optional badges |
| `markdown` | a basic subset: headings, bold, lists, line breaks; templates rendered by Home Assistant through `render_template` |
| `light` | an arc for brightness, with a tap to toggle |
| `thermostat` | done (0.9.0): the target in a dial, the current temperature, what it is doing, - and +; mode buttons and changing two set points are still to come |
| `sensor` | value and unit, plus an optional small line graph from `history/history_during_period` |
| `gauge` | an LVGL arc or scale with severity colours |
| `weather-forecast` | done (0.9.0): condition, temperature, humidity and wind, five days (or hours) from `weather/subscribe_forecast` |
| `picture-glance`, `picture-entity` | camera or picture snapshot with entity icons over it |
| anything else | a labelled placeholder ("Unsupported card: custom:foo") of the card's size |

Icons come from the `mdi:` names in the config. The whole Material Design Icons font is too big (about 7,000
glyphs), so `tools/make_fonts.sh` generates the icons used by the default domains plus a fallback glyph. A later
option is an icon fetched on demand and rendered from the SVG path.

### Limits to keep

- Memory: one view at a time, with entity state for that view only.
- A view with more cards than fit scrolls.
- Long text is cut with an ellipsis, never clipped.
- Theme colours come from the Home Assistant theme when it is simple to read (`frontend/get_themes`), otherwise from
  a dark default.

## Music and other audio formats

Built: the codec runs at 48 kHz; `PLAY` takes WAV or MP3 (minimp3, about 17 KB of flash; Espressif's
`esp_audio_codec` was measured at about 56 KB for MP3 alone) and decodes as it downloads into a 1.5 s ring in PSRAM;
`STOP` and the MQTT `stop` command end it. The microphone is decimated to 16 kHz through a 72-tap anti-alias filter.
Still to do:

- **A better resampler**: WAV and MP3 at 44.1 or 22.05 kHz reach 48 kHz by linear interpolation, which softens the
  top octave a little (about -3 dB at 15 kHz from 44.1 kHz). A polyphase filter would fix that.
- **Talking over music**: the wake word is ignored while something plays (the microphone hears the speaker). Echo
  cancellation (ESP-SR's AFE) would let "Jarvis" interrupt a song.
- **AAC and FLAC**, if a source needs them; internet radio (reconnects, ICY metadata).
- **An external amplifier**: a second I2S output on free header pins for a bigger speaker (a PCM5102A DAC and a
  TPA3118 amplifier, or a MAX98357A, need no setup over I2C).
- **A media player in Home Assistant**: let Home Assistant play to the panel. The simplest route is to implement the
  ESPHome native API's media player. The cleaner route is to expose a small HTTP "play this URL" endpoint and a
  custom integration. Either is real work. Streams (internet radio) also need buffering and reconnects.

## Direct-LLM hooks (optional)

Home Assistant already lets Assist use an LLM (OpenAI, Anthropic, Google, Ollama) as the conversation agent. Pick
that in the pipeline and the panel needs no change. Options beyond that:

- **Choose the pipeline on the device**: a setting that passes `pipeline` in `assist_pipeline/run`, for example a
  "smart" pipeline with an LLM and a "fast" local one.
- **Follow-up without the wake word**: when `intent-end` says `continue_conversation`, start recording again right
  after the answer is played. The code already keeps `conversation_id` for 5 minutes.
- **Show more than speech**: show the LLM's longer answer (markdown) on screen while speaking a short version.
- **Direct API**: talk to an LLM directly, skipping Home Assistant. This is kept out on purpose, because it would
  need an API key on the device and would bypass Home Assistant's control of what the assistant may do.

## Tailscale

Built as an optional, off-by-default feature; see `TAILSCALE.md` for what works, what does not and what it costs.

## Flash room

The app may be 6 MB, the size of an update slot. The 3 MB factory slot holds a second build of the same sources without
the wake word and without faces of your own (`HAPANEL_SLIM`, 2.33 MB with 0.14.7, against 3.13 MB). `tools/build.sh` fails when
either is too large. When the factory image gets too big, leave more out of it with `HAPANEL_SLIM`; keep setup, updates,
`GOBACK`, Tailscale and Home Assistant, so that a display that falls back to it can still be reached.

## Publishing

The public repository starts as a fresh, squashed export, not as this repository with its history: early commits
here carry test-only container labels and wording that do not belong in public. `tools/export-public.sh OUT_DIR`
makes that tree (one commit, `test/tailnet/insecure.sdkconfig` left out, and refused if any of those words remain)
and publishes nothing.

## Next: the Dashboard and its assistants

Not built yet, except where it says so (docs/AGENT.md is what is). The assistants' side stays small on purpose: a **message
box** (`notify`) and an **input box** (`ask`), and little else. No layouts, no apps sent from a computer. What an
assistant puts on the screen lives in memory only and is gone after a restart.

### Input box: answer by voice

`ask(question, choices, allow_voice=True)` and `AGENT ASK` are built for touch (docs/AGENT.md, A question with choices). Not
yet: the **Answer by voice** button. `ask` accepts `allow_voice`, and the panel does not offer it. It would record until a
pause, as `listen` does after Allow, and return the words; the tap on that button is the consent, so it needs no second Allow.

### Maybe: one picture in a message

At most one picture in a message box, above the text. The MCP server on the computer fetches it from a URL or a file,
scales it to fit and sends it as JPEG over the sealed upload the panel already has (`AGENT BEGIN/PUT`); the panel never
fetches from the internet itself. It decodes JPEG already, for Home Assistant's cameras.

### The wake word for assistants

"Jarvis" answered by a connected assistant: docs/VOICE.md, Next.

### The camera

`look`, `watch` and "Show the assistant something" are built (docs/AGENT.md, Camera). Later:

- A Camera app of its own on Home: the live picture and a shutter, without an assistant.
- Saving pictures: on the panel for a while, or to a computer, chosen each time.
- The sensor's full 1920 x 1080 for `look` (its registers are published, but not tried on this board), and other focus distances.

### Smaller

- Rename an assistant's key on the panel and the page; the time zone on the phone's setup page as well as in Settings.
