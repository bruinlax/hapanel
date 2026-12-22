#include "stacks.h"
#include "assist.h"
#include "ha_ws.h"
#include "ha_auth.h"
#include "ha_msg.h"
#include "http_util.h"
#include "oauth.h"
#include "player.h"
#include "status.h"
#include "wake.h"
#include "audio.h"
#include "openai.h"
#include "privacy.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define RECORD_MAX_MS 12000        // a command longer than this is cut
#define RECORD_MIN_MS 1000         // keep sending at least this long, whatever the server's speech detector says
#define RUN_START_TIMEOUT_MS 5000
#define ANSWER_TIMEOUT_MS 30000
#define CONVERSATION_KEEP_US (5 * 60 * 1000000LL)   // a follow-up within 5 minutes continues the conversation
#define FRAME_SAMPLES 512          // 32 ms of audio per websocket frame

enum { REQ_TURN, REQ_SAY };
typedef struct { int kind; char text[200]; } request_t;

static QueueHandle_t requests, events;
static atomic_bool busy;
static char conversation[72];
static int64_t conversation_at;

static void voice(voice_state_t v) { status_edit()->voice = v; status_done(); }

bool assist_claim(void) { return !atomic_exchange(&busy, true); }
void assist_release(void) { busy = false; }

// Who answers: Home Assistant when it is up; without it the saved API key, or always the key when the owner chose that.
static bool use_openai(void) { return openai_active() || (!ha_ws_ready() && openai_has_key()); }
static bool can_answer(void) { return !privacy_muted() && (use_openai() || ha_ws_ready()); }

bool assist_wake(const char *why) {
    if (!assist_claim()) return false;
    request_t r = {.kind = REQ_TURN};
    // Listening shows at once, but only when someone can answer: otherwise the turn says why, without recording.
    voice(can_answer() ? VOICE_RECORDING : VOICE_THINKING);
    if (xQueueSend(requests, &r, 0) != pdTRUE) { busy = false; voice(VOICE_IDLE); return false; }
    printf("VOICE turn started (%s)\n", why);
    return true;
}

bool assist_say(const char *text) {
    if (!assist_claim()) return false;
    request_t r = {.kind = REQ_SAY};
    snprintf(r.text, sizeof(r.text), "%s", text);
    if (xQueueSend(requests, &r, 0) != pdTRUE) { busy = false; return false; }
    return true;
}

// Websocket task: turn each reply or event for the run into an assist_event_t for the turn task.
static void on_run(const ha_msg_t *m, void *ctx) {
    assist_event_t e;
    if (m->type == HA_MSG_RESULT) {
        if (m->success) return;
        memset(&e, 0, sizeof(e));
        e.kind = AE_ERROR;
        snprintf(e.code, sizeof(e.code), "%s", m->error_code);
        snprintf(e.message, sizeof(e.message), "%s", m->error_message);
    } else if (!ha_assist_event(m->event, &e)) return;
    xQueueSend(events, &e, pdMS_TO_TICKS(100));
}

static int ms_since(int64_t t0) { return (int)((esp_timer_get_time() - t0) / 1000); }

static void fail_code(const char *why, const char *code) {
    status_t *s = status_edit();
    s->voice = VOICE_ERROR;
    snprintf(s->voice_error, sizeof(s->voice_error), "%s", why);
    snprintf(s->voice_error_code, sizeof(s->voice_error_code), "%s", code ? code : "");
    s->turns_failed++;
    status_done();
    printf("VOICE turn failed: %s%s%s\n", why, code && code[0] ? " | " : "", code ? code : "");
}
static void fail(const char *why) { fail_code(why, NULL); }

