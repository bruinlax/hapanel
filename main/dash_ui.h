// The dashboard screen (dash_ui.c). It takes over from the status screen once Home Assistant's dashboard is loaded.
#pragma once
#include "lvgl.h"

void dash_ui_start(void);              // under display_lock(), after the status screen
lv_obj_t *dash_ui_screen(void);        // NULL until a dashboard is drawn
void dash_ui_show_view(int n);          // as if its tab were tapped
void dash_ui_status(int *views, int *current, int *cards, int *pictures);   // for STATUS
void dash_ui_markdown(lv_obj_t *spangroup, const char *md);   // fill a span group with simple markdown (dash_model.h)
