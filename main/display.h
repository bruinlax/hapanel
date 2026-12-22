// The panel (JD9165 over MIPI-DSI), touch (GT911), backlight and LVGL. LVGL runs in esp_lvgl_port's task; other
// tasks must hold display_lock() while touching LVGL objects.
#pragma once
#include <stdbool.h>
#include "esp_err.h"
#include "driver/i2c_master.h"

esp_err_t display_start(void);
bool display_lock(int timeout_ms);
void display_unlock(void);
void display_set_backlight(int percent);
// The board's shared I2C bus (touch and the audio codec); created on first use.
i2c_master_bus_handle_t board_i2c(void);
const char *display_touch_state(void);
