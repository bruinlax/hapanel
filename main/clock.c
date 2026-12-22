// The time from Home Assistant, the clock screen, and the screen's brightness (see clock.h).
#include "stacks.h"
#include "clock.h"
#include "brightness.h"
#include "agent_look.h"
#include "app.h"
#include "agent_ui.h"
#include "agent_choose.h"
#include "camera_view.h"
#include "photo_show.h"
#include "settings.h"
#include "update.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "board.h"
#include "dash_ui.h"
#include "display.h"
#include "ha_ws.h"
#include "timesub.h"
#include "statusbar.h"
#include "status.h"
#include "store.h"
#include "ui.h"
#include "privacy.h"
#include "net.h"
#include "timezone.h"
#include <sys/time.h>
#include "esp_netif_sntp.h"
#include "fonts/clock_font.h"
#include "fonts/date_font.h"

// The look: the time large and white, the date under it, muted.
#define C_BG 0x000000
#define C_TIME 0xf3f6fc
#define C_DATE 0xa5b3c6
#define GAP 8
// Brightness while the clock shows: by day, at night (07:00 to 19:00 counts as day), and before the time is known.
#define DAY_LEVEL 60
#define NIGHT_LEVEL 8
#define DAY_START (7 * 60)
#define DAY_END (19 * 60)
#define DEFAULT_CLOCK_AFTER 120
#define TEMPLATE "{{ now().timestamp() | int }} {{ now().strftime('%z') }}"

// ---------------------------------------------------------------- the time
static volatile int64_t base_epoch, base_us;   // Home Assistant's time and when it arrived (esp_timer)
static volatile int offset_s;                   // its UTC offset
static timesub_t sub;

static void on_time(const ha_msg_t *m, void *ctx) {
    (void)ctx;
    if (m->type == HA_MSG_RESULT && !m->success) {   // refused (a template error, a Home Assistant that says no)
        printf("CLOCK Home Assistant refused the time subscription: %s\n", m->error_code);
        timesub_failed(&sub, m->id, false);
        return;
    }
    if (m->type != HA_MSG_EVENT) return;
    const cJSON *t = cJSON_GetObjectItemCaseSensitive(m->event, "type");
    if (cJSON_IsString(t) && !strcmp(t->valuestring, "error")) { timesub_failed(&sub, m->id, true); return; }   // link lost
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(m->event, "result");
    long long epoch; char zone[8];
    if (!cJSON_IsString(r) || sscanf(r->valuestring, "%lld %7s", &epoch, zone) != 2 || epoch < 1600000000) return;
    int z = atoi(zone);   // +HHMM / -HHMM
    int off = (abs(z) / 100 * 3600 + abs(z) % 100 * 60) * (z < 0 ? -1 : 1);
    base_us = esp_timer_get_time();
    base_epoch = epoch;
    offset_s = off;
    timesub_ok(&sub);
}

static int subscribe(void *ctx) {
    (void)ctx;
    cJSON *cmd = cJSON_CreateObject();
    if (!cmd) return 0;
    cJSON_AddStringToObject(cmd, "type", "render_template");
    cJSON_AddStringToObject(cmd, "template", TEMPLATE);
    int id = ha_ws_subscribe(cmd, on_time, NULL);
    cJSON_Delete(cmd);
    return id;
}
static void forget(int id, void *ctx) { (void)ctx; ha_ws_forget(id); }

// Subscribes whenever the link is up and the subscription is not (a lost link ends every subscription); a refused
// one is forgotten and tried again later, less and less often (timesub.h).
static char zone[40];
static bool time_set(void) { return time(NULL) > 1600000000; }
static void apply_zone(void) {
    int i = timezone_find(zone);
    setenv("TZ", i < 0 ? "UTC0" : TIMEZONES[i].posix, 1);
    tzset();
}
const char *clock_zone(void) { return zone; }
bool clock_set_zone(const char *iana) {
    int i = timezone_find(iana);
    if (i < 0) return false;
    snprintf(zone, sizeof(zone), "%.*s", (int)strcspn(TIMEZONES[i].iana, " "), TIMEZONES[i].iana);
    store_set_str("tz", zone);
    apply_zone();
    return true;
}
void clock_hint(int64_t epoch) {
    if (time_set() || epoch < 1600000000 || epoch > 4102444800) return;
    struct timeval t = {.tv_sec = epoch};
    settimeofday(&t, NULL);
    printf("CLOCK set by a connected computer\n");
}

