#include "display.h"
#include "board.h"
#include <stdio.h>
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_jd9165.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_ldo_regulator.h"
#include "esp_check.h"
#include "driver/ledc.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "panel_init.h"

static char touch_state[48] = "off";
static bool backlight_ok;

i2c_master_bus_handle_t board_i2c(void) {
    static i2c_master_bus_handle_t bus;
    static SemaphoreHandle_t lock;
    static StaticSemaphore_t lock_mem;
    if (!lock) lock = xSemaphoreCreateMutexStatic(&lock_mem);
    xSemaphoreTake(lock, portMAX_DELAY);
    if (!bus) {
        i2c_master_bus_config_t cfg = {.i2c_port = 0, .sda_io_num = BOARD_I2C_SDA, .scl_io_num = BOARD_I2C_SCL,
                                       .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
                                       .flags.enable_internal_pullup = true};
        if (i2c_new_master_bus(&cfg, &bus) != ESP_OK) bus = NULL;
    }
    xSemaphoreGive(lock);
    return bus;
}

bool display_lock(int timeout_ms) { return lvgl_port_lock(timeout_ms); }
void display_unlock(void) { lvgl_port_unlock(); }
const char *display_touch_state(void) { return touch_state; }

void display_set_backlight(int percent) {
    if (!backlight_ok) return;
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, percent * 1023 / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

// Touch is optional: without it the screen, the web page and the consoles still work.
static void touch_start(lv_display_t *disp) {
    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_touch_handle_t touch = NULL;
    esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
    esp_lcd_touch_config_t cfg = {.x_max = BOARD_SCREEN_W, .y_max = BOARD_SCREEN_H, .rst_gpio_num = -1, .int_gpio_num = -1};
    i2c_master_bus_handle_t bus = board_i2c();
    const char *step = "i2c";
    esp_err_t err = bus ? ESP_OK : ESP_FAIL;
    if (err == ESP_OK) { step = "io"; err = esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io); }
    if (err == ESP_OK) { step = "gt911"; err = esp_lcd_touch_new_i2c_gt911(io, &cfg, &touch); }
    if (err == ESP_OK) {
        lvgl_port_touch_cfg_t t = {.disp = disp, .handle = touch};
        if (!lvgl_port_add_touch(&t)) { step = "lvgl"; err = ESP_FAIL; }
    }
    if (err == ESP_OK) { snprintf(touch_state, sizeof(touch_state), "ok"); return; }
    snprintf(touch_state, sizeof(touch_state), "error %s %s", step, esp_err_to_name(err));
    printf("DISPLAY touch unavailable (%s)\n", touch_state);
    if (touch) esp_lcd_touch_del(touch);
    if (io) esp_lcd_panel_io_del(io);
}

esp_err_t display_start(void) {
    // The DSI PHY is powered from LDO channel 3 at 2.5 V.
    static esp_ldo_channel_handle_t ldo;
    esp_ldo_channel_config_t power = {.chan_id = 3, .voltage_mv = 2500};
    ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&power, &ldo), "display", "ldo");

    esp_lcd_dsi_bus_handle_t bus;
    esp_lcd_dsi_bus_config_t bus_cfg = {.bus_id = 0, .num_data_lanes = 2, .lane_bit_rate_mbps = 750};
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_cfg, &bus), "display", "dsi bus");
    esp_lcd_panel_io_handle_t io;
    esp_lcd_dbi_io_config_t dbi = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(bus, &dbi, &io), "display", "dbi");
    esp_lcd_dpi_panel_config_t dpi = {
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT, .dpi_clock_freq_mhz = 48, .virtual_channel = 0,
        .in_color_format = LCD_COLOR_FMT_RGB565, .out_color_format = LCD_COLOR_FMT_RGB565, .num_fbs = 1,
        .video_timing = {.h_size = BOARD_SCREEN_W, .v_size = BOARD_SCREEN_H, .hsync_back_porch = 136,
                         .hsync_pulse_width = 24, .hsync_front_porch = 96, .vsync_back_porch = 21,
                         .vsync_pulse_width = 2, .vsync_front_porch = 12}};
    jd9165_vendor_config_t vendor = {.init_cmds = lcd_cmd, .init_cmds_size = sizeof(lcd_cmd) / sizeof(lcd_cmd[0]),
                                     .mipi_config = {.dsi_bus = bus, .dpi_config = &dpi}};
    esp_lcd_panel_dev_config_t dev = {.reset_gpio_num = 0, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
                                      .bits_per_pixel = 16, .vendor_config = &vendor};
    esp_lcd_panel_handle_t panel;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_jd9165(io, &dev, &panel), "display", "panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), "display", "reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), "display", "init");
    ESP_RETURN_ON_ERROR(esp_lcd_dpi_panel_enable_dma2d(panel), "display", "dma2d");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel, true), "display", "on");

    lvgl_port_cfg_t lv = ESP_LVGL_PORT_INIT_CONFIG();
    // The default, 7168 bytes, left under 900. LVGL draws an object inside its parent's drawing, about 625 bytes a level;
    // a label on a dashboard card is the deepest, at some 6300. In internal RAM, not PSRAM: handlers here save settings,
    // and a stack in PSRAM cannot be reached while flash is written.
    lv.task_stack = 12288;
    ESP_RETURN_ON_ERROR(lvgl_port_init(&lv), "display", "lvgl");
    lvgl_port_display_cfg_t dc = {.io_handle = io, .panel_handle = panel, .buffer_size = BOARD_SCREEN_W * 100,
                                  .double_buffer = true, .hres = BOARD_SCREEN_W, .vres = BOARD_SCREEN_H,
                                  .color_format = LV_COLOR_FORMAT_RGB565, .flags = {.buff_spiram = true}};
    lvgl_port_display_dsi_cfg_t dsi = {0};
    lv_display_t *disp = lvgl_port_add_disp_dsi(&dc, &dsi);
    if (!disp) return ESP_FAIL;
    touch_start(disp);

    // Backlight: PWM on GPIO 23. Starts at the configured level (not full: weak supplies brown out).
    ledc_timer_config_t timer = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
                                 .timer_num = LEDC_TIMER_1, .freq_hz = 5000, .clk_cfg = LEDC_AUTO_CLK};
    ledc_channel_config_t ch = {.gpio_num = BOARD_BACKLIGHT_GPIO, .speed_mode = LEDC_LOW_SPEED_MODE,
                                .channel = LEDC_CHANNEL_0, .timer_sel = LEDC_TIMER_1,
                                .duty = CONFIG_HAPANEL_BACKLIGHT_PERCENT * 1023 / 100};
    backlight_ok = ledc_timer_config(&timer) == ESP_OK && ledc_channel_config(&ch) == ESP_OK;
    if (!backlight_ok) printf("DISPLAY backlight unavailable\n");
    return ESP_OK;
}
