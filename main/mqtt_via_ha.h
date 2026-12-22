// MQTT through Home Assistant's own connection: no broker login on the panel. The panel already holds a Home
// Assistant sign-in (ha_ws.c); with it, it publishes with the mqtt.publish action and receives its command topics
// with the websocket's mqtt/subscribe. Home Assistant's MQTT integration must be set up, and the signed-in user must
// be an administrator (mqtt/subscribe requires it). The broker has no last will for the panel this way, so the panel
// is announced without an availability topic.
#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef void (*via_ha_message_fn)(const char *topic, size_t topic_len, const char *payload, size_t len);
typedef void (*via_ha_up_fn)(bool up, const char *why);   // up: subscribed; down: why, in a few words

// Start the bridge task. topics: the patterns to subscribe to (kept by the caller for the bridge's lifetime).
void via_ha_start(const char *const *topics, int n_topics, via_ha_message_fn on_message, via_ha_up_fn on_up);
void via_ha_stop(void);
// Queue a publish (copied). False when the queue is full or the bridge is not up.
bool via_ha_publish(const char *topic, const char *payload, size_t len, bool retain);
