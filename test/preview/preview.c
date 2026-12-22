// The Dashboard and the assistants' screens as pictures: the firmware's own files (dashboard_app.c, agent_ui.c,
// statusbar.c, mascot*.c, routine.c) and LVGL on this computer, with the rest of the panel pretended here.
//   preview SCRIPT > frames     SCRIPT: "ms:event,ms:event,...,ms:end"; RGB565 frames of 1024 x 600, 25 a second
// Events: connect, away, ask, record, sent, message, urgent, choose (three choices), choose6 (the longest texts), choosew (wide letters), pick, dismiss, hear, quiet, face=NAME, hold=NAME, clear, tap (on the mascot), day=1224, wear=WHAT.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "agent.h"
#include "agent_choose.h"
#include "agent_keys.h"
#include "agent_look.h"
#include "agent_ui.h"
#include "app.h"
#include "audio.h"
#include "clock.h"
#include "dash_ui.h"
#include "mascot_view.h"
#include "privacy.h"
#include "settings.h"
#include "status.h"
#include "store.h"
#include "statusbar.h"
#include "tailnet.h"

static uint32_t now, finger;
static int clients, face = -1;
static bool once;
static int day;   // what the mascot's hat goes by: month * 100 + day, 0: not known
static unsigned face_round, id;
static agent_mode_t mode;
static agent_req_t req;
static agent_question_t question;
static int picked;
static voice_state_t voice;
static capture_t mic = CAPTURE_LISTENING;

int agent_clients(char *who, size_t n) { snprintf(who, n, "%s", clients ? "MCP: Claude Code (100.100.0.11)" : ""); return clients; }
int agent_face(bool *o, unsigned *r) { *o = once; *r = face_round; return face; }
bool agent_take_focus(void) { return false; }
agent_mode_t agent_view(uint32_t *i, int *left) { *i = id; *left = mode == AGENT_SHOW_ASK ? -1 : mode == AGENT_SHOW_CHOICES ? 118 : 24; return mode; }
void agent_view_full(agent_view_t *v) { v->mode = agent_view(&v->id, &v->left); v->seconds = 30; v->req = req; }
bool agent_choose_get(agent_question_t *q) { *q = question; return true; }
bool agent_choose_waiting(void) { return !picked; }
bool agent_choose_pick(uint32_t i, int choice) { (void)i; picked = choice; return true; }
void agent_choose_dismiss(uint32_t i) { (void)i; }
void agent_allow(uint32_t i) { (void)i; }
void agent_deny(uint32_t i) { (void)i; }
void agent_done(uint32_t i) { (void)i; }
void agent_cancel(uint32_t i) { (void)i; }
void agent_dismiss(uint32_t i) { (void)i; }
int agent_level(bool *s) { *s = now / 400 % 3 != 0; return *s ? 40 + now / 40 % 7 * 6 : 8; }
const char *agent_listen_result(uint32_t i) { (void)i; return "ready"; }
int agent_key_last_seen_s(const char *i) { (void)i; return -1; }
sound_t agent_sound(void) { return 0; }
void agent_set_sound(sound_t s) { (void)s; }
int agent_keys_list(agent_key_t *k) { (void)k; return 0; }
bool agent_look_allowed(void) { return true; }
void agent_look_set_allowed(bool on) { (void)on; }
bool agent_look_open(void) { return false; }
look_aside_t agent_look_aside(void) { return LOOK_IDLE_NOW; }
void agent_look_seen(bool on) { (void)on; }
void agent_look_draw(lv_obj_t *s, int top) { (void)s; (void)top; }
void agent_look_draw_tick(int left) { (void)left; }
bool agent_key_remove(const char *i) { (void)i; return true; }
void agent_keys_remove_all(void) {}
void status_get(status_t *s) { memset(s, 0, sizeof(*s)); s->net = NET_CONNECTED; s->rssi = -50; s->ha = HA_CONNECTED; s->voice = voice; }
bool clock_text(char *o, size_t n) { snprintf(o, n, "12:48"); return true; }
void clock_date(char *o, size_t n) { snprintf(o, n, "Wednesday 23 September"); }
bool clock_local(struct tm *t) { memset(t, 0, sizeof(*t)); t->tm_mon = day / 100 - 1; t->tm_mday = day % 100; return day; }
bool store_get_str(const char *k, char *o, size_t n) { (void)k; (void)o; (void)n; return false; }
esp_err_t store_set_str(const char *k, const char *v) { (void)k; (void)v; return 0; }
bool clock_showing(void) { return false; }
void clock_show(void) {}
bool screen_on(void) { return true; }
bool tailnet_on(void) { return true; }
const char *tailnet_state(void) { return "connected"; }
int audio_volume(void) { return 45; }
bool privacy_muted(void) { return false; }
capture_t privacy_state(void) { return mic; }
ui_app_t ui_app(void) { return APP_DASHBOARD; }
void ui_open(ui_app_t a) { (void)a; }
void ui_focus(ui_app_t a) { (void)a; }
bool ui_touch_is_remote(void) { return false; }
lv_obj_t *ui_main_screen(void) { return dashboard_app.screen(); }
lv_obj_t *ui_status_screen(void) { return NULL; }
void settings_open(ui_app_t a) { (void)a; }
void settings_open_phone(bool a) { (void)a; }
void settings_show_phone(bool a) { (void)a; }
void settings_rebuild(void) {}
void settings_set_text(lv_obj_t *l, const char *t) { lv_label_set_text(l, t); }
lv_obj_t *settings_row(lv_obj_t *l, const char *g, const char *t) { (void)l; (void)g; (void)t; return NULL; }
lv_obj_t *settings_row2(lv_obj_t *l, const char *g, const char *t, const char *s, lv_obj_t **v) { (void)l; (void)g; (void)t; (void)s; (void)v; return NULL; }
lv_obj_t *settings_value(lv_obj_t *r, bool b) { (void)r; (void)b; return NULL; }
lv_obj_t *settings_button(lv_obj_t *r, const char *t, uint32_t c, lv_event_cb_t cb, void *u) { (void)r; (void)t; (void)c; (void)cb; (void)u; return NULL; }
lv_obj_t *settings_link(lv_obj_t *l, const char *g, const char *t, lv_event_cb_t cb) { (void)l; (void)g; (void)t; (void)cb; return NULL; }
lv_obj_t *settings_dropdown(lv_obj_t *r, int w, lv_event_cb_t cb) { (void)r; (void)w; (void)cb; return NULL; }
void dash_ui_markdown(lv_obj_t *sg, const char *t) {   // plain here; the panel shows light markdown
    lv_span_t *s = lv_spangroup_add_span(sg);
    lv_span_set_text(s, t);
    lv_style_set_text_font(lv_span_get_style(s), &lv_font_montserrat_28);
    lv_style_set_text_color(lv_span_get_style(s), lv_color_hex(0xeef2f6));
    lv_spangroup_refresh(sg);
}

