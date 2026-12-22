// The status items at the right of every screen's top bar, right to left: the clock (a tap shows the clock screen),
// Settings, the brightness (brightness.h), the volume, the network (Wi-Fi strength, Ethernet, or the setup network), the VPN (Tailscale: only while it
// is on, dimmed until connected), Home Assistant (shown only while the link is down)
// and the microphone. The microphone follows one rule everywhere: nothing while the panel only listens for the wake
// word, a red microphone while it records a command, a dimmed crossed-out one while the wake word is off.
#pragma once
#include "lvgl.h"

#define STATUSBAR_H 48

typedef enum { STATUSBAR_FULL, STATUSBAR_PRIVACY_ONLY } statusbar_kind_t;

// Adds the items to bar (any height, at least STATUSBAR_H), aligned to its right edge; returns their container.
lv_obj_t *statusbar_add(lv_obj_t *bar, statusbar_kind_t kind);
#define STATUSBAR_HOME_W 64
#define STATUSBAR_ITEMS_W 388   // the most the items take
lv_obj_t *statusbar_home(lv_obj_t *bar);
bool statusbar_show_mic(int capture);       // privacy.c only (privacy.h): true when the screen shown has it   // the Home button, at the far left of every screen but the home screen