// Ask Home Assistant for the answer as 16 kHz WAV and play it. Blocks until it has played.
bool assist_speak_blocking(const char *text, char *why, int why_size) {
    ha_msg_t m;
    ha_pipeline_t p;
    char base[128];
    if (!ha_auth_base(base, sizeof(base))) { snprintf(why, why_size, "Not signed in"); return false; }
    if (!ha_ws_request("assist_pipeline/pipeline/get", &m, 5000)) { snprintf(why, why_size, "No voice assistant"); return false; }
    bool ok = ha_pipeline_parse(m.result, &p);
    ha_msg_free(&m);
    if (!ok || !p.tts_engine[0]) { snprintf(why, why_size, "No text-to-speech in Home Assistant"); return false; }
    char *body = ha_tts_get_url_body(&p, text);
    char *token = malloc(1024), *resp = malloc(1024), url[320], full[384];
    ok = body && token && resp && ha_auth_token(token, 1024);
    if (ok) {
        snprintf(url, sizeof(url), "%s/api/tts_get_url", base);
        int http = http_post(url, "application/json", body, token, resp, 1024);
        ok = http == 200 && ha_tts_get_url_parse(resp, url, sizeof(url)) && url_join(base, url, full, sizeof(full));
        if (!ok) snprintf(why, why_size, "Text-to-speech failed (%d)", http);
    } else snprintf(why, why_size, "Not signed in");
    if (ok) {
        status_t *s = status_edit(); s->voice = VOICE_SPEAKING; status_done();
        // tts_proxy links need no token; send it only to Home Assistant itself.
        ok = player_play_url(full, url_same_origin(base, full) ? token : NULL, why, why_size);
    }
    if (token) { memset(token, 0, 1024); free(token); }
    free(resp);
    free(body);
    return ok;
}

