// The home screen: a tile for each app (app.h), with a few words on its state under it.
#pragma once
#include "lvgl.h"

void home_ui_start(void);            // with the display lock held, after the apps' screens
lv_obj_t *home_ui_screen(void);
