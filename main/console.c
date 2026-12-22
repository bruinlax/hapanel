#include "esp_attr.h"
#include "stacks.h"
#include "console.h"
#include "agent.h"
#include "agent_keys.h"
#include "assist.h"
#include "audio.h"
#include "ha_auth.h"
#include "ha_ws.h"
#include "net.h"
#include "player.h"
#include "status.h"
#include "dash.h"
#include "tailnet.h"
#include "dash_ui.h"
#include "camera_view.h"
#include "clock.h"
#include "json_depth.h"
#include "mascot_view.h"
#include "web_auth.h"

size_t lv_mem_internal_used(void);   // lv_mem_psram.c
#include "display.h"
#include "mqtt_link.h"
#include "update.h"
#include "wake.h"
#include "openai.h"
#include "ui.h"
#include "privacy.h"
#include "settings.h"
#include "display.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "esp_app_desc.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "psa/crypto.h"

#define PORT 3232
static volatile bool listening;
static SemaphoreHandle_t one_command;   // USB and network commands never interleave (one update at a time)

bool console_listening(void) { return listening; }

void console_printf(int fd, const char *fmt, ...) {
    char small[512], *buf = small;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(small, sizeof(small), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    if (n >= (int)sizeof(small)) {   // a long line (STATUS): format it again into the heap
        buf = malloc(n + 1);
        if (!buf) return;
        va_start(ap, fmt);
        vsnprintf(buf, n + 1, fmt, ap);
        va_end(ap);
    }
    for (int off = 0; off < n;) {
        int w = write(fd, buf + off, n - off);
        if (w <= 0) { if (fd == STDOUT_FILENO) { vTaskDelay(1); continue; } break; }
        off += w;
    }
    if (buf != small) free(buf);
}

void console_send_bytes(int fd, const uint8_t *buf, size_t n) {
    for (size_t off = 0; off < n;) {
        int w = write(fd, buf + off, n - off);
        if (w <= 0) return;
        off += w;
    }
}

bool console_read_exact(int fd, uint8_t *buf, size_t n, int timeout_ms) {
    size_t got = 0;
    int64_t until = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (got < n && esp_timer_get_time() < until) {
        int r = read(fd, buf + got, n - got);
        if (r > 0) got += r;
        else if (fd == STDIN_FILENO) vTaskDelay(1);
        else if (r == 0) return false;
    }
    return got == n;
}

static const char *net_name(net_state_t s) {
    return s == NET_CONNECTED ? "connected" : s == NET_SETUP ? "setup" : s == NET_CONNECTING ? "connecting"
         : s == NET_FAILED ? "error" : "starting";
}
static const char *ha_name(ha_state_t s) {
    return s == HA_CONNECTED ? "connected" : s == HA_CONNECTING ? "connecting" : s == HA_SIGNING_IN ? "signing-in"
         : s == HA_AUTH_FAILED ? "sign-in-refused" : s == HA_UNREACHABLE ? "unreachable" : "not-signed-in";
}
static const char *voice_name(voice_state_t s) {
    return s == VOICE_RECORDING ? "recording" : s == VOICE_THINKING ? "thinking" : s == VOICE_SPEAKING ? "speaking"
         : s == VOICE_ERROR ? "error" : s == VOICE_OFF ? "off" : "idle";
}

// Why the display last started: power-on, a software restart (update, REBOOT, GOBACK), a crash, a watchdog, ...
static const char *reset_name(void) {
    switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_SW: return "restart";
    case ESP_RST_PANIC: return "crash";
    case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return "watchdog";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_EXT: return "reset-pin";
    case ESP_RST_DEEPSLEEP: return "deep-sleep";
    case ESP_RST_USB: return "usb";
    default: return "other";
    }
}

void hosted_link_counts(unsigned *bad_reads, unsigned *late_reads, unsigned *no_answer, unsigned *restarted);   // hosted_rpc.c

