# The panel in Home Assistant over MQTT

A panel can join the owner's MQTT broker, either through its Home Assistant sign-in (no second login) or with a
broker login of its own, and announce itself with MQTT discovery. Home Assistant then creates a
device for it with no add-on: View (select), Screen (light: on/off + brightness), Volume, Say (notify), Stop sound, Wake screen,
and, only while the owner allows it in the panel's Settings, Camera + Take picture. Automations drive the panel
through these entities ("doorbell rings: show the Front door view"). What the server side can do with it, and an
example automation: `server/README.md`.

## Pieces

| File | What it does |
|---|---|
| `spec/ha-mqtt.json` | THE declaration: commands, state fields, entities. Change it, then `python3 tools/gen_ha_mqtt.py` |
| `main/ha_mqtt_spec.h` | generated from the spec |
| `main/ha_mqtt.c` | pure: topics, discovery and state messages, command parsing (`panel_cmd_parse`, transport-neutral) |
| `main/mqtt_link.c` | the link: settings in the store, connect, announce, commands to the hooks |
| `main/mqtt_via_ha.c` | "through Home Assistant": publish with `mqtt.publish`, receive with `mqtt/subscribe`, on `ha_ws.c` |
| `main/panel_mqtt.c` | this firmware's hooks: what each command does here |
| `server/` | Python package `hapanel-ha`: the same spec, a check, a command tool and a fake panel |
| `test/host/run_ha_mqtt.sh` | C host tests, then the Python tests, which compare the firmware's messages with the package's |

## Two ways to reach the broker

| | Through Home Assistant (default to offer) | Own broker login |
|---|---|---|
| Owner enters | nothing more: the panel's Home Assistant sign-in | broker address, user name, password |
| Needs | the MQTT integration in Home Assistant; the sign-in is an administrator (`mqtt/subscribe` requires it) | a broker login, ideally limited to `hapanel/<id>/#` and `homeassistant/device/hapanel/<id>/config` |
| Offline shown in HA | no (no last will: announced without an availability topic) | yes (last will on `hapanel/<id>/status`) |
| Works while HA is down | no | yes |

Through Home Assistant the panel's commands still travel as MQTT on the owner's broker, so the same automations and
`server/` tools work with either. Proved on 2026-12-20 against a live Home Assistant 2026.6 with an invented topic:
`mqtt/subscribe` delivered a message published by `mqtt.publish`, a 4 KB payload with `{{ ... }}` in it arrived
literally and whole, and `unsubscribe_events` ended the subscription. Home Assistant batches broker subscriptions,
so a message sent in the first second after subscribing can be missed; the panel announces after subscribing, which
is unaffected.

## Rules it keeps

- Off until the owner picks a way on the setup page. The broker address, user name, password and device name live in
  the store; the password is never logged or shown.
- The camera is off by default and can be allowed only from the panel's Settings (`mqtt_link_set_camera_allowed`).
  Whenever a picture can leave the panel, `camera_indicator(true)` asks the screen to show "camera on". Without a
  snapshot hook (this firmware has none: its camera serves assistants only, `AGENT.md`) the camera is not announced at all.
- The microphone is never exposed: no command, entity or topic for it.
- Logs name a command, never its payload.

## Hooking it in (for the merge)

1. `app_main`: `panel_mqtt_start();` after `wake_start()` (already in this branch).
2. Setup page (`web.c`): a "Home Assistant devices (MQTT)" box with three choices: Off; Through Home Assistant
   (calls `mqtt_link_use_home_assistant(name)`; say it needs an administrator sign-in and the MQTT integration);
   Own broker, with broker address (`mqtt://host:1883`), user name,
   password (empty = unchanged) and device name. Save calls `mqtt_link_configure(uri, user, pass_or_NULL, name)` and
   shows its message, or "Saved" plus `mqtt_link_status()`. An empty address turns MQTT off. Prefill with
   `mqtt_link_settings()` and `mqtt_link_via_home_assistant()`; show "a password is stored" from
   `mqtt_link_has_password()`, never the password.
3. Settings screen: a "Camera pictures to Home Assistant" switch, off by default, calling
   `mqtt_link_set_camera_allowed()`. The "camera on" indicator belongs in the top bar, with the microphone icon.
4. Dashboard module: provide `panel_view_titles`, `panel_view_show(title)` and `panel_view_current` (weak defaults in
   `panel_mqtt.c` mean "no views"), and call `mqtt_link_state_changed()` when the view changes and
   `mqtt_link_views_changed()` when the dashboard is (re)loaded.
5. `STATUS`: add `"mqtt": mqtt_link_status()`.

## Cost (measured 2026-12-20, ESP-IDF 6.1, against 0.5.0)

- Flash: +31,056 bytes (esp-mqtt 1.2.0 + these modules; 3,536 of it is "through Home Assistant"). The factory slot
  then has 625,088 bytes free.
- Static RAM: +1,518 bytes internal (DIRAM).
- While connected: the esp-mqtt task stack (6 KB by default) and its 1 KB in + 1 KB out buffers, in internal RAM
  unless `CONFIG_MQTT_TASK_STACK_ON_EXTERNAL_MEMORY` / `CONFIG_MQTT_BUFFERS_ON_EXTERNAL_MEMORY` are set; queued
  messages (discovery is about 2.5 KB) are held until sent. Nothing while MQTT is off.
- Through Home Assistant instead: one 6 KB task stack and a 16-entry queue of pointers; no esp-mqtt task.
