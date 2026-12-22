// The apps: what Home shows, what Settings has a section for, and what the cog opens. An app is one file that fills in
// an app_t (dashboard_app.c, ha_app.c, photos_app.c, settings.c); app.c lists them in Home's order. To add one: write its file, give it
// a ui_app_t (ui.h), list it in app.c, and put its icon in tools/make_fonts.sh (large and small).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "lvgl.h"
#include "ui.h"

typedef struct {
    ui_app_t id;
    const char *name, *section;            // section: its name in the Settings list
    const char *glyph;                     // in mdi_96 and mdi_36
    uint32_t color;                        // its tile on Home
    void (*start)(void);                   // makes its screen (display lock held); NULL: none
    lv_obj_t *(*screen)(void);             // where opening it goes; NULL: it is Settings
    void (*state)(char *out, size_t size); // a few words under its tile
    void (*settings)(lv_obj_t *list);      // its rows in Settings (the helpers in settings.h); NULL: no section
    void (*settings_refresh)(void);        // every 250 ms while its section is shown
    void (*opening)(void);                 // it is about to be opened (not: come back to); NULL: nothing to do
} app_t;

extern const app_t dashboard_app, ha_app, photos_app, settings_app;
extern const app_t *const APPS[];
extern const int APP_COUNT;
const app_t *app_get(ui_app_t id);   // NULL for APP_HOME
