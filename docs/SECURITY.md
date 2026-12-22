# Security

What protects the panel, what does not, and the choices left to the owner. Written for someone deciding whether to
put this panel on their network and what to turn on.

## Who can change the panel

| Way in | Who | What protects it |
|---|---|---|
| The touchscreen | anyone standing at it | nothing: physical presence is the owner's call |
| USB serial | anyone with a cable at the panel | nothing: physical access is full access (see "What is readable over USB") |
| The setup web page (port 80) | a phone on the same network | a six-digit code shown on the touchscreen, then a session |
| The network console (TCP 3232) | a computer with the console key, or with an assistant's key (`AGENT` commands and `STATUS` only) | the key, every command signed |
| Firmware updates | whoever holds the update signing key | an ECDSA P-256 signature checked before the image is selected |

### The setup web page

Nothing but "enter the code shown on the panel" is served until the visitor enters the code the touchscreen shows.
A code exists only when someone at the panel asks for one: **Show code** on the setup screen, opening Settings > Set
up from a phone (or **New code** there), or `WEBCODE` on the USB console. Nothing makes one on a timer, so a panel
nobody touched has no code to guess. The QR code next to it opens the page with the code filled in; the visitor
still presses Continue (a link alone signs no one in).

- A code is six digits, made by the hardware random number generator (its entropy source is kept on; the panel has
  no radio of its own), valid for 10 minutes and for one sign-in.
- One try a second at most. Five wrong tries lock guessing out for a minute, the next five for two, then four, and so
  on up to an hour; the right code is refused during a lockout too. Guesses do not end the code: someone on the
  network cannot take a code from its owner. A new code (a touch on the panel) ends any lockout. In its 10 minutes
  a code can take at most 20 guesses (one in 50,000).
- The page only answers to the panel's own address (the `Host` header must be one of its IP addresses, or the setup
  hotspot's 192.168.4.1, or its tailnet 100.x address when Tailscale is on). A web site whose name was pointed at
  the panel (DNS rebinding) is refused. The panel has no mDNS name of its own. Over the tailnet the page and the
  console are the same, behind the same code and signatures; see `TAILSCALE.md`.
- A correct code opens one session: a random 128-bit cookie (`HttpOnly`, `SameSite=Strict`) held in RAM only. It
  ends after 30 minutes without use, when someone signs in with a new code, on **Sign out of this page**, or on a
  restart. A session ending does not end a code that is showing.
- Every form carries the session's random form token, and every POST must come from the page's own origin
  (`Origin`, or without one `Referer`, equal to `http://<Host>`). A form posted from another web site is refused
  and changes nothing, with its own message and a `WEB refused …: not from this page` log line naming the Origin it
  sent. The page sends `Referrer-Policy: same-origin`: with `no-referrer` (0.8.0–0.10.0) browsers send
  `Origin: null` on the page's own forms, so no real browser could sign in. Other sites get no Referer from it.
- The page itself is plain http (the panel has no certificate a browser would trust). Someone who can watch the
  network can read what the page shows and the session cookie. The code limits who can start a session; it does not
  make the page private on a hostile network. Set the panel up on a network you trust.

- `/hapanel_mcp.zip` is the one thing served without a code: the MCP server's source, the same on every panel.
- `/connect` (formerly `/claude`) shows, once signed in, the assistants and their configurations, each with its own key.
  Such a key cannot change anything on the panel but show, speak and ask to listen; each can be removed there or on the
  panel (`AGENT.md`).

### Home Assistant's address and token

The panel signs in to Home Assistant with a long-lived access token (or a browser sign-in) for the address the owner
enters. Two things to know:

- **Plain http.** If Home Assistant's address starts with `http://`, the token crosses the network unencrypted, on
  every connection. The page warns when the address is http. Use Home Assistant's https address if it has one.
- **Addresses found on the network are suggestions.** The panel asks the network for Home Assistant (mDNS
  `_home-assistant._tcp`). Anyone on the network can answer that question, so what is found is shown as buttons
  ("Found on your network (anyone on it can answer): check it is yours before you use it"), in the order the answers
  came, and never filled in on its own. None is preferred, an https one included: the answer is not authenticated.

The token is stored in the panel's NVS (flash), never shown on the page, in `STATUS` or in the log.

### The network console

The panel sends a random challenge; the client answers with HMAC-SHA256 of it under the console key. From then on
every command line carries a counter and HMAC-SHA256 of the counter and the command under a session key derived from
the console key and the challenge. A command with a wrong MAC or counter ends the session; a recorded session cannot
be replayed. Replies are not signed, and nothing is encrypted: someone watching the network cannot send commands but
can read the replies. `STATUS` holds no passwords, tokens or keys, but it does show the Wi-Fi network's name, the
panel's addresses, the Home Assistant address and the name of the Home Assistant user it signed in as, which dashboard it shows, the dashboard's
counts and the last voice turn's timings.