static void time_task(void *arg) {
    bool asked = false;
    sub.subscribe = subscribe;
    sub.forget = forget;
    for (;;) {
        if (!asked && net_has_ip()) {
            esp_sntp_config_t c = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            asked = true;
            if (esp_netif_sntp_init(&c) != ESP_OK) printf("CLOCK no internet time\n");
        }
        timesub_tick(&sub, esp_timer_get_time(), ha_ws_ready());
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

bool clock_local(struct tm *out) {
    if (!base_epoch) {
        time_t t = time(NULL);
        if (!time_set()) return false;
        localtime_r(&t, out);
        return true;
    }
    time_t t = (time_t)(base_epoch + (esp_timer_get_time() - base_us) / 1000000 + offset_s);
    gmtime_r(&t, out);
    return true;
}

bool clock_text(char *out, size_t size) {
    struct tm tm;
    if (!clock_local(&tm)) return false;
    int h = tm.tm_hour % 12;
    snprintf(out, size, "%d:%02d", h ? h : 12, tm.tm_min);
    return true;
}

const lv_font_t *clock_big_font(void) { return &clock_font; }
const lv_font_t *clock_date_font(void) { return &date_font; }

void clock_date(char *out, size_t size) {
    static const char *const days[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    static const char *const months[] = {"January", "February", "March", "April", "May", "June", "July", "August",
                                         "September", "October", "November", "December"};
    struct tm tm;
    if (!clock_local(&tm)) { out[0] = 0; return; }
    snprintf(out, size, "%s %d %s", days[tm.tm_wday], tm.tm_mday, months[tm.tm_mon]);
}

// ---------------------------------------------------------------- settings
int clock_after(void) { return store_get_int("clock_after", DEFAULT_CLOCK_AFTER); }
void clock_set_after(int s) { store_set_int("clock_after", s); }
int screen_off_after(void) { return store_get_int("off_after", 0); }
void screen_set_off_after(int s) { store_set_int("off_after", s); }

// ---------------------------------------------------------------- the screen
static lv_obj_t *scr, *time_label, *date_label;
static volatile int brightness = 100;
static volatile bool forced_off, wake_now;
static int shown_level = -1;
#define RECORDING_LEVEL 30   // the least the backlight shows while the microphone records
static bool asleep;   // the screen is off for lack of touches
static int saver_test_s, off_test_s;
void clock_test_off(int seconds) { off_test_s = seconds; }
void clock_test_saver(int seconds) { saver_test_s = seconds; }

static void set_level(int level) {
    if (level != shown_level) {
        display_set_backlight(level);
        if ((level == 0) != (shown_level == 0) || level == RECORDING_LEVEL) printf("SCREEN backlight %d\n", level);
        shown_level = level;
    }
}

void screen_set_on(bool on) { forced_off = !on; if (on) wake_now = true; }
static volatile int64_t brightness_changed_us;   // saved a few seconds after the last change, not on every command
#define SAVE_AFTER_US 5000000LL
void screen_set_brightness(int percent) {
    if (percent <= 0) { forced_off = true; return; }
    brightness = percent > 100 ? 100 : percent;
    brightness_changed_us = esp_timer_get_time();
    forced_off = false;
    wake_now = true;
}
int screen_brightness(void) { return brightness; }
void screen_slide_brightness(int percent) {
    brightness = percent;
    brightness_changed_us = 0;   // stored when it is let go
    set_level(percent);
}
void screen_save_brightness(void) { brightness_changed_us = 0; store_set_int("brightness", brightness); }
int screen_level(void) { return shown_level; }
bool screen_on(void) { return !forced_off && !asleep; }
void screen_wake(void) { forced_off = false; wake_now = true; }

bool clock_showing(void) { return scr && lv_screen_active() == scr; }

// The screen saver (docs/PHOTOS.md): photos (photo_show.c) or this clock, and the screen it covers and goes back to.
static bool saver_clock;
static lv_obj_t *behind;   // NULL: the app's own screen

bool clock_saver(void) { return saver_clock && clock_showing(); }
lv_obj_t *clock_behind(lv_obj_t *active) {
    if (clock_showing()) active = saver_clock ? behind : NULL;
    else if (photo_saver_active()) active = behind;
    return active && lv_obj_is_valid(active) ? active : NULL;
}

static void leave(void *arg) {
    (void)arg;
    if (!clock_showing() && !photo_saver_active()) return;
    lv_obj_t *agent = agent_ui_screen(), *back = clock_behind(lv_screen_active());   // a message or a prompt still waiting comes back first
    lv_screen_load(agent ? agent : back ? back : ui_main_screen());
    if (saver_clock || back) printf("SAVER ended\n");
    saver_clock = false;
    behind = NULL;
}
void clock_leave(void) { leave(NULL); }

// A touch on the clock goes to the dashboard. The finger's press and release are used up here, so the control that
// comes back under it is not pressed.
void clock_leave_on_touch(lv_event_t *e) {
    (void)e;
    lv_indev_t *i = lv_indev_active();
    if (i) lv_indev_wait_release(i);   // (lv_indev_stop_processing, asked from here, would also swallow the next touch)
    lv_async_call(leave, NULL);
}

static void update_text(void) {
    char t[12], d[48];
    if (!clock_text(t, sizeof(t))) snprintf(t, sizeof(t), "--:--");
    clock_date(d, sizeof(d));
    if (strcmp(lv_label_get_text(time_label), t)) lv_label_set_text(time_label, t);
    if (strcmp(lv_label_get_text(date_label), d)) lv_label_set_text(date_label, d);
    int x = 0, y = 0;
    if (saver_clock) photo_drift(lv_tick_get() / 60000, &x, &y);   // for hours on end: not always in the same place
    lv_obj_set_style_translate_x(time_label, x, 0); lv_obj_set_style_translate_y(time_label, y, 0);
    lv_obj_set_style_translate_x(date_label, x, 0); lv_obj_set_style_translate_y(date_label, y, 0);
}

void clock_show(void) {
    if (!scr || clock_showing()) return;
    saver_clock = false;
    update_text();
    lv_screen_load(scr);
    printf("CLOCK shown\n");
}

static int clock_level(void) {
    struct tm tm;
    int level = DAY_LEVEL;
    if (clock_local(&tm)) {
        int m = tm.tm_hour * 60 + tm.tm_min;
        level = m >= DAY_START && m < DAY_END ? DAY_LEVEL : NIGHT_LEVEL;
    }
    return level < brightness ? level : brightness;
}

static bool voice_busy(void) {
    status_t s;
    status_get(&s);
    return s.voice != VOICE_IDLE || privacy_wants_recording();   // the card (voice_ui.c) is seen
}

// While the microphone records, the screen is never dark: the recording sign must be visible, also after "screen off"
// from Home Assistant or the off-after-no-touch timer. privacy.c keeps nothing until it is lit.
static bool recording(void) {
    status_t s;
    status_get(&s);
    return s.voice == VOICE_RECORDING || privacy_wants_recording();
}

// Not over something that is used without touching the screen, or that waits for an answer.
static bool saver_must_wait(void) {
    return agent_ui_screen() || agent_choose_waiting() || agent_look_busy() || camera_view_wanted() || voice_busy() || update_in_progress() || settings_setting_up();
}

static void saver_start(bool photos) {
    if (photos ? photo_saver_active() : saver_clock && clock_showing()) return;
    lv_obj_t *under = clock_behind(lv_screen_active());
    if (photos) { photo_saver_begin(); lv_screen_load(photo_show_screen()); saver_clock = false; }
    else { clock_show(); saver_clock = true; }
    behind = under;
    printf("SAVER %s\n", photos ? "photos" : "clock");
}

// One idle time decides what the screen does (photo_rest in photo_rules.c): the screen saver, or the clock; then off.
static void tick(lv_timer_t *t) {
    (void)t;
    if (brightness_changed_us && esp_timer_get_time() - brightness_changed_us >= SAVE_AFTER_US) {
        brightness_changed_us = 0;
        store_set_int("brightness", brightness);
    }
    bool woken = wake_now || voice_busy();
    if (woken) { wake_now = false; lv_display_trigger_activity(NULL); }
    if (clock_showing()) update_text();
    if (forced_off) { set_level(recording() ? RECORDING_LEVEL : 0); return; }
    status_t s;
    status_get(&s);
    if (s.setup_ap[0] && !s.ip[0]) { asleep = false; set_level(brightness); return; }   // setting up: keep the QR codes up
    char known[12];
    photo_settings_t p = photo_settings();
    lv_obj_t *active = lv_screen_active();
    rest_in_t in = {.idle_s = camera_view_keeps_on() || agent_look_keeps_on() || brightness_showing() ? 0 : lv_display_get_inactive_time(NULL) / 1000,   // live video keeps it on
                    .clock_s = clock_after(), .off_s = off_test_s ? off_test_s : screen_off_after(), .saver = p.saver, .saver_s = saver_test_s ? saver_test_s : p.saver_s,
                    .photos = photo_playable(), .time_known = clock_text(known, sizeof(known)),   // no clock before the time is known
                    // The Dashboard has the time on it already, and the mascot; a slideshow is there to be seen: only dimmed.
                    .stays = active == dashboard_app.screen() || (photo_show_active() && !photo_saver_active()),
                    .busy = p.saver != SAVER_OFF && saver_must_wait()};
    rest_t rest = photo_rest(&in);
    if (rest == REST_OFF) {
        if (!asleep) { asleep = true; if (!photo_saver_active()) clock_show(); printf("CLOCK screen off\n"); }
        set_level(0);   // the touch that wakes it lands on the clock, or the screen saver, which only go back to what was there
        return;
    }
    asleep = false;
    if (photo_saver_active() ? woken || rest == REST_NONE : clock_showing() && (saver_clock ? woken || update_in_progress() : in.idle_s < 1 && voice_busy())) leave(NULL);
    else if (rest == REST_CLOCK) clock_show();
    else if (rest == REST_SAVER_PHOTOS || rest == REST_SAVER_CLOCK) saver_start(rest == REST_SAVER_PHOTOS);
    int level = clock_showing() || rest != REST_NONE ? clock_level() : brightness;
    if (brightness_showing() && level < BRIGHTNESS_MIN) level = BRIGHTNESS_MIN;   // Home Assistant can set less: the slider is still found
    set_level(recording() && level < RECORDING_LEVEL ? RECORDING_LEVEL : level);
}

void clock_start(void) {
    brightness = store_get_int("brightness", 100);
    store_get_str("tz", zone, sizeof(zone));
    apply_zone();
    scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *bg = lv_obj_create(scr);
    lv_obj_remove_style_all(bg);
    lv_obj_set_size(bg, BOARD_SCREEN_W, BOARD_SCREEN_H);
    lv_obj_remove_flag(bg, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(bg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(bg, clock_leave_on_touch, LV_EVENT_PRESSED, NULL);
    lv_obj_set_flex_flow(bg, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(bg, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(bg, GAP, 0);
    time_label = lv_label_create(bg);
    lv_obj_set_style_text_font(time_label, &clock_font, 0);
    lv_obj_set_style_text_color(time_label, lv_color_hex(C_TIME), 0);
    lv_label_set_text(time_label, "");
    date_label = lv_label_create(bg);
    lv_obj_set_style_text_font(date_label, &date_font, 0);
    lv_obj_set_style_text_color(date_label, lv_color_hex(C_DATE), 0);
    lv_label_set_text(date_label, "");
    // The microphone and camera indicators stay visible over the clock.
    lv_obj_t *bar = lv_obj_create(scr);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, BOARD_SCREEN_W, STATUSBAR_H);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    statusbar_add(bar, STATUSBAR_PRIVACY_ONLY);
    update_text();
    lv_timer_create(tick, 500, NULL);
    task_in_psram(time_task, "clock", 4096, 3, NULL, tskNO_AFFINITY);
}