// STATUS: one JSON line. No secrets, no audio, no words: only lengths and timings of the last voice turn.
static void status_json(int fd) {
    status_t s; status_get(&s);
    uint8_t mac[6]; esp_efuse_mac_get_default(mac);
    char other[16], other_version[32];
    update_other_slot(other, sizeof(other), other_version, sizeof(other_version));
    char names[8][33];
    int saved_count = net_saved_names(names, 8);
    net_join_t j = net_join_status();
    static const char *const join_names[] = {"idle", "trying", "ok", "failed"};
    int dv, dcur, dcards, dpics;
    dash_ui_status(&dv, &dcur, &dcards, &dpics);
    dash_shared_t *d = dash_lock();
    int dents = d->store.count;
    char dproblem[96], dboard[48];
    snprintf(dproblem, sizeof(dproblem), "%s", d->problem);
    snprintf(dboard, sizeof(dboard), "%s", d->board);
    int dforecast = 0;
    for (int i = 0; i < d->n_weather; i++) dforecast += d->weather[i].n;
    dash_unlock();
    char clock_now[12] = "";
    clock_text(clock_now, sizeof(clock_now));
    bool clock_on = false;
    if (display_lock(200)) { clock_on = clock_showing(); display_unlock(); }
    // Every string is escaped: some come from outside (Home Assistant's error messages, network names).
    static EXT_RAM_BSS_ATTR char e[15][200];   // one STATUS at a time (one_command)
    json_escape(e[0], sizeof(e[0]), other_version);
    json_escape(e[1], sizeof(e[1]), net_wifi_state());
    json_escape(e[2], sizeof(e[2]), j.message);
    json_escape(e[3], sizeof(e[3]), s.ha_error);
    json_escape(e[4], sizeof(e[4]), audio_ok() ? "" : audio_error());
    json_escape(e[5], sizeof(e[5]), s.voice_error);
    json_escape(e[6], sizeof(e[6]), s.voice_error_code);
    json_escape(e[7], sizeof(e[7]), dproblem);
    json_escape(e[8], sizeof(e[8]), mqtt_link_status());
    json_escape(e[9], sizeof(e[9]), clock_now);
    json_escape(e[10], sizeof(e[10]), wake_model());
    json_escape(e[11], sizeof(e[11]), s.ip);
    json_escape(e[12], sizeof(e[12]), dboard);
    char tip[16], who[80];
    tailnet_ip(tip, sizeof(tip));
    int clients = agent_clients(who, sizeof(who));
    json_escape(e[13], sizeof(e[13]), who);
    json_escape(e[14], sizeof(e[14]), clock_zone());
    static const char *const apps[] = {"home", "dashboard", "ha", "settings", "photos"};
    capture_t cap = privacy_state();
    mascot_speed_t mascot = mascot_view_speed();
    char live[288];
    camera_view_status(live, sizeof(live));
    unsigned bad_reads, late_reads, no_answer, link_restarts;
    hosted_link_counts(&bad_reads, &late_reads, &no_answer, &link_restarts);
    TaskHandle_t lvgl = xTaskGetHandle("taskLVGL");   // the least stack it has had left
    console_printf(fd,
        "{\"type\":\"hapanel\",\"version\":\"%s\",\"mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"partition\":\"%s\","
        "\"ota_state\":\"%s\",\"previous\":{\"partition\":\"%s\",\"version\":\"%s\"},\"update\":\"signed-v1\","
        "\"uptime_s\":%lld,\"reset\":\"%s\",\"crashes\":%u,\"rtc_boots\":%u,\"ha_handlers\":%u,\"heap_internal\":%u,\"heap_internal_min\":%u,\"heap_internal_largest\":%u,\"heap_usable\":%u,\"heap_usable_min\":%u,\"heap_usable_largest\":%u,\"lvgl_internal\":%u,\"heap_psram\":%u,"
        "\"wifi\":{\"state\":\"%s\",\"detail\":\"%s\",\"ip\":\"%s\",\"rssi\":%d,\"ethernet\":%s,\"setup_hotspot\":%s,"
        "\"saved\":%d,\"join\":\"%s\",\"join_message\":\"%s\",\"link_bad_reads\":%u,\"link_late_reads\":%u,\"link_no_answer\":%u,\"link_restarts\":%u},"
        "\"ha\":{\"state\":\"%s\",\"error\":\"%s\",\"websocket\":%s},\"tailnet\":{\"state\":\"%s\",\"ip\":\"%s\"},"
        "\"voice\":{\"state\":\"%s\",\"wake_word\":%s,\"model\":\"%s\",\"microphone\":%s,\"audio_error\":\"%s\","
        "\"assistant\":\"%s\",\"openai_key\":%s,\"volume\":%d,\"playing\":%s,\"turns\":%u,\"turns_failed\":%u,"
        "\"last\":{\"heard_chars\":%u,\"answer_chars\":%u,\"run_start_ms\":%d,\"stt_end_ms\":%d,\"intent_end_ms\":%d,"
        "\"tts_request_ms\":%d,\"audio_start_ms\":%d,\"done_ms\":%d,\"error\":\"%s\",\"error_code\":\"%s\"}},"
        "\"dash\":{\"views\":%d,\"view\":%d,\"cards\":%d,\"pictures\":%d,\"entities\":%d,\"problem\":\"%s\",\"dashboard\":\"%s\",\"forecast\":%d},"
        "\"mqtt\":\"%s\",\"clock\":{\"time\":\"%s\",\"zone\":\"%s\",\"showing\":%s,\"backlight\":%d},"
        "\"app\":\"%s\",\"agents\":{\"connected\":%d,\"names\":\"%s\",\"sound\":\"%s\"},\"privacy\":{\"microphone\":\"%s\",\"muted\":%s,\"camera\":\"%s\"},"
        "\"mascot\":{\"fps\":%.1f,\"ms\":%.1f,\"most_ms\":%.1f},\"live\":%s,\"lvgl_stack\":%u}\n",
        esp_app_get_description()->version, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], update_running_slot(),
        update_ota_state(), other, e[0], (long long)(esp_timer_get_time() / 1000000), reset_name(),
        update_crash_count(), update_rtc_boots(), ha_ws_handlers_in_use(),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
        // What drivers, Wi-Fi and the hash hardware can use: the figures above count 39 KB that DMA cannot reach.
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
        (unsigned)lv_mem_internal_used(),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
        net_name(s.net), e[1], e[11], s.rssi, s.eth_up ? "true" : "false", s.setup_ap[0] ? "true" : "false",
        saved_count, join_names[j.state], e[2], bad_reads, late_reads, no_answer, link_restarts,
        ha_name(s.ha), e[3], ha_ws_ready() ? "true" : "false", tailnet_state(), tip,
        voice_name(s.voice), s.wake_enabled ? "true" : "false", e[10], s.mic_ok ? "true" : "false",
        e[4], s.openai || (!ha_ws_ready() && openai_has_key()) ? "openai" : "home-assistant", openai_has_key() ? "true" : "false", s.volume, s.playing ? "true" : "false", s.turns, s.turns_failed,
        (unsigned)strlen(s.heard), (unsigned)strlen(s.answer), s.t_run_start, s.t_stt_end, s.t_intent_end, s.t_tts_end,
        s.t_audio_start, s.t_done, e[5], e[6],
        dv, dcur, dcards, dpics, dents, e[7], e[12], dforecast, e[8], e[9], e[14], clock_on ? "true" : "false", screen_level(),
        apps[ui_app()], clients, e[13], sound_names[agent_sound()], privacy_name(cap), privacy_muted() ? "true" : "false", privacy_camera_on() ? "on" : "off",
        mascot.fps, mascot.ms, mascot.most_ms, live, lvgl ? (unsigned)uxTaskGetStackHighWaterMark(lvgl) : 0);
}