Over the network the console cannot set Wi-Fi, show the console key, save an OpenAI key, change where the OpenAI
key is sent (`AICONFIG base`), or make a setup-page code (`WEBCODE`): those are USB, touchscreen or setup-page only.
`TAP` over the network cannot press Allow on an agent's request to listen.
It answers one client at a time. A client has 5 s in all to answer the challenge, then 20 s in all for each next
command line (deadlines, so a client sending a byte now and then cannot hold the console longer).

### Updates

An update is written to the slot the panel is not running from, then checked: the SHA-256 the sender announced, an
ECDSA P-256 signature over that SHA-256 with the public key built into the running firmware, and ESP-IDF's own image
check. Only then is the slot selected and the panel restarted. A firmware built without an update key refuses all
updates.

The new image boots "pending verification" and must prove itself before it is kept: screen up, network console
listening, on the network, and, when Home Assistant is set up, connected to it with the dashboard loaded and 10 s
without a crash since (without Home Assistant: 60 s up). If that has not happened in 300 s (180 s without Home
Assistant; which one applies is decided while it waits, once the stored sign-in has been read), or it crashes first,
the panel goes back to the previous firmware by itself. A refused or broken-off update erases the start of the slot
it wrote, so nothing can select it later.

After that, three crashes or watchdog resets in a row, each within 5 minutes of starting, also send the panel back to
the previous firmware, or, when there is no usable one, to the factory image if that is hapanel too. The count lives in RTC memory, which keeps its values across a
restart but not a power cut (`STATUS` `rtc_boots` counts the starts it has seen, so above 1 shows it was kept).

**Older versions are accepted.** Any image signed with the update key is accepted, older ones too. That is
deliberate: sending the previous signed image is how a firmware is replaced when GOBACK is not possible (see
"Going back" in the README). The cost: whoever holds the signing key can also install an older version with a known
fault. Keep the signing key off the panel's network and out of the repository.

## What is readable over USB

The panel's flash is not encrypted. Anyone with a USB cable and the board in hand can read the whole flash, and with
it the Wi-Fi password, the Home Assistant token, the OpenAI key, the MQTT password and the console key. The USB
console also shows the console key (`KEY`) on request. Treat physical access as full access, and revoke the Home
Assistant token (Home Assistant > Profile > Security) and the OpenAI key if a panel is lost or given away.

## Options this firmware does not turn on

The ESP32-P4 can protect the flash and the boot chain in hardware. hapanel does not enable any of these. Each one
burns eFuses: it cannot be undone, and a mistake can make the board unusable. It is the owner's decision, per board.

| Option | What it would give | What it costs |
|---|---|---|
| Flash encryption | the flash cannot be read off the board in clear (secrets, firmware) | irreversible; in release mode USB flashing is limited to encrypted images, so recovering a bricked board gets much harder; every image must then be encrypted by the device or with the board's key; any other firmware kept on the board would need to support it too |
| NVS encryption | the settings partition (where the secrets live) is encrypted | needs flash encryption (or the HMAC peripheral with an eFuse key, which is also irreversible); the existing settings must be migrated |
| Secure boot v2 | only images signed with the boot key run at all, also over USB | irreversible; the bootloader and every image must be signed with that key; losing the key means no new firmware ever; the factory image on the board would have to be re-signed |
| Disable USB JTAG / ROM download | no debugging or flashing over USB | irreversible; recovery from a bad image then depends entirely on the update path and rollback |

Without these, the update signature protects the network path only: someone with the board on a USB cable can
install anything.

## Privacy

- Off by default: the OpenAI assistant (needs a key and a choice), the Home Assistant device link (MQTT).
- The camera serves connected assistants only, each time after Allow on the panel, with its live picture and a red CAMERA ON
  sign on the screen all along; a single picture leaves only after Send (`AGENT.md`, Camera). It is never exposed to Home Assistant or
  over HTTP, and nothing it sees is stored. Settings > Dashboard > Camera for assistants turns it off altogether.
- An LLM with the console key can ask to listen (`AGENT.md`). Someone must press Allow on the panel for each recording;
  the recording goes, encrypted, to the computer that asked.
- The microphone is never exposed as an entity or over MQTT. Whenever it may hear, the status bar (on every screen) says so:
  an ear while it listens for the wake word, a red microphone while sound is kept or sent. It is enforced where the
  microphone is read: nothing is read before the sign is drawn, nothing is kept unless the red sign was up first, and
  recording turns the backlight on (also after "screen off" from Home Assistant). With the wake word off it is not read
  at all (`AGENT.md`, The microphone sign). With the screen off, the wake word still listens, keeping nothing.
- Photos stay on the display (or its memory card) until they are deleted, and are not encrypted there. An assistant's key can
  add, look at and delete all of them; the phone page needs its code. Place, camera and date are taken out before they are sent,
  and again by the display. Their names are not logged. A card is only ever formatted by touches on the display.
- What assistants show (messages, prompts, recordings) is in memory only and gone after a restart; no crash dumps are written.
- Logs and `STATUS` hold no words of a voice turn, no audio and no passwords, tokens or keys: only lengths and timings
  of the last voice turn (and the names listed under "The network console").
- When OpenAI answers (chosen, or while Home Assistant cannot be reached and a key is saved), what is said after the
  wake word is sent to OpenAI; the page and Settings say so.
