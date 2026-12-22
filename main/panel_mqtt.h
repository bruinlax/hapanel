// This panel on MQTT, for Home Assistant (see mqtt_link.h). Off until a broker is entered on the setup page.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "ha_mqtt.h"

// THE hook: call once from app_main after the store, the network and the screen are up.
void panel_mqtt_start(void);

// Provided by the dashboard module (weak defaults here mean "no views"):
int panel_view_titles(char titles[][HA_MQTT_VIEW_MAX], int max);   // titles of the views it can show; returns count
bool panel_view_show(const char *title);                            // show the view with this title
void panel_view_current(char *title, size_t size);                  // title of the view on screen ("" if none)
// When the view on screen or the list of views changes, the dashboard module calls mqtt_link_state_changed() or
// mqtt_link_views_changed().