static bool unhex(const char *in, char *out, size_t cap) {
    size_t n = strlen(in);
    if (n % 2 || n / 2 >= cap) return false;
    for (size_t i = 0; i < n; i += 2) {
        unsigned v;
        if (sscanf(in + i, "%2x", &v) != 1 || !v) return false;
        out[i / 2] = (char)v;
    }
    out[n / 2] = 0;
    return true;
}

static void command(const char *line, int in_fd, int out_fd, bool usb, const uint8_t *seal_key) {
    if (agent_command(line, out_fd, seal_key)) return;
    if (update_command(line, in_fd, out_fd)) return;
    if (!strcmp(line, "STATUS")) { status_json(out_fd); return; }
    if (!strncmp(line, "LIVE", 4)) {   // a camera's live view: camera_view.h
        char o[480];
        camera_view_command(line + 4, usb, o, sizeof(o));
        console_printf(out_fd, "%s\n", o);
        return;
    }
    if (usb && !strncmp(line, "IDLE SAVER ", 11)) { clock_test_saver(atoi(line + 11)); console_printf(out_fd, "OK\n"); return; }   // tests: seconds
    if (usb && !strncmp(line, "IDLE OFF ", 9)) { clock_test_off(atoi(line + 9)); console_printf(out_fd, "OK\n"); return; }
    if (usb && !strncmp(line, "SWIPE ", 6)) {   // tests: SWIPE <x> <y> <to x> <to y>
        int x, y, tx, ty;
        bool ok = sscanf(line + 6, "%d %d %d %d", &x, &y, &tx, &ty) == 4;
        if (ok) ui_swipe(x, y, tx, ty);
        console_printf(out_fd, ok ? "OK\n" : "ERR invalid\n");
        return;
    }
    if (usb && !strncmp(line, "IDLE ", 5)) { clock_set_after(atoi(line + 5)); console_printf(out_fd, "OK\n"); return; }   // tests: seconds
    if (!strcmp(line, "CLOCK")) {
        if (display_lock(1000)) { clock_show(); display_unlock(); }
        console_printf(out_fd, "OK\n");
        return;
    }
    if (!strcmp(line, "SCREEN ON") || !strcmp(line, "SCREEN OFF")) {   // as Home Assistant's "screen" switch does
        screen_set_on(!strcmp(line + 7, "ON"));
        console_printf(out_fd, "OK\n");
        return;
    }
    if (!strncmp(line, "OPEN ", 5)) {
        bool ok = display_lock(1000) && (ui_open_named(line + 5) || (display_unlock(), false));
        if (ok) display_unlock();
        console_printf(out_fd, ok ? "OK\n" : "ERR unknown-app\n");
        return;
    }
    if (!strcmp(line, "MUTE ON") || !strcmp(line, "MUTE OFF")) { privacy_set_muted(line[6] == 'N'); console_printf(out_fd, "OK\n"); return; }
    if (!strncmp(line, "SOUND ", 6)) {   // the notification sound: none, chime, bell, soft
        for (int i = 0; i < SOUND_COUNT; i++)
            if (!strcasecmp(line + 6, sound_names[i])) { agent_set_sound((sound_t)i); console_printf(out_fd, "OK\n"); return; }
        console_printf(out_fd, "ERR unknown-sound\n"); return;
    }
    if (!strncmp(line, "ZONE ", 5)) { console_printf(out_fd, clock_set_zone(line + 5) ? "OK\n" : "ERR unknown-zone\n"); return; }
    if (!strncmp(line, "VIEW ", 5)) { dash_ui_show_view(atoi(line + 5)); console_printf(out_fd, "OK\n"); return; }
    if (!strcmp(line, "HELP")) {
        console_printf(out_fd, "OK commands: STATUS, VOLUME <0-100>, WAKE ON|OFF, ASK, SAY <text>, PLAY <wav or mp3 url>, STOP, TONES, "
                               "GOBACK, REBOOT, SIGNOUT, TAP <x> <y>, UI, OPEN home|dashboard|ha|photos [list]|settings [panel|dashboard|ha|photos|about], ZONE <name>, MUTE ON|OFF, SOUND none|chime|bell|soft, VIEW <n>, LIVE, CLOCK, WEBCODE, ASSISTANT HA|OPENAI, AICONFIG <name> [value], AIKEY REMOVE, TAILNET OFF|FORGET, BEGIN/DATA/SIGN/COMMIT/ABORT, AGENT (docs/AGENT.md)%s\n",
                       usb ? ", WIFI <hex ssid> <hex password>, TYPE <hex text>, AIKEY <hex key>, TAILNET <hex control|-> <hex key>, KEY, CRASHTEST" : "");
        return;
    }
    if (!strncmp(line, "VOLUME ", 7)) { audio_set_volume(atoi(line + 7)); console_printf(out_fd, "OK volume %d\n", audio_volume()); return; }
    if (!strcmp(line, "WAKE ON") || !strcmp(line, "WAKE OFF")) { wake_set_enabled(!strcmp(line + 5, "ON")); console_printf(out_fd, "OK\n"); return; }
    if (!strcmp(line, "ASK")) { console_printf(out_fd, assist_wake("console") ? "OK listening\n" : "ERR busy\n"); return; }
    if (!strncmp(line, "SAY ", 4)) { console_printf(out_fd, assist_say(line + 4) ? "OK\n" : "ERR busy\n"); return; }
    if (!strncmp(line, "PLAY ", 5)) { console_printf(out_fd, player_queue_url(line + 5) ? "OK\n" : "ERR busy\n"); return; }
    if (!strcmp(line, "TONES")) { console_printf(out_fd, player_queue_tones() ? "OK\n" : "ERR busy\n"); return; }
    if (!strcmp(line, "STOP")) { player_stop(); console_printf(out_fd, "OK\n"); return; }
    if (!strcmp(line, "ASSISTANT HA") || !strcmp(line, "ASSISTANT OPENAI")) {
        bool on = line[10] == 'O';
        console_printf(out_fd, openai_set_active(on) ? "OK\n" : "ERR no-openai-key\n");
        return;
    }
    if (!strncmp(line, "AICONFIG ", 9)) {   // AICONFIG <base|chat|stt|voice|speech> [value]: not secret settings
        char name[16] = "", value[96] = "";
        sscanf(line + 9, "%15s %95s", name, value);
        // Where the key is sent: only from USB or the setup page, never over the network console.
        if (!usb && value[0] && !strcmp(name, "base")) { console_printf(out_fd, "ERR base-only-from-usb\n"); return; }
        if (!openai_config(name, value)) { console_printf(out_fd, "ERR invalid\n"); return; }
        console_printf(out_fd, "OK %s %s\n", name, openai_config_get(name));
        return;
    }
    if (!strcmp(line, "AIKEY REMOVE")) { openai_remove_key(); console_printf(out_fd, "OK\n"); return; }
    if (usb && !strncmp(line, "AIKEY ", 6)) {   // tests: AIKEY <hex key>; checked against the service, never echoed
        char key[200]; const char *why = "invalid";
        bool ok = unhex(line + 6, key, sizeof(key)) && openai_set_key(key, &why);
        memset(key, 0, sizeof(key));
        console_printf(out_fd, ok ? "OK key saved\n" : "ERR %s\n", why);
        return;
    }
    if (!strcmp(line, "TAILNET OFF")) { tailnet_off(); console_printf(out_fd, "OK\n"); return; }
    if (!strcmp(line, "TAILNET FORGET")) { tailnet_forget(); console_printf(out_fd, "OK\n"); return; }
    if (usb && !strncmp(line, "TAILNET ", 8)) {   // tests: TAILNET <hex control or -> <hex auth key>; never echoed
        char hc[200] = "", hk[400] = "", ctl[96] = "", key[160] = "";
        const char *why = "invalid";
        bool ok = sscanf(line + 8, "%199s %399s", hc, hk) == 2 && (!strcmp(hc, "-") || unhex(hc, ctl, sizeof(ctl))) &&
                  unhex(hk, key, sizeof(key)) && tailnet_join(ctl, key, &why);
        if (ok) { ha_ws_reconnect(); mqtt_link_reconnect(); }   // as on the phone page (web.c)
        memset(key, 0, sizeof(key)); memset(hk, 0, sizeof(hk));
        console_printf(out_fd, ok ? "OK joining\n" : "ERR %s\n", why);
        return;
    }
    if (!strncmp(line, "TAP ", 4)) {
        int x, y;
        if (sscanf(line + 4, "%d %d", &x, &y) != 2 || x < 0 || y < 0 || x >= 1024 || y >= 600) {
            console_printf(out_fd, "ERR invalid-tap\n"); return;
        }
        ui_tap(x, y, usb);
        console_printf(out_fd, "OK\n");
        return;
    }
    if (!strcmp(line, "UI")) {
        if (!display_lock(1000)) { console_printf(out_fd, "ERR busy\n"); return; }
        const char *p = settings_page();
        display_unlock();
        console_printf(out_fd, "OK page %s\n", p);
        return;
    }
    if (usb && !strncmp(line, "TYPE ", 5)) {   // tests: text into the password field (never echoed or logged)
        char text[80];
        if (!unhex(line + 5, text, sizeof(text)) || !display_lock(1000)) { console_printf(out_fd, "ERR invalid\n"); return; }
        bool ok = settings_type(text);
        display_unlock();
        memset(text, 0, sizeof(text));
        console_printf(out_fd, ok ? "OK\n" : "ERR no-password-field\n");
        return;
    }
    if (!strcmp(line, "WEBCODE")) {   // a new setup-page code, like a touch on Show code: someone at the panel only
        if (!usb) { console_printf(out_fd, "ERR usb-only\n"); return; }
        char code[7];
        web_auth_new_code((uint32_t)(esp_timer_get_time() / 1000000), code);
        console_printf(out_fd, "OK code %s\n", code);
        return;
    }
    if (usb && !strcmp(line, "CRASHTEST")) {   // tests the crash-loop guard: a deliberate crash, USB only
        console_printf(out_fd, "OK crashing\n");
        vTaskDelay(pdMS_TO_TICKS(200));
        abort();
    }
    if (!strcmp(line, "SIGNOUT")) { ha_auth_sign_out(); ha_ws_reconnect(); console_printf(out_fd, "OK\n"); return; }
    if (!strcmp(line, "GOBACK")) {
        char why[48];
        if (!update_go_back(why, sizeof(why))) { console_printf(out_fd, "ERR %s\n", why); return; }
        console_printf(out_fd, "OK going back; restarting\n");
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_restart();
    }
    if (!strcmp(line, "REBOOT")) { console_printf(out_fd, "OK restarting\n"); vTaskDelay(pdMS_TO_TICKS(300)); esp_restart(); }
    if (usb && !strcmp(line, "KEY")) { console_printf(out_fd, "KEY %s\n", net_console_key()); return; }
    if (usb && !strncmp(line, "WIFI ", 5)) {
        char hs[80] = "", hp[160] = "", ssid[33], pass[65] = "";
        int got = sscanf(line + 5, "%79s %159s", hs, hp);
        bool ok = got >= 1 && unhex(hs, ssid, sizeof(ssid)) && (got < 2 || unhex(hp, pass, sizeof(pass)));
        esp_err_t err = ok ? net_set_wifi(ssid, pass) : ESP_ERR_INVALID_ARG;
        memset(hp, 0, sizeof(hp)); memset(pass, 0, sizeof(pass));
        console_printf(out_fd, err == ESP_OK ? "OK joining\n" : "ERR invalid-wifi\n");
        return;
    }
    console_printf(out_fd, "ERR unknown-command\n");
}

