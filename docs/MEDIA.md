# Media playback beyond the voice reply (design, not built)

Music-rate output, the microphone decimated back to 16 kHz and MP3 decoding are being built separately. This page
covers what remains: the panel as a Home Assistant `media_player`, transport controls on the panel, an optional
external amplifier, and echo cancellation so the wake word survives a loud speaker. Nothing here is built yet.

Marks: **[S]** from the sibling board's schematic (JC1060P470C, see below), not checked on a JC1070;
**[F]** what this firmware does today; **[I]** inference or estimate, not measured.

## 1. A `media_player` in Home Assistant

### What MQTT can give

Home Assistant's MQTT discovery has no `media_player` platform. Over MQTT the panel can only offer separate
entities, and it already offers some of them [F]: `volume` (number), `say` (notify), `play` (a URL command).
The missing pieces fit the same declaration (`spec/ha-mqtt.json`):

| Entity | Kind | Does |
|---|---|---|
| Media state | sensor | `idle` / `playing` / `paused` / `buffering`, with title, URL host, position and duration as attributes |
| Pause, Resume, Stop | buttons | transport |
| Play URL | text | the existing `play` command as an entity, for dashboards |

This is enough for automations and dashboard buttons. It is not a `media_player`: Home Assistant's media browser,
`media_player.play_media`, TTS "announce" to a target player, Music Assistant and media cards cannot address it.

### What a small integration adds

A custom integration (in the `server/` package, installed as a custom component) that creates one `media_player`
entity per discovered panel, talking to it over the same MQTT topics. No new protocol on the panel:

- `play_media`: resolves `media-source://` IDs with Home Assistant's own media source helper, which returns a signed
  http(s) URL the panel can fetch, then publishes `play`. Supports `announce` (duck or pause music, speak, resume).
- `media_pause`, `media_play`, `media_stop`, `volume_set`, `volume_mute`: map to the commands above.
- State, title and position come from the media state sensor's topic.
- Supported features are declared from what the panel announces, so an older firmware shows fewer controls.

Alternatives considered:
- **DLNA renderer on the panel**: Home Assistant's `dlna_dmr` would create a `media_player` with no integration
  of ours. But it needs SSDP, a UPnP SOAP/XML server and event subscriptions on the device. That costs more flash
  than is left in the factory slot, and it adds a second unauthenticated LAN service. Not proposed.
- **Snapcast client**: synchronised multi-room playback, but it needs a Snapcast server and a FLAC/Opus decoder.
  A later option if several panels should play one stream.

### For a remote-control app

A phone or TV app should drive the `media_player` entity through Home Assistant: one control surface,
authenticated, with no second key on the panel. Talking to the panel's console directly needs the console key,
and is right only for tools on the owner's own computer.

## 2. Transport controls on the panel

