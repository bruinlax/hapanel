# Photos: a picture frame

**Photos** on Home shows your photos full screen, one after another. The display keeps about ten of them itself. They
can also be its screen saver, with a clock.

## Adding photos

- **From a computer**: `esp32dash photos add ~/Pictures/summer beach.heic` (files, and folders of them). `photos list`,
  `photos delete NAME`, `photos start` and `photos set` do the rest. Installing it: `mcp/README.md`.
- **From an assistant**: ask it to put a file or a folder on the display (the MCP tools `photos_add`, `photos_list`,
  `photos_delete`, `photos_move`, `photos_show`, `photos_get`, `photos_settings`).
- **From a phone**: tap **Add** in the list, scan the QR code, choose photos.

The computer or the phone makes each photo ready: the right way up, no larger than the screen (1024 x 600), a plain JPEG
with nothing else in it (no place, camera or date). JPEG, PNG and WebP; HEIC too from a computer, and from a phone whose
browser can read it. Your own files are not changed.

A photo fills the screen when at most a fifth of it is cut off for that (3:2, 16:9); otherwise all of it is shown, with
black beside it (upright photos, 4:3). Nothing is stretched, and a small picture is not blown up.

## On the display

Tap at the right or swipe left for the next photo, at the left or swipe right for the one before; tap the middle for the
buttons: previous, pause, next, the clock on or off, brightness, settings (change by itself, time per photo, order, clock), list,
Home. Pause holds this show only. Swipe down to leave, up for the list. In the list, tap a photo to show, move or
delete it; deleting asks first.

Settings > Photos has whether photos change by themselves (off: one stays until you swipe or tap, also in the screen saver),
the time per photo (5 seconds to a day), the order (as listed, or shuffled: each once, then mixed
again), the clock over the photo, its corner and size, the screen saver, and what is stored.

## Screen saver, clock and screen off

One idle time, counted from the last touch, decides everything (`photo_rest` in `main/photo_rules.c`, asked every half second by
`main/clock.c`):

1. With **Screen saver** off (as installed) nothing is new: after Settings > Panel > Clock's time the clock appears, dimmed.
2. With a screen saver, that takes the clock's place, at its own time (**Start after**, 1 minute to 1 hour): photos, photos
   and clock, or the clock alone. It has the clock's brightness: 60 % by day, 8 % at night (07:00 to 19:00 is day), never more than your own ([APPS.md](APPS.md)).
3. Settings > Panel > Screen off still turns the screen off at its time, whatever is on it. If that time is the shorter one,
   the screen saver never shows.

A touch ends it and goes back to the screen that was open; that touch presses nothing. The slideshow you start yourself is
not replaced by the clock or the screen saver, only dimmed, and then goes off as above.

It does not start over a message, a question or a request to listen or look, a camera's live view, a conversation, an
update, or a page used for setting up (Wi-Fi, a password, a QR code); those also close it, or appear over it. Without
photos it is the clock; while the time is not known there is no clock, and without either it does not start. The clock
moves a few pixels every minute.

The clock is in 12-hour form everywhere on this display; there is no setting for 24 hours yet.

## Memory card

**Not in the images yet**, because it is not proven on the real board: `HAPANEL_SD_CARD=ON tools/build.sh VERSION` builds it in
(`main/photo_card.c`); without that there is no switch, and the commands below for a card answer `no-card`.

