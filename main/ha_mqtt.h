// The panel's Home Assistant MQTT surface, the parts with no network: topic names, the discovery message that makes
// Home Assistant create the panel's device and entities, the state message, and turning a command (name + payload)
// into a panel command. Pure C over cJSON: host-tested (test/host). The transport is mqtt_link.c.
//
// What is announced and which commands exist is declared once in spec/ha-mqtt.json (ha_mqtt_spec.h is generated
// from it). The command set does not depend on MQTT: panel_cmd_parse() takes a command name and a payload, so the same
// commands can arrive another way later (for example a Home Assistant event).
//
// Topics, for a panel whose id is "a1b2c3d4e5f6" (its MAC address in hex):
//   hapanel/a1b2c3d4e5f6/status         "online" / "offline" (retained; "offline" is the broker's last will)
//   hapanel/a1b2c3d4e5f6/state          {"view": "...", "screen": "ON", "brightness": 80, "volume": 45, "camera": "OFF"}
//   hapanel/a1b2c3d4e5f6/cmd/<command>  commands from Home Assistant (view, screen, brightness, volume, say, ...)
//   hapanel/a1b2c3d4e5f6/camera         a JPEG, only after a snapshot command while the camera is allowed
//   homeassistant/device/hapanel/a1b2c3d4e5f6/config   the discovery message (retained; node id "hapanel", so a
//                                                      broker ACL can allow exactly homeassistant/device/hapanel/#)
// The microphone is never part of this surface.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "ha_mqtt_spec.h"

#define HA_MQTT_ID_LEN 13          // 12 hex digits + NUL
#define HA_MQTT_TOPIC_MAX 128
#define HA_MQTT_VIEW_MAX 40        // a view title, as shown in the View select

// ---------------------------------------------------------------- commands (transport-neutral)
typedef struct {
    panel_cmd_kind_t kind;
    int value;                     // brightness, volume (0..100); screen: 1 = on, 0 = off
    char text[301];                // view title, text to say, URL to play
} panel_cmd_t;

// A command by name and payload ("brightness", "40"). False for an unknown name or a payload that does not fit the
// declaration (out of range, too long, not an http(s) URL, not ON/OFF): nothing is done then.
bool panel_cmd_parse(const char *name, const char *payload, size_t len, panel_cmd_t *out);
const char *panel_cmd_name(panel_cmd_kind_t kind);

// ---------------------------------------------------------------- the device
typedef struct {
    const char *id;                // 12 lower-case hex digits (the MAC address)
    const char *name;              // what the owner called it in Settings ("Kitchen panel")
    const char *sw_version;        // firmware version
    const char *const *views;      // view titles for the View select (may be 0 of them)
    int n_views;
    bool camera;                   // the camera is allowed: announce the camera and the Take picture button
    bool no_availability;          // no status topic (through Home Assistant: no last will can mark it offline)
} ha_mqtt_device_t;

typedef struct {
    const char *view;              // title of the view on screen, or "" / NULL
    bool screen_on;
    int brightness;                // 0..100
    int volume;                    // 0..100
    bool camera_live;              // a picture can leave the panel now
} panel_state_t;

// A device name the owner may type: 1..40 printable characters (no control characters).
bool ha_mqtt_valid_name(const char *name);
// The broker address: mqtt://host[:port] or mqtts://host[:port], no user/password in it, no path.
bool ha_mqtt_valid_uri(const char *uri);
// The id from a 6-byte MAC address.
void ha_mqtt_id_from_mac(const unsigned char mac[6], char out[HA_MQTT_ID_LEN]);

// "hapanel/<id>/<leaf>". False if it does not fit.
bool ha_mqtt_topic(const char *id, const char *leaf, char *out, size_t size);
// "homeassistant/device/hapanel/<id>/config"
bool ha_mqtt_discovery_topic(const char *id, char *out, size_t size);
// The command name of a topic under hapanel/<id>/cmd/, copied to name. False for any other topic.
bool ha_mqtt_command_of(const char *id, const char *topic, size_t topic_len, char *name, size_t size);

// Each returns a malloc'd JSON string (free() it) or NULL.
// The device discovery message. Entities marked only_with_camera are sent as {"p": "<platform>"} when the camera is
// not allowed, which makes Home Assistant remove them.
char *ha_mqtt_discovery(const ha_mqtt_device_t *dev);
char *ha_mqtt_state(const panel_state_t *st);
