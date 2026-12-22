// The settings screens: a section for the panel itself and one for each app that has settings (app.h), then About.
// Call with the display lock held.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"
#include "ui.h"

void settings_open(ui_app_t app);         // at that app's section (the panel's for Home and Settings)
void settings_open_about(void);
void settings_open_phone(bool connect);   // straight to the QR code (from an app): for the setup page, or its part for assistants
void settings_open_photos_page(void);     // the QR code of the page that takes photos, from an app
bool settings_setting_up(void);           // a page that is used with a phone at hand, or typed on: Wi-Fi, a password, a QR code
void settings_close(void);                // back to the app they were opened from
void settings_left(void);                 // another screen takes over: clean up
bool settings_type(const char *text);     // tests: type into the password field, if it is shown
const char *settings_page(void);          // "status" (not in settings), "settings", "wifi", "password", "phone" or "connect"

// For an app's section: rows in `list`, each 84 px high, with its icon and name at the left.
lv_obj_t *settings_row(lv_obj_t *list, const char *glyph, const char *name);
lv_obj_t *settings_row2(lv_obj_t *list, const char *glyph, const char *name, const char *note, lv_obj_t **note_out);   // a line under the name
lv_obj_t *settings_link(lv_obj_t *list, const char *glyph, const char *name, lv_event_cb_t cb);   // a row that opens something
lv_obj_t *settings_value(lv_obj_t *row, bool chevron);    // a label at the right (left of the chevron of a link row)
lv_obj_t *settings_button(lv_obj_t *row, const char *text, uint32_t color, lv_event_cb_t cb, void *user);
lv_obj_t *settings_dropdown(lv_obj_t *row, int width, lv_event_cb_t cb);
void settings_set_text(lv_obj_t *label, const char *text);   // only when it changed
void settings_rebuild(void);               // the section again, soon (its rows changed)
void settings_show_phone(bool connect);    // the QR code page, with Back to the settings
void settings_show_photos_page(void);      // the same for the page that takes photos
