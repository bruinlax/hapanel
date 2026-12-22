#include "privacy.h"
#include "clock.h"
#include "dash_model.h"
#include "statusbar.h"
#include "audio.h"
#include "store.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "lvgl.h"

#define C_LIVE 0xff5252
extern const lv_font_t mdi_28;

static atomic_int wanted = CAPTURE_OFF, shown = CAPTURE_OFF;
static lv_obj_t *pill, *icon, *text;
static atomic_bool cam_wanted, cam_drawn, cam_shown;
static lv_obj_t *cam;

static atomic_bool muted;
void privacy_init(void) { muted = store_get_int("mic_mute", 0) == 1; }
bool privacy_muted(void) { return muted; }
void privacy_set_muted(bool on) {
    muted = on;
    store_set_int("mic_mute", on ? 1 : 0);
    audio_mic_mute(on);
    printf("PRIVACY microphone %s\n", on ? "muted" : "unmuted");
}
void privacy_want(capture_t c) { wanted = muted ? CAPTURE_OFF : c; }
capture_t privacy_state(void) { return (capture_t)shown; }
bool privacy_wants_recording(void) { return wanted == CAPTURE_RECORDING; }
bool privacy_shown(capture_t c) { return shown >= (int)c; }
const char *privacy_name(capture_t c) { return c == CAPTURE_RECORDING ? "recording" : c == CAPTURE_LISTENING ? "listening" : "off"; }

void privacy_camera_want(bool on) { cam_wanted = on; }
bool privacy_camera_shown(void) { return cam_shown; }
bool privacy_camera_on(void) { return cam_drawn; }

static void camera_tick(void) {
    bool want = cam_wanted;
    lv_obj_set_flag(cam, LV_OBJ_FLAG_HIDDEN, !want);
    if (want) lv_obj_move_foreground(cam);
    if (want && !cam_drawn) lv_refr_now(NULL);   // drawn on the screen before the camera may start
    if (want != cam_drawn) printf("PRIVACY camera %s\n", want ? "on" : "off");
    cam_drawn = want;
    cam_shown = want && screen_level() > 0;
}

// Every 50 ms: draw what is wanted first, then say that it is shown. The sign is the microphone in the status bar (every
// screen has one); a screen without a bar gets the sign in the top-right corner instead, above everything.
static void tick(lv_timer_t *t) {
    (void)t;
    capture_t want = (capture_t)wanted;
    bool rec = want == CAPTURE_RECORDING;
    bool on_bar = statusbar_show_mic(want);
    if (want != CAPTURE_OFF && !on_bar) {
        char g[5];
        if (dash_icon_glyph(rec ? "microphone" : "ear-hearing", g) && strcmp(lv_label_get_text(icon), g)) lv_label_set_text(icon, g);
        lv_obj_set_style_bg_color(pill, lv_color_hex(rec ? C_LIVE : 0x2a333d), 0);
        lv_obj_set_flag(text, LV_OBJ_FLAG_HIDDEN, !rec);
        lv_obj_remove_flag(pill, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(pill);
    } else lv_obj_add_flag(pill, LV_OBJ_FLAG_HIDDEN);
    if (shown < (int)want) lv_refr_now(NULL);   // drawn on the screen before capture may start
    shown = rec && screen_level() <= 0 ? CAPTURE_LISTENING : want;   // recording only once it can be seen
    camera_tick();
    static capture_t said = CAPTURE_OFF;
    if (said != (capture_t)shown) { said = (capture_t)shown; printf("PRIVACY microphone %s\n", privacy_name(said)); }
}

static lv_obj_t *sign(int x, const char *words, lv_obj_t **glyph, lv_obj_t **label) {
    lv_obj_t *p = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(p);
    lv_obj_set_height(p, 36);
    lv_obj_set_width(p, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_hor(p, 12, 0);
    lv_obj_set_style_radius(p, 18, 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(p, lv_color_hex(C_LIVE), 0);
    lv_obj_set_flex_flow(p, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(p, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(p, 6, 0);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_CLICKABLE);   // touches go through to the screen below
    lv_obj_align(p, LV_ALIGN_TOP_RIGHT, x, 6);
    *glyph = lv_label_create(p);
    lv_obj_set_style_text_font(*glyph, &mdi_28, 0);
    lv_label_set_text(*glyph, "");
    *label = lv_label_create(p);
    lv_obj_set_style_text_font(*label, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(*label, lv_color_hex(0xffffff), 0);
    lv_label_set_text(*label, words);
    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
    return p;
}

void privacy_start(void) {
    lv_obj_t *cam_icon, *cam_text;
    char g[5];
    pill = sign(-8, "Recording", &icon, &text);
    cam = sign(-64, "CAMERA ON", &cam_icon, &cam_text);   // left of the microphone of the agents' screen
    lv_obj_set_style_text_color(cam_icon, lv_color_hex(0xffffff), 0);
    if (dash_icon_glyph("camera", g)) lv_label_set_text(cam_icon, g);
    lv_timer_create(tick, 50, NULL);
}