static bool next_event(assist_event_t *e, int timeout_ms) {
    return xQueueReceive(events, e, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

static void turn(void) {
    int64_t t0 = esp_timer_get_time();
    {
        status_t *s = status_edit();
        s->heard[0] = s->answer[0] = s->voice_error[0] = s->voice_error_code[0] = 0;
        s->t_run_start = s->t_stt_end = s->t_intent_end = s->t_tts_end = s->t_audio_start = s->t_done = -1;
        s->turns++;
        status_done();
    }
    if (privacy_muted()) { fail("The microphone is muted (Settings > Panel)."); return; }
    if (!audio_ok()) { fail("Microphone unavailable"); return; }
    if (use_openai()) { openai_turn(t0); return; }
    if (!ha_ws_ready()) {
        status_t s;
        status_get(&s);
        fail(s.ha == HA_NOT_SET ? "Nothing is set up to answer. Sign in to Home Assistant, or add an OpenAI key."
                                : "Home Assistant cannot be reached, and there is no OpenAI key to answer instead.");
        return;
    }
    mic_record_begin();
    xQueueReset(events);
    int id = ha_ws_next_id();
    const char *conv = esp_timer_get_time() - conversation_at < CONVERSATION_KEEP_US ? conversation : NULL;
    char *json = ha_msg_assist_run(id, "stt", "intent", AUDIO_RATE, NULL, NULL, conv);
    bool sent = json && ha_ws_call(id, json, on_run, NULL);
    free(json);
    if (!sent) { mic_record_end(); fail("Not connected to Home Assistant"); return; }

    assist_event_t *e = heap_caps_malloc(sizeof(*e), MALLOC_CAP_SPIRAM);
    uint8_t *frame = heap_caps_malloc(1 + FRAME_SAMPLES * 2, MALLOC_CAP_SPIRAM);
    if (!e || !frame) {
        heap_caps_free(e); heap_caps_free(frame);
        ha_ws_forget(id);
        mic_record_end();
        fail("Out of memory");
        return;
    }
    char err[80] = "", code[48] = "";
    int handler = -1;
    while (handler < 0 && next_event(e, RUN_START_TIMEOUT_MS)) {
        if (e->kind == AE_RUN_START) handler = e->stt_handler;
        else if (e->kind == AE_ERROR) { snprintf(code, sizeof(code), "%s", e->code); snprintf(err, sizeof(err), "%s", ha_voice_error_words(e->code, e->message)); break; }
    }
    if (handler < 0 && !err[0]) snprintf(err, sizeof(err), "Home Assistant did not start listening");
    if (handler >= 0) { status_edit()->t_run_start = ms_since(t0); status_done(); }

    // Stream the command until Home Assistant hears its end (stt-vad-end), or RECORD_MAX_MS.
    bool speech_ended = false;
    int64_t rec0 = esp_timer_get_time();
    while (handler >= 0 && !err[0] && ms_since(rec0) < RECORD_MAX_MS) {
        size_t n = mic_record_read((int16_t *)(frame + 1), FRAME_SAMPLES, 100);
        if (n) {
            frame[0] = (uint8_t)handler;
            if (!ha_ws_send_binary(frame, 1 + n * 2)) { snprintf(err, sizeof(err), "Connection lost"); break; }
        }
        while (next_event(e, 0)) {
            if (e->kind == AE_STT_VAD_END || e->kind == AE_STT_END) speech_ended = true;
            if (e->kind == AE_STT_END) { status_t *s = status_edit(); snprintf(s->heard, sizeof(s->heard), "%s", e->text); s->t_stt_end = ms_since(t0); status_done(); }
            if (e->kind == AE_ERROR) { snprintf(code, sizeof(code), "%s", e->code); snprintf(err, sizeof(err), "%s", ha_voice_error_words(e->code, e->message)); }
        }
        if (speech_ended && ms_since(rec0) >= RECORD_MIN_MS) break;
    }
    mic_record_end();
    if (handler >= 0 && !err[0]) {
        frame[0] = (uint8_t)handler;
        ha_ws_send_binary(frame, 1);   // a frame with only the handler id ends the audio
    }
    int recorded_ms = ms_since(rec0);
    if (!err[0]) voice(VOICE_THINKING);

    // Wait for what was heard and the answer.
    char answer[320] = "";
    bool ended = false;
    int64_t w0 = esp_timer_get_time();
    while (!err[0] && !ended && ms_since(w0) < ANSWER_TIMEOUT_MS) {
        if (!next_event(e, 500)) continue;
        switch (e->kind) {
        case AE_STT_END: { status_t *s = status_edit(); snprintf(s->heard, sizeof(s->heard), "%s", e->text); s->t_stt_end = ms_since(t0); status_done(); break; }
        case AE_INTENT_END: {
            snprintf(answer, sizeof(answer), "%s", e->text);
            if (e->conversation_id[0]) { snprintf(conversation, sizeof(conversation), "%s", e->conversation_id); conversation_at = esp_timer_get_time(); }
            status_t *s = status_edit(); snprintf(s->answer, sizeof(s->answer), "%s", answer); s->t_intent_end = ms_since(t0); status_done();
            break;
        }
        case AE_ERROR: snprintf(code, sizeof(code), "%s", e->code); snprintf(err, sizeof(err), "%s", ha_voice_error_words(e->code, e->message)); break;
        case AE_RUN_END: ended = true; break;
        default: break;
        }
    }
    if (!err[0] && !ended) snprintf(err, sizeof(err), "No answer from Home Assistant");
    ha_ws_forget(id);
    free(frame);
    free(e);
    status_t s; status_get(&s);
    printf("VOICE turn: recorded %d ms, heard %u chars, answer %u chars, run-start %d ms, stt-end %d ms, intent-end %d ms%s%s\n",
           recorded_ms, (unsigned)strlen(s.heard), (unsigned)strlen(answer), s.t_run_start, s.t_stt_end, s.t_intent_end,
           err[0] ? ", error: " : "", err);
    if (err[0]) { fail_code(err, code); return; }
    if (answer[0]) {
        char why[64] = "";
        int64_t a0 = esp_timer_get_time();
        status_edit()->t_tts_end = ms_since(t0); status_done();
        if (!assist_speak_blocking(answer, why, sizeof(why))) { fail(why); return; }
        status_t *st = status_edit(); st->t_audio_start = st->t_tts_end + player_last_first_audio_ms(); st->t_done = ms_since(t0); status_done();
        printf("VOICE answer spoken in %d ms\n", ms_since(a0));
    }
    voice(VOICE_IDLE);
}

static void task(void *arg) {
    request_t r;
    for (;;) {
        if (xQueueReceive(requests, &r, portMAX_DELAY) != pdTRUE) continue;
        if (r.kind == REQ_TURN) {
            turn();
            status_t s; status_get(&s);
            if (s.voice == VOICE_ERROR) { vTaskDelay(pdMS_TO_TICKS(4000)); voice(VOICE_IDLE); }
        } else {
            char why[64] = "";
            voice(VOICE_SPEAKING);
            bool ok = assist_speak_blocking(r.text, why, sizeof(why));
            printf("SAY %s%s\n", ok ? "spoken" : "failed: ", ok ? "" : why);
            voice(VOICE_IDLE);
        }
        busy = false;
    }
}

void assist_start(void) {
    requests = xQueueCreate(2, sizeof(request_t));
    events = xQueueCreateWithCaps(16, sizeof(assist_event_t), MALLOC_CAP_SPIRAM);
    voice(VOICE_IDLE);
    task_in_lp(task, "assist", 8192, 5, NULL, 0);
}