static void run_line(const char *line, int in_fd, int out_fd, bool usb, const uint8_t *seal_key) {
    xSemaphoreTake(one_command, portMAX_DELAY);
    command(line, in_fd, out_fd, usb, seal_key);
    xSemaphoreGive(one_command);
}

// The network console: a challenge, then every command signed.
//   device: NONCE <64 hex> 2          client: AUTH <HMAC-SHA256(console key, nonce) as hex>
//   device: AUTHENTICATED
//   client: <counter> <HMAC-SHA256(session key, "<counter> <command>") as hex> <command>     (counter 1, 2, 3, ...)
// The session key is HMAC-SHA256(console key, "session" + nonce). A command with a wrong MAC or counter ends the
// session. Replies are not signed. Update bytes after DATA are not either: the image's signature covers them.
#define AUTH_US 5000000LL    // to answer the challenge, in all
#define IDLE_US 20000000LL   // for each command line, in all
static bool hmac_once(const uint8_t *key, size_t key_len, const uint8_t *msg, size_t len, uint8_t out[32]) {
    psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
    psa_key_id_t k = 0;
    psa_set_key_type(&a, PSA_KEY_TYPE_HMAC);
    psa_set_key_usage_flags(&a, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_set_key_algorithm(&a, PSA_ALG_HMAC(PSA_ALG_SHA_256));
    bool ok = psa_crypto_init() == PSA_SUCCESS && psa_import_key(&a, key, key_len, &k) == PSA_SUCCESS;
    size_t n = 0;
    ok = ok && psa_mac_compute(k, PSA_ALG_HMAC(PSA_ALG_SHA_256), msg, len, out, 32, &n) == PSA_SUCCESS && n == 32;
    if (k) psa_destroy_key(k);
    psa_reset_key_attributes(&a);
    return ok;
}

// The hash hardware needs a few small blocks of internal RAM. When there are none, a right key would look wrong: so some
// is kept aside, and given up for that moment.
static void *spare;
static bool hmac(const uint8_t *key, size_t key_len, const uint8_t *msg, size_t len, uint8_t out[32]) {
    bool ok = hmac_once(key, key_len, msg, len, out);
    for (int i = 0; !ok && i < 3; i++) {
        heap_caps_free(spare);
        spare = NULL;
        ok = hmac_once(key, key_len, msg, len, out);
        if (!ok) vTaskDelay(pdMS_TO_TICKS(50));
    }
    // The allocator rounds a size up when it searches, so the hole just made may not fit the same size again.
    for (size_t n = 1536; !spare && n >= 1024; n -= 64) spare = heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    return ok;
}

static bool same_hex(const uint8_t mac[32], const char *hex) {
    char want[65];
    for (int i = 0; i < 32; i++) sprintf(want + 2 * i, "%02x", mac[i]);
    unsigned diff = 0;
    for (int i = 0; i < 64; i++) diff |= (unsigned)(want[i] ^ hex[i]);
    return diff == 0;
}

// A line, by the deadline (esp_timer µs) for this phase: a client that sends a byte now and then cannot hold the
// console longer than that, whatever SO_RCVTIMEO (which counts per recv) would allow.
static bool recv_line(int fd, char *line, size_t size, int64_t deadline) {
    size_t n = 0; uint8_t c;
    for (;;) {
        int64_t left = deadline - esp_timer_get_time();
        if (left <= 0) return false;
        struct timeval t = {.tv_sec = left / 1000000, .tv_usec = left % 1000000};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
        if (recv(fd, &c, 1, 0) != 1) return false;
        if (c == '\n') { line[n] = 0; return true; }
        if (c == '\r') continue;
        if (n == size - 1) return false;
        line[n++] = (char)c;
    }
    return false;
}

typedef enum { ROLE_NONE, ROLE_BUSY, ROLE_AGENT, ROLE_FULL } role_t;   // busy: the key could not be checked

// Which key signed the challenge: the console key, or one of the assistants' (AGENT commands and STATUS only).
static char session_agent[9];   // that assistant key's id (one session at a time)
const char *console_agent_key_id(void) { return session_agent; }

static role_t authenticate(int fd, uint8_t session_key[32]) {
    uint8_t nonce[32], mac[32];
    char hello[80], answer[80];
    esp_fill_random(nonce, sizeof(nonce));
    strcpy(hello, "NONCE ");
    for (int i = 0; i < 32; i++) sprintf(hello + 6 + 2 * i, "%02x", nonce[i]);
    strcat(hello, " 2\n");
    if (send(fd, hello, strlen(hello), 0) != (int)strlen(hello)) return ROLE_NONE;
    if (!recv_line(fd, answer, sizeof(answer), esp_timer_get_time() + AUTH_US) || strlen(answer) != 69 || strncmp(answer, "AUTH ", 5)) return ROLE_NONE;
    role_t role = ROLE_NONE;
    char key[80] = "";   // a copy: keys can be removed from the setup page meanwhile
    static agent_key_t keys[AGENT_KEYS_MAX];
    int n = agent_keys_list(keys);
    session_agent[0] = 0;
    for (int i = -1; i < n && !role; i++) {
        snprintf(key, sizeof(key), "%s", i < 0 ? net_console_key() : keys[i].key);
        if (strlen(key) < 16) continue;
        if (!hmac((const uint8_t *)key, strlen(key), nonce, 32, mac)) { role = ROLE_BUSY; break; }
        if (same_hex(mac, answer + 5)) {
            role = i < 0 ? ROLE_FULL : ROLE_AGENT;
            if (i >= 0) memcpy(session_agent, keys[i].id, sizeof(session_agent));
        }
    }
    memset(keys, 0, sizeof(keys));
    if (role < ROLE_AGENT) { memset(key, 0, sizeof(key)); return role; }
    uint8_t msg[39];
    memcpy(msg, "session", 7); memcpy(msg + 7, nonce, 32);
    if (!hmac((const uint8_t *)key, strlen(key), msg, sizeof(msg), session_key)) role = ROLE_BUSY;
    memset(key, 0, sizeof(key));
    return role;
}

static void session(int fd, const uint8_t key[32], role_t role) {
    char line[400];
    unsigned long want = 1;
    uint8_t seal_key[32];   // for what agents send and fetch (agent.h)
    if (!hmac(key, 32, (const uint8_t *)"agent-seal", 10, seal_key)) return;
    while (recv_line(fd, line, sizeof(line), esp_timer_get_time() + IDLE_US)) {
        struct timeval t = {.tv_sec = IDLE_US / 1000000};   // for the update bytes a DATA command reads
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof(t));
        char *sp1 = strchr(line, ' ');
        char *sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
        char *end = NULL;
        unsigned long ctr = strtoul(line, &end, 10);
        uint8_t mac[32];
        if (!sp2 || end != sp1 || ctr != want || sp2 - sp1 - 1 != 64) {
            send(fd, "ERR unsigned-command\n", 21, 0);
            break;
        }
        // The MAC covers "<counter> <command>": rebuild that without the MAC in the middle.
        static char signed_text[400];
        int n = snprintf(signed_text, sizeof(signed_text), "%lu %s", ctr, sp2 + 1);
        if (n > 0 && n < (int)sizeof(signed_text) && !hmac(key, 32, (const uint8_t *)signed_text, n, mac)) {
            send(fd, "ERR busy\n", 9, 0);
            break;
        }
        if (n <= 0 || n >= (int)sizeof(signed_text) ||
            !same_hex(mac, sp1 + 1)) {
            send(fd, "ERR unsigned-command\n", 21, 0);
            break;
        }
        want++;
        const char *cmd = sp2 + 1;
        agent_key_t still;   // a key removed meanwhile ends its session
        if (role == ROLE_AGENT && !agent_key_get(session_agent, &still)) { console_printf(fd, "ERR key-removed\n"); break; }
        memset(&still, 0, sizeof(still));
        if (role != ROLE_FULL && strncmp(cmd, "AGENT ", 6) && strcmp(cmd, "STATUS")) {
            console_printf(fd, "ERR agent-key-only\n");
            continue;
        }
        run_line(cmd, fd, fd, false, seal_key);
    }
    memset(seal_key, 0, sizeof(seal_key));
    if (update_in_progress()) { xSemaphoreTake(one_command, portMAX_DELAY); update_abort(); xSemaphoreGive(one_command); }
}