static void event(const char *e) {
    memset(&req, 0, sizeof(req));
    snprintf(req.from, sizeof(req.from), "Claude Code");
    if (!strcmp(e, "connect")) clients = 1;
    else if (!strcmp(e, "away")) clients = 0;
    else if (!strcmp(e, "ask") || !strcmp(e, "record")) {
        if (e[0] == 'a') id++;
        mode = e[0] == 'a' ? AGENT_SHOW_ASK : AGENT_SHOW_RECORDING;
        mic = e[0] == 'a' ? CAPTURE_LISTENING : CAPTURE_RECORDING;
        snprintf(req.text, sizeof(req.text), "The tests pass. Shall I merge the change now, or would you like to look at it first?");
    } else if (!strcmp(e, "message") || !strcmp(e, "urgent") || !strcmp(e, "chosen")) {
        id++;
        mode = AGENT_SHOW_MESSAGE;
        req.urgent = e[0] == 'u';
        req.expires = e[0] == 'c' ? 5 : 0;
        snprintf(req.title, sizeof(req.title), "%s", req.urgent ? "The backup failed" : "The build has finished");
        if (req.expires) { req.title[0] = 0; snprintf(req.text, sizeof(req.text), "You chose: Pizza"); }
        else snprintf(req.text, sizeof(req.text), "%s", req.urgent ? "The disk is full: nothing has been saved since this morning. Free some space, then start it again."
                                                    : "All 214 checks passed in 6 minutes. The new version is ready to look at whenever you are.");
    } else if (!strncmp(e, "choose", 6)) {
        static const char *const three[] = {"Pizza", "Salad", "Skip it"};
        static const char *const six[] = {"Merge it now and deploy to staging today", "Merge it now, but deploy tomorrow please", "Wait until the review has been completed",
                                          "Show me the whole list of changes first!", "Run all of the slow tests one more time.", "Close it: we will do this another way..."};
        id++; picked = 0;
        mode = AGENT_SHOW_CHOICES;
        memset(&question, 0, sizeof(question));
        question.count = e[6] ? 6 : 3;
        snprintf(question.from, sizeof(question.from), "%s", e[6] ? "Claude Code on the big computer." : "Claude Code");
        snprintf(req.from, sizeof(req.from), "%s", question.from);
        snprintf(question.text, sizeof(question.text), "%s", !e[6] ? "Lunch?" : "The tests pass, but the change touches the update path and the storage format, so going back "
                 "would need a cable. There are two open comments from yesterday's review. What would you like me to do next with it?");
        for (int i = 0; i < question.count; i++) snprintf(question.choices[i], sizeof(question.choices[i]), "%s", e[6] ? six[i] : three[i]);
        if (e[6] == 'w') {
            memset(question.text, 'W', AGENT_ASK_MAX);
            for (int i = 0; i < 6; i++) memset(question.choices[i], 'W', AGENT_CHOICE_MAX);
        }
        fprintf(stderr, "question %zu, first choice %zu\n", strlen(question.text), strlen(question.choices[0]));
    } else if (!strcmp(e, "pick")) finger = now + 60;
    else if (!strcmp(e, "sent") || !strcmp(e, "dismiss")) { mode = AGENT_SHOW_NOTHING; mic = CAPTURE_LISTENING; }
    else if (!strcmp(e, "hear")) { voice = VOICE_RECORDING; mic = CAPTURE_RECORDING; }
    else if (!strcmp(e, "quiet")) { voice = VOICE_IDLE; mic = CAPTURE_LISTENING; }
    else if (!strcmp(e, "clear")) face = -1;
    else if (!strcmp(e, "tap")) finger = now + 60;
    else if (!strncmp(e, "day=", 4)) day = atoi(e + 4);
    else if (!strncmp(e, "wear=", 5)) { if (!mascot_wear_set(e + 5)) { fprintf(stderr, "nothing called %s\n", e + 5); exit(1); } }
    else if (!strncmp(e, "face=", 5) || !strncmp(e, "hold=", 5)) {
        face = mascot_face_find(e + 5); once = e[0] == 'f'; face_round++;
        if (face < 0) { fprintf(stderr, "no face %s\n", e + 5); exit(1); }
    } else { fprintf(stderr, "what is %s?\n", e); exit(1); }
    statusbar_show_mic(mic);
}

