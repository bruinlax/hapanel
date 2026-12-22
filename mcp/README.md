# hapanel-mcp

An MCP server that lets an LLM use a hapanel display: show a message, speak, play a sound, ask a question with choices to tap, ask to listen, and ask to see something through its camera. It runs
on your computer and talks to the panel's signed network console (firmware 0.11.0 or later). `../docs/AGENT.md` has the
protocol and what protects it.

| Tool | What it does |
|---|---|
| `notify` | a message in light markdown, with the panel's notification sound (chosen on the panel, or None) and, if you like, spoken words; it stays until dismissed |
| `speak` | says something aloud |
| `listen` | shows a prompt; after **Allow** on the panel it records until a pause and returns the words |
| `ask` | shows a question with 2 to 6 choices and returns the one that was tapped; `expired` after 2 minutes, or the time you give. Needs a panel with `AGENT ASK` |
| `look` | asks to see something: after **Allow** the person takes the picture on the panel and presses **Send**; returns it as an image. `waiting=true` fetches one they took by themselves |
| `watch`, `watch_picture`, `watch_stop` | after **Allow**, a picture every few seconds for up to 30 minutes, each fetched with `watch_picture` |
| `photos_add`, `photos_list`, `photos_get`, `photos_delete`, `photos_move` | the photos of the picture frame: files or folders from this computer, made ready and without their metadata |
| `brightness` | the screen's brightness: tell it, or set it from 1 to 100 |
| `photos_show`, `photos_settings` | the slideshow (start, stop, next, pause, one photo now), and its settings with the screen saver's |
| `play_wav` | plays a WAV file from this computer |
| `panel_status` | whether the panel answers, whether the message was dismissed |
| `show_dashboard` | brings the Dashboard (a clock, and what is connected) to the front; silent |
| `mascot_wear` | a hat for the mascot: `auto` (on holidays), `off`, or a name |

## Set up

The panel writes the whole configuration for you: open **Dashboard** on its screen and tap **Connect**, then open `http://<panel>/connect` on this
computer and enter the code. `../docs/AGENT.md` says what is in it. The rest of this section is for running it from this
folder instead, for example while changing it.

1. Get a key: the `HAPANEL_KEY` from that page (it can also be given in the environment under that name), or the console
   key, which can do everything: `KEY` on the USB console. Keep it in a file only you can read:
   `install -m 600 /dev/null ~/.config/hapanel/console.key`, then put the key in it.
2. Add the server to `.mcp.json`:

```json
{
  "mcpServers": {
    "hapanel": {
      "command": "uvx",
      "args": ["--from", "/path/to/hapanel/mcp[whisper]", "hapanel-mcp"],
      "env": {
        "HAPANEL_HOST": "192.168.1.50",
        "HAPANEL_KEY_FILE": "~/.config/hapanel/console.key",
        "HAPANEL_NAME": "Claude"
      }
    }
  }
}
```

The computer must reach the panel on TCP 3232. Guest Wi-Fi usually blocks that: use the same network, a cable, or
Tailscale on both (`../docs/TAILSCALE.md`) and the panel's 100.x address.

### Over USB only

Step by step, with what to do when it does not answer: [docs/USB.md](../docs/USB.md).

Plug the panel into the computer with a data cable: no network and no key. It is a standard USB serial port
(`/dev/ttyACM0` on Linux, `/dev/cu.usbmodem…` on a Mac, `COM3` on Windows), found by itself with `auto`:

```json
{
  "mcpServers": {
    "hapanel": {
      "command": "uvx",
      "args": ["--from", "/path/to/hapanel/mcp", "--with", "pyserial", "hapanel-mcp"],
      "env": {"HAPANEL_SERIAL": "auto", "HAPANEL_NAME": "Claude"}
    }
  }
}
```

On Linux the user needs to be in the `dialout` group (or use a udev rule). Only one program can hold the port: close
a serial monitor first. Everything works as over the network, and the panel still asks before it listens.

## Speech

- **Words to sound**: `HAPANEL_TTS_COMMAND` if set (words on stdin, writes the 16-bit WAV named by `{wav}`); otherwise
  the panel's Home Assistant; if that fails, `espeak-ng` when it is installed, or a Mac's `say` (not tested yet).
- **Sound to words**: `HAPANEL_STT_COMMAND` if set (reads `{wav}`, prints the words); otherwise faster-whisper on this
  computer: with the `whisper` extra, or with `HAPANEL_WHISPER=auto`, which lets uv install it at the first `listen` (the
  panel's own configuration does that). It downloads its model on first use (`HAPANEL_WHISPER_MODEL`, default `base`).
  With neither, `listen` returns the recording itself, which few models can hear.

## From a shell or a script: esp32dash

The same API without an MCP client. Install it with uv, or run it once with `uvx --from`:

```
uv tool install "git+https://github.com/bruinlax/hapanel#subdirectory=mcp"

esp32dash ask "Lunch?" "Pizza" "Salad" "Skip it"
esp32dash show "Build finished" --expires 30
esp32dash photos add ~/Pictures/summer beach.heic --start
esp32dash photos list
esp32dash photos delete beach.jpg
esp32dash photos set clock=on saver=photos-clock saver_after=300
esp32dash wear santa_hat
esp32dash brightness 60
```

It takes the display from the same `HAPANEL_HOST` and `HAPANEL_KEY_FILE`, or `HAPANEL_SERIAL=auto`. To set them once, put them in
`~/.config/hapanel/esp32dash.env`:

```
HAPANEL_HOST=192.168.1.50
HAPANEL_KEY_FILE=~/.config/hapanel/console.key
```

`ask` prints only the chosen text, and the display shows it for 5 s. Without an answer it says why on stderr, and the exit code is
3 (dismissed), 4 (no answer in time) or 1 (the display could not be used). `photos add` searches folders with their subfolders,
and sends each photo without its place, date and other metadata; the exit code is 1 when one was not added. `esp32dash --help`
and `esp32dash photos set --help` have the rest. Photos, `ask` and `wear` need firmware 0.15.0, `brightness` 0.15.1.

## Tests

`uv run --isolated --extra test pytest tests` runs the server through a real MCP client against a fake panel.
`../test/emulator/emulate.sh agent OUT` runs the same client code against the real firmware in the emulator.
