// The agent's screen: a message with a Dismiss button, the request to listen (Deny / Allow), and the recording.
#pragma once
#include "lvgl.h"

void agent_ui_start(void);          // after ui_start, with the display lock held
lv_obj_t *agent_ui_screen(void);    // while there is something to show, otherwise NULL (where the clock goes back to)
