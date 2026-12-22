# Talking to the display over USB

Plug the display into a computer with a USB **data** cable. That is all it needs: no network, no key, no driver to install on a current Linux,
macOS or Windows. It shows up as a serial port. You can use it from a shell, from an assistant such as Claude, or by typing commands
in a terminal.

You need [uv](https://docs.astral.sh/uv/getting-started/installation/) and git on the computer.

## 1. Check that it answers

```
uv tool install "git+https://github.com/bruinlax/hapanel#subdirectory=mcp"
export HAPANEL_SERIAL=auto            # Windows PowerShell: $env:HAPANEL_SERIAL = "auto"
esp32dash status
```

It prints the firmware version, the network and what is connected. `auto` takes the first Espressif USB device; with several plugged in,
give the port instead (`HAPANEL_SERIAL=/dev/ttyACM0`). To keep the setting, put the line `HAPANEL_SERIAL=auto` in
`~/.config/hapanel/esp32dash.env`.

## 2. Use it from a shell

```
esp32dash show "Build finished"                 # a message; add --sound for the notification sound
esp32dash ask "Lunch?" "Pizza" "Salad"          # waits for a touch, prints the choice
esp32dash photos add ~/Pictures/summer --start  # a slideshow
esp32dash brightness 60
esp32dash --help                                # everything else
```

## 3. Use it from Claude (or another assistant with MCP)

Put this in the project's `.mcp.json`, then restart the assistant:

```json
{
  "mcpServers": {
    "hapanel": {
      "command": "uvx",
      "args": ["--from", "git+https://github.com/bruinlax/hapanel#subdirectory=mcp", "hapanel-mcp"],
      "env": {"HAPANEL_SERIAL": "auto", "HAPANEL_NAME": "Claude"}
    }
  }
}
```

Then ask, for example, "show 'hello' on the display". Listening and pictures still need a touch on **Allow** each time.
What the assistant can do: [mcp/README.md](../mcp/README.md).

## 4. Type commands yourself

Any serial terminal at 115200 works. One that needs no installation:

```
uvx --from pyserial pyserial-miniterm PORT 115200
```

| Computer | PORT |
|---|---|
| Linux | `/dev/ttyACM0` (`ls /dev/ttyACM*`) |
| macOS | `/dev/cu.usbmodem...` (`ls /dev/cu.usbmodem*`) |
| Windows | `COM3` or another number (Device Manager, Ports) |

Type a command and press Enter; Ctrl+] leaves. What you type may not show, and the display's log appears in between. Good ones to start with:

| Command | What it does |
|---|---|
| `HELP` | all commands |
| `STATUS` | everything about its state, as one line of JSON |
| `OPEN settings` | open an app: `home`, `dashboard`, `ha`, `photos`, `settings` |
| `VOLUME 20` | the volume, 0 to 100 |
| `WAKE OFF` | stop listening for "Jarvis" (`WAKE ON` to start again) |
| `WEBCODE` | a code for the setup page |
| `KEY` | the key for using it over the network. It allows everything: treat it as a password |
| `REBOOT` | restart |

The full table is in the [README](../README.md#console).

**Wi-Fi** is easiest on the screen (Settings, or the QR code it shows at first). Over USB, `WIFI` takes the name and the password as
hex, so that spaces and symbols survive. This asks for both and prints the line to paste into the terminal; that line contains the
password:

```
python3 -c "import getpass; print('WIFI', input('Network: ').encode().hex(), getpass.getpass().encode().hex())"
```

## 5. New firmware

A display accepts updates over its console, on USB as on the network, only when they are signed with the key its firmware was built with. If somebody else
built yours, make your own build ([README](../README.md#building)) and install it once with esptool, as described in
[CABLE_UPDATE.md](CABLE_UPDATE.md). That keeps the settings and leaves the running firmware as the way back. From then on
your signed builds install over the network ([README](../README.md#console)). `tools/update.py` also takes `--serial PORT` instead of
`--host` and `--key-file` (run it with `uv run --with pyserial`); updating that way has not been tried on a real display yet.

Do not write a `-flash.bin` image to a display that is in use: it erases the settings.

## If it does not work

| What you see | What to do |
|---|---|
| "no panel found on USB" | Try another cable: many only charge. Then the display's other USB socket, if yours has two. |
| "Permission denied" (Linux) | `sudo usermod -aG dialout $USER`, then sign out and in again. |
| "cannot open the panel's USB port", "busy" | Only one program can hold the port. Close the serial terminal, or the assistant that uses the display. |
| "no answer from the panel over USB" | It may be starting: wait half a minute. If that does not help, unplug it, wait a few seconds and plug it in again. |
| `esp32dash` uses another display | `HAPANEL_HOST` or `HAPANEL_SERIAL` is set elsewhere: look at the environment and at `~/.config/hapanel/esp32dash.env`. |

The cable gives full access, including to saved passwords: see [SECURITY.md](SECURITY.md#what-is-readable-over-usb).