static void server_task(void *arg) {
    int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr.s_addr = INADDR_ANY};
    if (s < 0 || bind(s, (struct sockaddr *)&addr, sizeof(addr)) || listen(s, 2)) {
        printf("CONSOLE network console failed to start\n");
        vTaskSuspend(NULL);
    }
    listening = true;
    printf("CONSOLE network console on port %d\n", PORT);
    for (;;) {
        int fd = accept(s, NULL, NULL);
        if (fd < 0) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        // 5 s in all to answer the challenge, then 20 s for each next command line: one stalled client holds the
        // console briefly (deadlines, not per-byte timeouts).
        struct timeval t = {.tv_sec = AUTH_US / 1000000};
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof(t));
        uint8_t key[32];
        role_t role = authenticate(fd, key);
        if (role >= ROLE_AGENT) {
            t.tv_sec = IDLE_US / 1000000;
            setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &t, sizeof(t));
            send(fd, "AUTHENTICATED\n", 14, 0);
            session(fd, key, role);
        } else if (role == ROLE_BUSY) {
            send(fd, "ERR busy\n", 9, 0);
        } else { send(fd, "ERR authentication\n", 19, 0); vTaskDelay(pdMS_TO_TICKS(500)); }
        memset(key, 0, sizeof(key));
        close(fd);
    }
}

void console_start(void) {
    one_command = xSemaphoreCreateMutex();
    task_in_lp(server_task, "console", 8192, 5, NULL, tskNO_AFFINITY);
}

void console_usb_loop(void) {
    usb_serial_jtag_vfs_set_rx_line_endings(ESP_LINE_ENDINGS_LF);   // raw update bytes must arrive unchanged
    static char line[1100]; size_t len = 0;   // AGENT PUT64 lines are about 820 characters
    for (;;) {
        uint8_t c;
        if (read(STDIN_FILENO, &c, 1) != 1) { vTaskDelay(1); continue; }
        if (c == '\n') { line[len] = 0; run_line(line, STDIN_FILENO, STDOUT_FILENO, true, NULL); len = 0; }
        else if (c != '\r' && len < sizeof(line) - 1) line[len++] = (char)c;
    }
}
