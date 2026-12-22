# Apps

The panel's screens are apps: **Dashboard**, **Home Assistant** and **Settings**. Home shows a tile for each, with a few words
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

| App | File |
|---|---|
| Dashboard | `main/dashboard_app.c` |
| Home Assistant | `main/ha_app.c` (its screens: `dash_ui.c`, and `ui.c` before sign-in) |
| Settings | `main/settings.c` (the panel's own section: Wi-Fi, VPN, volume, voice, start-up app, time zone, screen) |

To add one: write its file, give it a `ui_app_t` in `main/ui.h` and a name in `ui_open_named` (`OPEN <name>` on the console),
list it in `APPS` (`main/app.c`, Home's order), add the file to `main/CMakeLists.txt` and its icon to `tools/make_fonts.sh`.

From outside: `OPEN home|dashboard|ha|settings [panel|dashboard|ha|about]` on the USB or full network console, and
`AGENT FOCUS` (the MCP tool `show_dashboard`) for an assistant. `STATUS` has `app`, the app in front.