With it, off as installed: Settings > Photos > Memory card turns it on, and until then nothing touches
the slot. The pins come from the schematic of a sister board, not of this one, which has none published that we could find:
Guition's *JC1060P470C_I_W_Y-V1.0*, kept in
[an unofficial collection](https://github.com/p1ngb4ck/unofficial_guition_esp32p4_repo) under `JC1060P470_I_W_Y/schematics`:
CLK 43, CMD 44, D0 to D3 39 to 42, supplied by the chip's own regulator 4 (3.3 V), no card-detect line. Those are also the only
pins that slot 0 of an ESP32-P4 can have at full speed, and ESP-IDF's default for it. The Wi-Fi chip is on slot 1, with pins 14 to 19;
hapanel uses regulator 3 (the screen and camera) and not 4. The two slots share one controller, whose driver lets one of them work
at a time, so a card is read in pieces of 8 KB, and only its own slot is ever closed. If Wi-Fi gets worse with a card in use, turn
it off again.

- FAT32, photos in the folder `photos`; you can also copy JPEGs there with a computer (baseline, at most 1024 x 600 and 1 MB,
  names of letters, digits, `.`, `-` and `_` that end in `.jpg`). Others are counted as "not used" or "cannot be shown".
- No card, or one put in later: **Look again**. The display does not look by itself.
- Taken out: the show goes on with the built-in photos.
- A card it cannot read is only formatted after **Format**, then **Erase and format**, tapped on the display itself. No command
  and no assistant can do it.
- 1 MB of it stays free.

## Built-in storage

The `storage` partition (832 KB) holds the photos, 4 KB sectors with a small header each (`main/photo_flash.c`). A photo counts only once
its last piece, the header of its first sector, is written: a power cut leaves the new photo out and the others as they
were. A sector is used again only after the others have had their turn. How many fit depends on the photos: they are sent with a size of
at most 80 KB in mind, so ten or more.

What comes in is checked by the display, whoever sends it (`photo_check`): a baseline JPEG, 8 bits, gray or colour at 4:4:4, 4:2:2 or
4:2:0, at most 1024 x 600 and 1 MB. Metadata is taken out once more, and it is decoded once before it is stored. A name that
exists is refused, never overwritten.

## Commands

On the consoles that take `AGENT` commands (docs/AGENT.md), with the same keys. `<where>`: `builtin`, `card`, or left out for either
(`ADD`: the card when one is ready).

| | answer | |
|---|---|---|
| `AGENT PHOTOS` | JSON | how many, the room in each store, what is shown, the settings, the limits |
| `AGENT PHOTOS LIST [<from>]` | JSON | name, store, size of up to 40 photos |
| `AGENT PHOTOS ADD <name> [<where>]` | `OK <where> <bytes> <w> <h>` | stores what `BEGIN` and `PUT` uploaded |
| `AGENT PHOTOS GET <name> <offset> [<where>]` | `BLOB <n>` + sealed bytes | up to 4 KB of it; over USB `BLOB64 <n> <base64>`. Sealed with `photo <name> <offset> <n>` |
| `AGENT PHOTOS DELETE <name> [<where>]` | `OK` | |
| `AGENT PHOTOS MOVE <name> <place> [<where>]` | `OK` | its place in its store, from 0 |
| `AGENT PHOTOS SHOW <name> [<where>]` | `OK` | now, and the screen wakes |
| `AGENT PHOTOS START`, `STOP`, `NEXT`, `PREVIOUS`, `PAUSE`, `RESUME` | `OK` | the slideshow |
| `AGENT PHOTOS SET <key> <value>` | `OK` | `auto`, `shuffle` and `clock` on/off, `interval` 5 to 86400, `clock_position` bottom-left, bottom-right, top-left, top-right, center, `clock_size` normal/large, `saver` off, photos, photos-clock, clock, `saver_after` 60 to 7200 |
| `AGENT PHOTOS CARD ON`, `OFF`, `LOOK` | `OK <state>` | off, none, ready, unformatted, failed |

`ERR`: `not-a-jpeg`, `damaged`, `unsupported-jpeg`, `too-large`, `bad-name`, `exists`, `full`, `no-card`, `no-photo`, `no-photos`, `unreadable`,
`not-showing`, `bad-value`, `unknown-setting`, `storage-failed`.

## Files

`photo_rules` (names, JPEG check, order, the idle rules) and `photo_flash` (the store) are plain C, tested on a computer
(`test/host/test_photos.c`, with the power cut at every step). `photo_store` puts both stores in one list, `photo_card` is the slot,
`photo_decode` the chip's JPEG decoder, `photo_show` the show, `photos_app` the list and the settings, `photo_api` the commands.
In the emulator: `test/emulator/emulate.sh photos|photos_store|photos_saver OUT`, and with an image built with the card slot
`photos_card` (`CARD_FULL=1` fills it) and `photos_nocard`.
