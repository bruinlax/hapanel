# hapanel-mcp

An MCP server that lets an LLM use a hapanel display: show a message, speak, play a sound, and ask to listen. It runs
on your computer and talks to the panel's signed network console (firmware 0.11.0 or later). `../docs/AGENT.md` has the
protocol and what protects it.

| Tool | What it does |
|---|---|
| `notify` | a message in light markdown, with the panel's notification sound (chosen on the panel, or None) and, if you like, spoken words; it stays until dismissed |
| `speak` | says something aloud |
| `listen` | shows a prompt; after **Allow** on the panel it records until a pause and returns the words |
| `play_wav` | plays a WAV file from this computer |
| `panel_status` | whether the panel answers, whether the message was dismissed |
| `show_dashboard` | brings the Dashboard (a clock, and what is connected) to the front; silent |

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

## Tests

`uv run --isolated --extra test pytest tests` runs the server through a real MCP client against a fake panel.
`../test/emulator/emulate.sh agent OUT` runs the same client code against the real firmware in the emulator.
