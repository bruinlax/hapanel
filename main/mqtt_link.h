// The panel on the owner's MQTT broker, so Home Assistant sees it as a device (MQTT discovery) and automations can
// drive it: show a view, screen on/off and brightness, volume, say something, play a sound, wake, and (only while the
// owner allows it in Settings) take a camera picture. The microphone is never exposed.
//
// OFF until the owner enters a broker on the setup page (mqtt_link_configure), or picks "through Home Assistant"
// (mqtt_link_use_home_assistant), which needs no second login. The broker address, user name,
// password and device name live in the store; the password is never logged or shown.
//
// The rest of the firmware connects through ONE call, mqtt_link_start(&hooks), made once after the store and the
// network are up. The hooks are called from the MQTT task, or from the task that calls mqtt_link_state_changed() /
// mqtt_link_views_changed(); never with the link's own lock held, so a hook may take the display lock.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ha_mqtt.h"

#define MQTT_LINK_MAX_VIEWS 16

typedef struct {
    // Carry out a command (required). Returns false if the panel cannot do it now (it is then ignored).
    bool (*apply)(const panel_cmd_t *cmd, void *ctx);
    // Fill in what the panel shows now (required). view may point at storage the hook keeps valid until it returns.
    void (*state)(panel_state_t *st, void *ctx);
    // The titles of the views the panel can show, for the View select (optional: no select without it).
    int (*views)(char titles[][HA_MQTT_VIEW_MAX], int max, void *ctx);
    // One camera picture as a JPEG in a malloc'd buffer (optional: no camera without it). Called only while the
    // owner allows the camera.
    bool (*snapshot)(uint8_t **jpeg, size_t *len, void *ctx);
    // Show or hide the on-screen "camera on" indicator (required if snapshot is given). Called with true whenever a
    // picture can leave the panel (camera allowed, a snapshot hook, and connected) and false otherwise.
    void (*camera_indicator)(bool on, void *ctx);
    void *ctx;
} mqtt_link_hooks_t;

// THE hook: start the link (connects only if a broker is configured). Call once.
void mqtt_link_start(const mqtt_link_hooks_t *hooks);

// From the setup page. uri "" turns MQTT off and forgets the broker, user and password. password NULL keeps the
// stored one (an empty password field on the page means "unchanged"). Returns NULL, or a short reason to show.
const char *mqtt_link_configure(const char *uri, const char *username, const char *password, const char *device_name);
// From the setup page: no broker login at all. The panel reaches MQTT through its Home Assistant sign-in (publishes
// with the mqtt.publish action, receives its commands with mqtt/subscribe). Needs the MQTT integration in Home
// Assistant and a sign-in of an administrator. Forgets any stored broker and its login; mqtt_link_configure("" ...)
// turns it off again. Returns NULL, or a short reason to show.
const char *mqtt_link_use_home_assistant(const char *device_name);
bool mqtt_link_via_home_assistant(void);
// For the setup page: the stored broker address, user name and device name (never the password); "" when unset.
void mqtt_link_settings(char *uri, size_t uri_size, char *username, size_t user_size, char *name, size_t name_size);
bool mqtt_link_has_password(void);
// Drop the connection to a broker and make it again, if there is one (the way to it has changed).
void mqtt_link_reconnect(void);

// From the panel's Settings only: allow or stop camera pictures. Stored; off by default.
void mqtt_link_set_camera_allowed(bool allowed);
bool mqtt_link_camera_allowed(void);

// Tell Home Assistant something changed: the view on screen, screen, brightness or volume (state), or the list of
// views (announce again). Safe from any task; does nothing while MQTT is off.
void mqtt_link_state_changed(void);
void mqtt_link_views_changed(void);

// For STATUS and the setup page: "off", "connecting", "connected", "refused (user name or password)", "unreachable";
// through Home Assistant: "connecting (through Home Assistant)", "connected (through Home Assistant)",
// "needs an administrator sign-in", "Home Assistant has no MQTT set up", "Home Assistant not connected",
// "Home Assistant did not answer", "Home Assistant connection lost".
const char *mqtt_link_status(void);
