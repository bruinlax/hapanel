# Working on hapanel

This is a small, standalone firmware meant to be published. Keep it that way.

- **Readable first**: plain C. Each module does one job and starts with a comment saying what it does. Avoid clever
  abstractions.
- **Few dependencies**: ESP-IDF plus the components in `main/idf_component.yml`. A new dependency needs a reason in
  the change.
- **No personal or site data**: no addresses, host names, people, keys or tokens in the source, tests or docs. Test
  fixtures use example values (`192.168.1.50`, `homeassistant.local`).
- **Privacy rules**:
  - Never log or display a Wi-Fi password, a token, audio, or what was said or answered. `STATUS` gives lengths and
    timings only.
  - The microphone icon shows only while recording after the wake word.
- **The way back must keep working**:
  - A new image confirms itself only when the screen is up and the network console is listening (`update.c`).
  - Do not weaken that check, the 180 s limit, or `GOBACK`.
  - Before changing the update path, run `test/emulator/emulate.sh update`.
- **Pure logic gets host tests**: `oauth.c`, `ha_msg.c` and `wav.c` build without ESP-IDF. Keep new parsing code
  the same way and add it to `test/host`.
- **Screen**: 1024 x 600 landscape. Nothing may be clipped. Use Material Design Icons through `main/icons.h` (add
  glyphs with `tools/make_fonts.sh`), no emoji. No marketing or architecture text on screen.
- **Build** with `tools/build.sh` (Docker, ESP-IDF 6.1). The partition table must not change: devices in the field
  update over the air and keep their layout.
