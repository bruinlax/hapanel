# The panel's own controls in Home Assistant

What Home Assistant can tell the panel to do (show a view, wake or dim the screen, set the volume, say something),
and how those commands reach it. There is one command set and two ways to deliver it.

## One command set

`spec/ha-mqtt.json` declares the commands, their payloads and the state the panel reports. The firmware's parser,
`panel_cmd_parse(name, payload)` in `main/ha_mqtt.c`, takes a command name and a payload and knows nothing about
MQTT. `main/panel_mqtt.c` says what each command does on this panel. Any route that can deliver a name and a payload
reuses both unchanged.

| Command | Payload | Does |
|---|---|---|
| `view` | a view's title | shows that dashboard view |
| `screen` | `ON` / `OFF` | the backlight on or off (a touch turns it on again) |
| `brightness` | 1..100 | the screen's brightness |
| `wake` | (none) | screen on and back from the clock |
| `volume` | 0..100 | speaker volume (capped by the firmware's limit) |
| `say` | text | speaks it through Home Assistant's text to speech |
| `play` | a WAV or MP3 URL | plays it |
| `stop` | (none) | stops what plays |

## Route B: MQTT discovery (built)

Covered in `HA-MQTT.md`. Home Assistant gets a device with entities (View select, Screen light, Volume number, Say
notify, Wake button), and their states stay current. It can reach MQTT in two ways:

- **through Home Assistant**: no second login. It uses the panel's own sign-in, which must belong to an
  administrator. It needs Home Assistant's MQTT integration. There is no last will in this mode.
- **an own broker**: a broker user for the panel. Availability comes from a last will.

The owner chooses on the panel's phone page. It is off until then.

## Route A: a Home Assistant event (not built)

This route needs no integration at all. The panel would subscribe to a `hapanel_command` event over its websocket.
An automation would fire it, for example
`event: hapanel_command, event_data: {panel: <name>, command: view, value: Porch}`. The panel would hand `command`
and `value` to `panel_cmd_parse`.

- Pros: about 60 lines; nothing to install.
- Cons:
  - no entities, so there is nothing to see or pick in the automation editor;
  - no state back (the current view, the volume);
  - subscribing to a custom event needs an administrator's sign-in, the same as route B through Home Assistant.
- REST state posting (`POST /api/states/sensor.panel_view`) could add state back. Those entities are not owned by
  any integration, though: they vanish on a Home Assistant restart until the panel posts again, and the UI cannot
  edit them. Not recommended.

It is not built because route B through Home Assistant already works with no second login. Route A would add a
second path for the same commands, and it would need its own off-by-default switch. Build it only if someone wants
panel commands without the MQTT integration.

## Camera (later, both routes)

There is no camera capture in the firmware yet, so no camera is announced. When there is one:

- Off at boot and off by default. Only the owner turns it on, on the panel itself (Settings, "Camera pictures to
  Home Assistant"), never from Home Assistant.
- A clear **CAMERA ON** indicator in the top bar whenever a picture can leave the panel.
- Pictures go only to Home Assistant on request (`snapshot`). Route B serves them as an MQTT camera. Route A would
  use a Generic Camera pointed at a secret URL on the panel.
- No pictures or audio in any log.

The microphone is never exposed: there is no command, entity or event for it.