- A **now-playing strip** above the dashboard while something plays: title (or the URL's file name), elapsed
  time, pause/resume, stop, and a volume slider. It slides away 10 s after playback ends.
- The status bar shows a small note icon while media plays; tapping it brings the strip back.
- Voice: "stop", "pause" and "resume" during playback are handled locally, without a round trip to Home Assistant.
  Any other speech ducks the music for the turn, then the music resumes.
- **Pause on a stream**: stop reading the HTTP body and keep the socket open. TCP flow control holds the server
  back. If the server drops the connection while paused, resume with a `Range:` request when the first response
  had `Accept-Ranges: bytes`, else restart from the beginning and say so on the strip.
- The strip and the MQTT/`media_player` state come from one player state machine, so the screen, Home Assistant and
  a remote never disagree.

## 3. An external amplifier for a bigger speaker

### What the board has

- The speaker plug (2-pin MX1.25) is driven by an **NS4150 3 W mono class-D amplifier** from the ES8311's
  differential output, enabled by GPIO 11 [S][F]. A bigger passive 4 or 8 ohm speaker on that plug works today,
  but the output is still 3 W at most.
- No line-out, headphone or I2S connector [S].
- The **26-pin "Expand IO" header** [S] carries 3.3 V (pins 1, 3, 18), 5 V output (2, 4), GND (5, 6, 16), the
  shared I2C bus (SDA 21, SCL 23), the C6's UART and two C6 control pins. It also carries eleven P4 GPIOs:

| Header pin | 7 | 9 | 11 | 13 | 15 | 17 | 19 | 20 | 10 | 12 | 14 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| P4 GPIO | 1 | 2 | 3 | 4 | 5 | 20 | 32 | 33 | 47 | 46 | 45 |

  None of the eleven is used by this firmware [F] (`main/board.h`: I2C 7/8, backlight 23, codec I2S 9/10/12/13/48,
  amplifier enable 11, Ethernet 28-35 and 49-52). **Not verified on a JC1070**: whether the header is fitted, and
  that the pin numbering matches the sibling board. Check with a meter before connecting anything.
- **[I]** GPIO 2-5 default to the P4's pad JTAG on some configurations. They are safe to use as plain GPIO while
  USB-JTAG is the debugger, but prefer the others first.

### Proposed wiring

The P4 has three I2S controllers; the codec uses I2S1 [F]. An external amplifier gets **I2S0** as a TX-only master
at the same rate as the codec, on header pins:

| Signal | GPIO | Header pin |
|---|---|---|
| BCLK | 20 | 17 |
| LRCLK / WS | 32 | 19 |
| DATA | 33 | 20 |
| Amplifier enable / PDN | 47 | 10 |
| Fault / status input (optional) | 46 | 12 |
| I2C control (if the amp has it) | shared SDA/SCL | 21, 23 |

Amplifier choices:
- **TAS5805M** (stereo 2 x 23 W, or mono PBTL ~45 W, from 4.5-26.4 V): I2C-controlled with DSP (EQ, limiter). Its
  addresses 0x2C-0x2F do not clash with the touch controller (0x5D) or the codec (0x18). It needs its own supply
  (for example 12-24 V); the board's 5 V output is too weak.
- **MA12070** (2 x 80 W class, 4-26 V): also I2C-controlled, similar wiring, more power than a panel-sized box
  needs.
- **MAX98357A** or **PCM5102A + powered speaker**: no I2C, the simplest to start with. The PCM5102A gives line level
  for an existing powered speaker.

Firmware shape: a Kconfig option `HAPANEL_EXT_AMP` (default off) that selects the amplifier type and pins. The
player writes each block to both I2S0 (external) and I2S1 (codec, with the NS4150 kept off), so the codec's DAC
path still exists for echo cancellation's reference. Both controllers run from the same audio PLL [I], so they
cannot drift apart. Volume goes to the amplifier's DSP when it has one, else digital gain.

## 4. Echo cancellation so the wake word still works

Today the microphone listens while the speaker is quiet; during a reply the wake word is not used [F]. With music
playing loudly the wake word engine hears the music. ESP-SR's audio front end (AFE) can subtract it:

- **Input**: the microphone and a reference channel of what is being played, at 16 kHz. Format `"MR"` (one mic,
  one reference).
- **Reference**: in software, from the player's own output, resampled to 16 kHz and delayed to match the speaker
  path. The ES8311 has a single ADC, so a hardware loopback would cost the microphone channel. The fixed delay
  (I2S DMA depth plus the amplifier) is measured once per output (internal speaker, external amp) and stored.
- **Algorithm**: the low-cost frequency-domain AEC, not the high-performance linear AEC. On the P4 the
  high-performance mode with SR has known issues (esp-sr issue 267) [I].
- **Cost [I, to be measured]**: about 15-25 % of one core at 16 kHz mono, and 100-200 KB, which goes in PSRAM.
  Internal RAM stays the scarce resource: only the AFE's per-frame buffers (a few KB) need to be internal.
- **Expectation [I]**: AEC removes the linear echo well but not speaker distortion. With a small speaker driven
  hard, ducking the music by 10-15 dB on the wake word's first syllable, or capping volume while listening,
  still helps.
- **Proof before release**: the emulator can feed a known music track as both speaker output and (delayed,
  attenuated) microphone input, plus a spoken wake word. Pass when the wake word fires at the same rate as in
  silence, with no false wakes from the music alone over 10 minutes.

## Order

1. MQTT media state + pause/resume/stop (small, uses the new player).
2. The now-playing strip on the panel.
3. The `media_player` integration in `server/`.
4. AEC, proven in the emulator, then on the device.
5. External amplifier option, after the header is checked on a real board.

Source for [S]: the unofficial Guition ESP32-P4 repository's JC1060P470C_I_W_Y schematic and specification
(github.com/p1ngb4ck/unofficial_guition_esp32p4_repo). No JC1070P470C schematic has been published.
