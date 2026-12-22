# Apps

The panel's screens are apps: **Dashboard**, **Home Assistant**, **Photos** and **Settings**. Home shows a tile for each, with a few words
on its state; the cog in the status bar opens the Settings section of the app in front; every screen but Home has a Home
button at its top left; Back goes to where you came from.

An app is one file that fills in an `app_t` (`main/app.h`):

| Field | |
|---|---|
| `id`, `name`, `section` | its `ui_app_t`; its name on Home; its name in the Settings list |
| `glyph`, `color` | its icon (in `mdi_96` for the tile and `mdi_36` for Settings: `tools/make_fonts.sh`) and the tile's colour |
| `start`, `screen` | makes its screen at start-up (display lock held); returns it. No screen: it is Settings |
| `state` | a few words under its tile, every 250 ms while Home shows |
| `settings`, `settings_refresh` | its rows in Settings, built with the helpers in `main/settings.h` (`settings_row`, `settings_row2`, `settings_link`, `settings_value`, `settings_button`, `settings_dropdown`); and their update every 250 ms while they show |
| `opening` | called when it is opened, not when something over it closes. Usually NULL |

| App | File |
|---|---|
| Dashboard | `main/dashboard_app.c` |
| Home Assistant | `main/ha_app.c` (its screens: `dash_ui.c`, and `ui.c` before sign-in) |
| Photos | `main/photos_app.c` (its show: `photo_show.c`); [PHOTOS.md](PHOTOS.md) |
| Settings | `main/settings.c` (the panel's own section: Wi-Fi, VPN, volume, voice, start-up app, time zone, screen) |

**Brightness.** There is one for the whole display: `screen_brightness()` (`main/clock.h`), stored. The slider, Home Assistant's
*Screen* light and `AGENT BRIGHTNESS` all set that one, and an open slider follows the others. It is the most the screen shows: the
clock, the screen saver and a slideshow nobody touches dim to 60 % by day and 8 % at night, or to your brightness when that is
lower. While the slider is open the screen has the true brightness. The control is one file, `main/brightness.c`; it opens from the
sun in the status bar, in Settings > Panel, in the slideshow's buttons and in a camera's live view. An app that has no status bar
gets it by calling `brightness_open()`, or by giving a button `brightness_opener`; do not make another one. The slider goes down
to 10 %, so that it can be found again.

**Buttons over a full-screen picture.** `main/autohide.h` shows them after a tap and takes them away 1.5 seconds after the last
touch; the slideshow and live video use it.

To add one: write its file, give it a `ui_app_t` in `main/ui.h` and a name in `ui_open_named` (`OPEN <name>` on the console),
list it in `APPS` (`main/app.c`, Home's order), add the file to `main/CMakeLists.txt` and its icon to `tools/make_fonts.sh`.

From outside: `OPEN home|dashboard|ha|photos [list]|settings [panel|dashboard|ha|photos|about]` on the USB or full network console, and
`AGENT FOCUS` (the MCP tool `show_dashboard`) for an assistant. `STATUS` has `app`, the app in front.
