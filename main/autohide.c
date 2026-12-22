#include "autohide.h"
#include "brightness.h"

static uint32_t shown_at;   // for all: only one screen is in front

static void tick(lv_timer_t *t) {
    lv_obj_t *bar = lv_timer_get_user_data(t);
    if (brightness_showing()) shown_at = lv_tick_get();
    if (autohide_shown(bar) && lv_tick_elaps(shown_at) >= AUTOHIDE_MS && lv_display_get_inactive_time(NULL) >= AUTOHIDE_MS) autohide_show(bar, false);
}
static void on_delete(lv_event_t *e) { lv_timer_delete(lv_event_get_user_data(e)); }

void autohide_add(lv_obj_t *bar) {
    lv_obj_add_flag(bar, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(bar, on_delete, LV_EVENT_DELETE, lv_timer_create(tick, 100, bar));
}
void autohide_show(lv_obj_t *bar, bool on) {
    lv_obj_set_hidden(bar, !on);
    shown_at = lv_tick_get();
}
bool autohide_shown(lv_obj_t *bar) { return !lv_obj_has_flag(bar, LV_OBJ_FLAG_HIDDEN); }
