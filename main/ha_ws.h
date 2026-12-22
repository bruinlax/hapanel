// The websocket link to Home Assistant (/api/websocket). One connection carries everything: the voice pipeline now,
// dashboards (lovelace/config, subscribe_entities) later. A module sends a command with ha_ws_call() and receives
// every reply and event for that id in its handler, on the websocket task: keep handlers short.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ha_msg.h"
#include "cJSON.h"

typedef void (*ha_ws_handler_t)(const ha_msg_t *msg, void *ctx);

void ha_ws_start(void);
bool ha_ws_ready(void);              // connected and authenticated
unsigned ha_ws_attempts(void);       // finished connection attempts, either way: changes after ha_ws_reconnect()
void ha_ws_reconnect(void);
// What a connection waits for: the network, and the VPN while it is on (Home Assistant may be reached through it; it is
// given VPN_WAIT_S after the network comes up, then Home Assistant is tried without it).
typedef enum { HA_WAIT_NONE, HA_WAIT_NETWORK, HA_WAIT_VPN } ha_wait_t;
ha_wait_t ha_ws_waiting(void);          // after a new sign-in
int ha_ws_next_id(void);
// Register handler for id, then send json (which must carry that id). False when not ready or the send failed.
bool ha_ws_call(int id, const char *json, ha_ws_handler_t handler, void *ctx);
void ha_ws_forget(int id);         // once it returns, the handler is not running and never will be again
unsigned ha_ws_handlers_in_use(void);
// Send a command and wait for its result (not events). On success *out holds the parsed reply: free with ha_msg_free.
bool ha_ws_request(const char *json_without_id_type_only, ha_msg_t *out, int timeout_ms);
// The same for a command with fields: cmd gets its "id" set here (the caller keeps and frees cmd).
bool ha_ws_request_obj(cJSON *cmd, ha_msg_t *out, int timeout_ms);
// A subscription (subscribe_entities, render_template, subscribe_events): its result and every event go to handler,
// on the websocket task. Returns the id (for ha_ws_forget), or 0. A lost link ends every subscription with an
// "error" event (code "disconnected"): subscribe again once ha_ws_ready().
int ha_ws_subscribe(cJSON *cmd, ha_ws_handler_t handler, void *ctx);
bool ha_ws_send_binary(const uint8_t *data, size_t len);
