# hapanel-ha

The server side of hapanel's Home Assistant link. A panel joins your MQTT broker and announces itself with MQTT
discovery, so Home Assistant creates a device for it with no add-on or custom integration:

| Entity | What it does |
|---|---|
| **View** (select) | which dashboard view the panel shows; set it from an automation |
| **Screen** (light) | screen on/off and brightness |
| **Volume** (number) | speaker volume |
| **Say** (notify) | the panel speaks the message through Home Assistant's text to speech |
| **Wake screen** (button) | wakes the screen as if touched |
| **Stop sound** (button) | stops what the speaker plays |
| **Camera** + **Take picture** | only while the camera is allowed in the panel's own Settings; a "camera on" sign shows on screen |

A sound from a URL (WAV or MP3) is a command without an entity: publish the URL to `hapanel/<id>/cmd/play`.
The microphone is never part of this.

What a panel announces and which commands it takes is declared once, in `../spec/ha-mqtt.json`. The firmware's
`main/ha_mqtt_spec.h` is generated from it (`python3 tools/gen_ha_mqtt.py`), and this package reads it directly. The
tests (`../test/host/run_ha_mqtt.sh`) check that the firmware's messages and this package's are the same.

## Example automation

```yaml
automation:
  - alias: Doorbell shows the front door
    triggers:
      - trigger: state
        entity_id: binary_sensor.front_doorbell
        to: "on"
    actions:
      - action: light.turn_on
        target: {entity_id: light.kitchen_panel_screen}
        data: {brightness_pct: 100}
      - action: select.select_option
        target: {entity_id: select.kitchen_panel_view}
        data: {option: "Front door"}
      - action: notify.send_message
        target: {entity_id: notify.kitchen_panel_say}
        data: {message: "Someone is at the front door"}
```

## Tool

```
uv tool install './server[mqtt]'
hapanel-ha topics a1b2c3d4e5f6
HAPANEL_MQTT_PASSWORD=... hapanel-ha --broker mqtt://192.168.1.50:1883 --user panels send a1b2c3d4e5f6 view "Front door"
HAPANEL_MQTT_PASSWORD=... hapanel-ha --broker mqtt://192.168.1.50:1883 --user panels fake a1b2c3d4e5f6 --name "Test panel" --view Home --view Cameras
```

`fake` stands in for a panel (announces it, prints the commands it receives), for trying automations without the
hardware. A password is read from an environment variable, never from the command line.

## The broker login

A panel set to "Through Home Assistant" needs no broker login: it uses its Home Assistant sign-in (an
administrator) and Home Assistant's own MQTT connection. The rest of this section is for panels with their own login.

All panels in a home can share one broker login. Give it only the panels' topics, for example in Mosquitto:

```
user panels
topic readwrite hapanel/#
topic write homeassistant/device/hapanel/#
topic read homeassistant/status
```

With a shared login, a panel could pretend to be another panel; give each panel its own login if that matters.
