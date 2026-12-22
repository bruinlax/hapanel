#include "brightness.h"
#include <stdio.h>
#include "clock.h"
#include "icons.h"
#include "mqtt_link.h"
#include "statusbar.h"

#define C_CARD 0x1a222c
#define C_LINE 0x2a3440
#define C_TEXT 0xeef2f6
#define C_DIM 0x7d8894
#define CLOSE_MS 5000

static lv_obj_t *root, *slider, *value, *over;   // over: the screen it was opened on
static lv_timer_t *timer;
static uint32_t used_at;

bool brightness_showing(void) { return root; }

static void close_it(void) {
    if (!root) return;
    lv_timer_delete(timer);
    lv_obj_add_flag(root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_delete_async(root);   // it may be the one that was touched
    root = NULL;
    printf("BRIGHTNESS closed at %d\n", screen_brightness());
}

static void show(int percent) { lv_label_set_text_fmt(value, "%d%%", percent); }

static void on_outside(lv_event_t *e) { if (lv_event_get_target(e) == lv_event_get_current_target(e)) close_it(); }

static void on_slide(lv_event_t *e) {
    used_at = lv_tick_get();
    int v = lv_slider_get_value(slider);
    show(v);
    if (lv_event_get_code(e) == LV_EVENT_VALUE_CHANGED) { screen_slide_brightness(v); return; }
    screen_save_brightness();   // let go
    mqtt_link_state_changed();
}

static void tick(lv_timer_t *t) {
    (void)t;
    if (lv_slider_is_dragged(slider)) used_at = lv_tick_get();
    else if (lv_slider_get_value(slider) != screen_brightness() && screen_brightness() >= BRIGHTNESS_MIN) {   // Home Assistant or an assistant changed it
        lv_slider_set_value(slider, screen_brightness(), LV_ANIM_OFF);
        show(screen_brightness());
        used_at = lv_tick_get();
    }
    if (lv_tick_elaps(used_at) > CLOSE_MS || lv_screen_active() != over || !screen_on()) close_it();   // over: a message or the clock came
}

void brightness_open(void) {
    if (root) return;
    over = lv_screen_active();
    root = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, lv_pct(100), lv_pct(100));
    lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE);      // takes every touch, so that nothing underneath is pressed
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(root, on_outside, LV_EVENT_CLICKED, NULL);
    lv_obj_t *card = lv_obj_create(root);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, 640, 104);
    lv_obj_align(card, LV_ALIGN_TOP_MID, 0, STATUSBAR_H + 32);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(card, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 24, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(C_LINE), 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_t *sun = lv_label_create(card);
    lv_obj_set_style_text_font(sun, &mdi_36, 0);
    lv_obj_set_style_text_color(sun, lv_color_hex(C_TEXT), 0);
    lv_label_set_text(sun, MDI_BRIGHTNESS);
    lv_obj_align(sun, LV_ALIGN_LEFT_MID, 32, 0);
    slider = lv_slider_create(card);
    lv_slider_set_range(slider, BRIGHTNESS_MIN, 100);
    int now = screen_brightness();
    lv_slider_set_value(slider, now, LV_ANIM_OFF);
    lv_obj_set_size(slider, 408, 16);
    lv_obj_align(slider, LV_ALIGN_LEFT_MID, 104, 0);
    lv_obj_set_ext_click_area(slider, 32);
    lv_obj_add_event_cb(slider, on_slide, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(slider, on_slide, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(slider, on_slide, LV_EVENT_PRESS_LOST, NULL);
    value = lv_label_create(card);
    lv_obj_set_style_text_font(value, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(value, lv_color_hex(C_DIM), 0);
    lv_obj_align(value, LV_ALIGN_RIGHT_MID, -28, 0);
    show(now);
    used_at = lv_tick_get();
    timer = lv_timer_create(tick, 100, NULL);
    printf("BRIGHTNESS open\n");
}
void brightness_opener(lv_event_t *e) { (void)e; brightness_open(); }