static uint16_t frame[1024 * 600];
static void flush(lv_display_t *d, const lv_area_t *a, uint8_t *px) { (void)a; (void)px; lv_display_flush_ready(d); }
static void touch(lv_indev_t *i, lv_indev_data_t *d) {
    (void)i;
    d->point = mode == AGENT_SHOW_CHOICES ? (lv_point_t){312, 400} : (lv_point_t){312, 260};
    d->state = now < finger ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}
static uint32_t tick(void) { return now; }

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    char names[256];
    FILE *frames = fdopen(dup(1), "wb");   // what the firmware prints goes to the log
    dup2(2, 1);
    lv_init();
    lv_tick_set_cb(tick);
    lv_display_t *d = lv_display_create(1024, 600);
    lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(d, frame, NULL, sizeof(frame), LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(d, flush);
    lv_indev_t *in = lv_indev_create();
    lv_indev_set_type(in, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(in, touch);
    dashboard_app.start();
    agent_ui_start();
    lv_screen_load(dashboard_app.screen());
    mascot_face_names(names, sizeof(names));
    fprintf(stderr, "faces: %s\n", names);
    for (char *e = strtok(argv[1], ","); e; e = strtok(NULL, ",")) {
        uint32_t at = (uint32_t)strtoul(e, &e, 10);
        for (; now < at; now += 5) {
            lv_timer_handler();
            if (now % 40 == 0) { lv_refr_now(d); fwrite(frame, sizeof(frame), 1, frames); }
        }
        if (!strcmp(e + 1, "end")) return fclose(frames);
        event(e + 1);
    }
    return 0;
}
