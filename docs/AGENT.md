# Agents: an LLM on the panel

An LLM on a computer can show a message on the panel, speak, play a sound, ask a question with choices to tap, and ask to listen, through the MCP server in
`mcp/`. It needs no Home Assistant: that is a separate app on the same panel. The firmware part is `main/agent.c` (commands and recording), `main/agent_ui.c` (the screen), `main/agent_choose.c` and
`main/agent_choose_ui.c` (a question with choices) and `main/agent_req.c` (parsing, host-tested).

## Connecting an assistant

On the panel open **Dashboard** and tap **Connect** (or Settings > Dashboard > **Connect an assistant**). It shows a QR code
and a six-digit code. Any MCP client works; Claude Code and Claude Desktop are the examples here.

- **On the computer that runs the assistant**, open `http://<panel>/connect` and enter the code. Give the assistant a name
  and press **Add an assistant**: the page shows its configuration for `.mcp.json` (Claude Code), Claude Desktop's config
  file or any other MCP client: **Copy**, or **Save as a file**. The computer needs
  [uv](https://docs.astral.sh/uv/), and nothing from this repository.
- **On a phone** on the same Wi-Fi, scan the QR code. The same page has a box that **shows a message on the panel** at once,
  with no computer or Claude involved, and the configuration to copy over to a computer. The Claude app on a phone cannot use
  the panel itself: it only takes MCP servers with a public https address.

The configuration has the address the page was opened at. When the panel is on a tailnet there is a second one, with its 100.x
address, for a computer that is on another network (`TAILSCALE.md`).

What the configuration does: a few lines of Python fetch the MCP server from the panel (`/hapanel_mcp.zip`, packed from `mcp/`
into the firmware, so the two always match), check its SHA-256 against the one in the configuration, keep it under
`~/.cache/hapanel`, and run it. With another SHA-256 it stops. (uv has a syntax for a hash in a package's address, but
uv 0.11.16 runs the package without a word when the hash is wrong; so the lines check it themselves.) After a firmware update that
changes the MCP server, a computer keeps the one it has; copy the configuration again to get the new one.

**The key in it** is that assistant's own, not the console key. It allows `AGENT` commands and `STATUS`, and nothing else:
no settings, no restart, no updates, no taps. The panel keeps 8. Each is listed on the page and in Settings > Dashboard, with
when it was last used, and **Remove** stops it at once (an open session ends with its next command); **Remove all** stops
every one. Anyone who has a key and can reach the panel can show things on it, speak, and ask to listen, so do not commit it.
The single key of 0.12 and before is kept as "First connection".

The page is plain http, like the rest of the setup page. Someone who controls the Wi-Fi could read the key or change the
configuration on its way to you. Open it on a network you trust, or over the tailnet, where it is encrypted.

## Nothing is kept

Messages, prompts, recordings and the list of connected assistants are in memory only: a restart clears them, and the
panel stores nothing about their use. What is stored is settings: the assistants' keys and names, Wi-Fi, and the like.
The panel writes no crash dumps (`CONFIG_ESP_COREDUMP_ENABLE_TO_NONE`), so a crash leaves nothing behind either.

## The microphone sign

Whenever the microphone may hear, the microphone in the status bar (on every screen) says so (`main/privacy.h`):
an ear while it listens for the wake word (the sound stays on the chip, frame by frame), and a red microphone while
sound is kept or sent. It is enforced where the microphone is read, not by each feature: the
microphone is not read until the sign is drawn, sound is kept only when the red sign was up before it was heard, and
recording turns the screen on first. With the wake word off and nothing recording, the microphone is not read at all,
and the bar shows it crossed out. STATUS has `privacy.microphone`: `off`, `listening` or `recording`. The camera
goes through the same place (Camera, below).

**Mute** (Settings > Panel, or `MUTE ON|OFF` on the USB or full console; never with an assistant's key) stops it at the
lowest level: the microphone is not read, the codec's input is muted as well, a request to listen is refused with
`muted`, and the wake word does nothing. The bar shows the microphone crossed out in yellow. It stays muted after a
restart.

## The prompt

A request to listen shows two parts that cannot be mixed up: at the top, the assistant's question in a card headed
"<name> asks"; at the bottom, the panel's own band with a lock, "allow the microphone for one answer?", with **Deny**
and **Allow**. The prompt waits for its answer: it has no time limit unless the assistant gives one (`"expires"`, in
seconds); an assistant that stops waiting takes it off the screen. After Allow the band turns red ("Recording: speak
your answer now") and waits up to 10 s for speech; when it ends, the band says how for 3 s (Sent, Nothing heard,
Denied, No answer in time, Cancelled).

## A question with choices

`AGENT ASK` shows a question with a large button for each of 2 to 6 choices, and a small **Dismiss**. It uses no
microphone and makes no sound. The tapped button lights up for a second, then the question closes; `AGENT STATE` has the
number of the choice. It closes after 2 minutes, or the time the assistant gives. As with Allow, a touch in the first
second does not count and the network console's `TAP` cannot choose; on USB it can. There is one prompt at a time: while a
question or a request to listen waits, another is refused with `busy`. The question is wiped from memory when it closes,
and the log never has it or the answer.

The MCP tool is `ask(question, choices)`. Without an assistant, from a shell or a script (`esp32dash`, see `mcp/README.md`):

```
HAPANEL_HOST=192.168.1.50 HAPANEL_KEY_FILE=~/.config/hapanel/key esp32dash ask "Lunch?" "Pizza" "Salad" "Skip it"
HAPANEL_SERIAL=auto esp32dash ask "Lunch?" "Pizza" "Salad" "Skip it"
```

It prints the chosen text and shows it on the panel for 5 s; `esp32dash ask --help` has the options and exit codes.

## Notification sound

A message can ask for a sound (`"sound": true`). The panel plays the one chosen in **Settings > Dashboard >
Notification sound**: Chime (the default), Bell, Soft, or None, which keeps every message silent whatever it asks. The
main volume is in Settings > Panel. On the console: `SOUND none|chime|bell|soft`; STATUS shows it as `agents.sound`.

## Over USB

Every `AGENT` command also works on the USB console, with no key: the cable is physical access, the same as the
console key. Nothing is sealed there. Uploads go as `AGENT PUT64 <offset> <base64>` (up to 600 bytes a line, lines up
to 1100 characters), and a recording comes back with `AGENT GET64 <id> <offset>` as `BLOB64 <n> <base64>`. The panel's
log shares the port, so a client reads replies by their first word (`OK`, `ERR`, `ACK`, `BLOB64`, `{`). The MCP server
does this with `HAPANEL_SERIAL=auto` (`../mcp/README.md`). The Dashboard shows such a program as "<name> (USB)".

## Consent

- **Every recording needs a finger on Allow.** A request only draws a prompt: who asks, why, and for how long. The
  microphone's sound is not kept until Allow is pressed. No setting allows it in advance.
- The network console's `TAP` cannot press Allow. On USB it can: physical access is full access (`SECURITY.md`).
- Allow does nothing in the prompt's first second, so that a finger meant for something else does not press it.
- A prompt closes after 30 s. After Deny, new prompts are refused for 30 s.
- While it records, the screen says so with a red microphone, and Done and Cancel. It ends at a 2 s pause, or
  after the time the prompt named (60 s at most).
- The recording is held in memory until the computer has fetched it, for 2 minutes at most, then overwritten.
- The name on the prompt is what the sender calls itself. What is certain is only that it holds one of the panel's keys. A message sent from the phone page says "From a phone".

## Camera

The display has a camera at its front. An assistant can ask for a look through it, and you can show it something
yourself. (`main/agent_look.c`; who may look and when is `main/look_rules.c`, host-tested; the camera is `main/camera_dev.c`.)

- **One picture** (`look`). The panel shows who asks and why, with **Not now** and **Allow**. After Allow you see the live
  picture, large and mirrored, so that you can hold the thing up; **Take picture**, or **In 3 s** when your hands are
  full. Then the picture stands still, not mirrored: it is the very JPEG that would be sent. **Send**, **Again** or
  **Cancel**. The assistant gets nothing, not even word that there is a picture, before Send.
- **A watch** (`watch`), for "see what I am working on": allowed once, for the minutes on the prompt (30 at most), with a
  picture every so many seconds (2 at least). The live picture, the time left and the number of pictures sent stay on the
  screen, with a large **Stop**, which works at once, and **Pause**. A pause does not make the watch longer.
- **Show the assistant something**, on the Dashboard while an assistant is connected: the same, started by you. The picture
  waits in memory for 5 minutes at most; tell the assistant to look (`look` with `waiting=true`). The panel says who got
  it and when.

What protects it:

- The camera is off unless its live picture and the red **CAMERA ON** sign are on a lit screen. The sign is drawn before the
  camera starts and goes after the sensor has confirmed that it stopped (`main/privacy.h`). Screen off, a message or a
  question in front, or the watch put aside: the camera is off and the watch waits. This board has no switch for the
  sensor's power: off means in standby, sending nothing. STATUS has `privacy.camera`: `off` or `on`.
- Allow, Take picture, Send and "Show the assistant something" need a finger; a `TAP` from the network does not count (on USB
  it does, as everywhere). Allow does nothing in its first second. Cancel, Stop and Not now always work.
- Pictures are in memory only and leave only sealed, on the console connection of the assistant that asked: another key
  gets `no-picture`. They are overwritten once fetched, thrown away, or not fetched within 2 minutes. The log says that a
  picture was taken and its size, never why.
- One use at a time. After **Not now** no new request for 30 s. It ends when the assistant says `BYE`, is silent for 2 minutes,
  or its key is removed. There is no sound.
- **Settings > Dashboard > Camera for assistants**, off: every request is refused (`camera-off`), and what is going on ends.
  This has nothing to do with Home Assistant, which never gets this camera's pictures.

A picture is 1280 x 720, JPEG quality 85 (75 for a watch). The panel sets exposure and white balance itself and keeps to
whole periods of the mains frequency, so that lamps make no bands: 60 Hz for a time zone in the Americas or none, else 50 Hz. The lens
has no focus motor.

## Commands

On the network console, with an assistant's key or the console key, each line signed as every other (see `main/console.c`); or on the USB console with no key (see Over USB). Replies are one line; a refusal is
`ERR <word>`.

| Command | Reply | |
|---|---|---|
| `AGENT BEGIN <bytes>` | `OK` | start an upload, 2 MB at most |
| `AGENT PUT <offset> <n>` + sealed bytes | `ACK <offset + n>` | the next part, n at most 4096 (network) |
| `AGENT PUT64 <offset> <base64>` | `ACK <offset + n>` | the next part, up to 600 bytes (USB) |
| `AGENT SHOW` | `OK <id>` | show the uploaded JSON: `from`, `title`, `text` (markdown, 4000 bytes), `sound` (true: the panel's notification sound), `expires` (seconds until it closes by itself; none or 0: it stays until dismissed) |
| `AGENT SAY` | `OK <id>` | speak `text` (1000 bytes) through Home Assistant |
| `AGENT PLAY` | `OK <id>` | play the uploaded WAV |
| `AGENT LISTEN` | `OK <id>` | ask to listen: `from`, `text` (why), `seconds` (1 to 60), `expires` (seconds; none or 0: it waits for an answer). `ERR muted` while muted |
| `AGENT ASK` | `OK <id>` | ask a question: `from`, `text` (one line, 200 bytes), `choices` (2 to 6 strings, one line, 40 bytes each), `expires` (seconds; none: 120, 0: it waits for an answer). `ERR busy`, `bad-text`, `no-text`, `bad-choices`, `bad-expires` |
| `AGENT LOOK` | `OK <id>` | ask for one picture: `from`, `text` (why; one line, 200 bytes), `expires` (as for `ASK`), `client` (the 8 hex digits of `HERE`: it ends when that program goes). `ERR busy`, `camera-off`, `refused-recently`, `picture-waits` (one the person took is there: fetch that), `bad-…` |
| `AGENT WATCH` | `OK <id>` | the same with `minutes` (1 to 30) and `every` (seconds, 2 or more); `client` is needed |
| `AGENT PIC <id> <n> <offset>` | `BLOB <n>` + sealed bytes | part of picture `n`, up to 16 KB (network). `ERR no-picture`, `newer-picture` |
| `AGENT PIC64 <id> <n> <offset>` | `BLOB64 <n> <base64>` | the same, up to 600 bytes (USB) |
| `AGENT PHOTOS ...` | | the picture frame: list, add, show, delete, settings ([PHOTOS.md](PHOTOS.md)) |
| `AGENT STATE` | JSON | `listen`: `asking`, `denied`, `expired`, `recording`, `ready`, `silent`, `failed`, `cancelled`; `ask`: `id`, `state` (`none`, `asking`, `picked`, `dismissed`, `expired`, `cancelled`), `choice` (from 1; 0: none picked); `message`; `speaker`; `look`: `id`, `kind` (`look`, `watch`, `show`), `state` (`asking`, `live`, `countdown`, `taking`, `review`, `sent`, `watching`, then `fetched`, `refused`, `cancelled`, `expired`, `stopped`, `gone`, `failed`), `paused`, `left` (seconds), `sent`, `picture` (`n`, `bytes`, `width`, `height`; zeros until it may be fetched); `camera`: allowed in Settings |
| `AGENT GET <id> <offset>` | `BLOB <n>` + sealed bytes | part of a recording: 16 kHz, 16-bit, mono, no header (network) |
| `AGENT GET64 <id> <offset>` | `BLOB64 <n> <base64>` | the same, up to 600 bytes (USB) |
| `AGENT DROP <id>` | `OK` | fetched: wipe it (a recording or a picture) |
| `AGENT CANCEL <id>` | `OK` | take the prompt or the question back, stop and wipe the recording, or end the look or the watch |
| `AGENT HERE <8 hex> <unix time> <name>` | `OK` | this program is connected (again within 2 minutes, or it is dropped) |
| `AGENT BYE <8 hex>` | `OK` | it stops |
| `AGENT WEAR auto\|off\|<name>` | `OK` | what the mascot wears, kept (`WEAR.md`); STATE has `wear` |
| `AGENT BRIGHTNESS [<1-100>]` | `OK <percent>` | the brightness of the screen; with a number, sets it first and wakes the screen (`APPS.md`) |
| `AGENT FOCUS` | `OK` | the Dashboard to the front, and the screen on (a message or prompt on the screen stays) |

A sealed part is a 12-byte random nonce, the AES-256-GCM ciphertext and its 16-byte tag. The key is HMAC-SHA256 of
`agent-seal` under the console session's key. The additional data is `put <offset> <n>`, `get <id> <offset> <n>` or `pic <id> <picture> <offset> <n>`, so a
part cannot be moved, or used in another session. The sizes, states and timing of all this can still be seen on the
network, and replies other than the parts are not signed.

## Markdown

`# ` `## ` `### ` headings, `- ` bullets, `**bold**`, and plain lines. HTML tags are dropped. The fonts have ASCII, `°` and `•`; the
MCP server turns other characters into the nearest of those.

## The Dashboard

The Dashboard app is the clock on a solid green circle, #00FF00 while an assistant is connected and a deeper green while idle, and a line saying what is connected: `MCP: Claude Code (100.100.0.11)`, the name and the
address it connects from. The MCP server says `AGENT HERE <id> <time> <name>` when it starts and every 45 s, and
`AGENT BYE <id>` when it stops; the panel drops one it has not heard from for 2 minutes. The name is what the MCP client
calls itself (`HAPANEL_NAME` overrides it); a client that gives none is shown by its key's name. The time is a hint for
the clock while the panel has no other (no Home Assistant, no internet time). The `show_dashboard` tool (`AGENT FOCUS`)
brings the Dashboard to the front.

Who answers the wake word: [VOICE.md](VOICE.md).
