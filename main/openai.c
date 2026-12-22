#include "esp_attr.h"
#include "openai.h"
#include "ai_msg.h"
#include "audio.h"
#include "ha_auth.h"
#include "http_util.h"
#include "player.h"
#include "status.h"
#include "store.h"
#include "vad.h"
#include "wake.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "mbedtls/base64.h"
#include "sdkconfig.h"

#define RECORD_MAX_S 12
#define READ_SAMPLES 512
#define REPLY_CAP (4 * 1024 * 1024)   // a chat reply with up to about a minute of speech
#define KEEP_US (5 * 60 * 1000000LL)  // the conversation is forgotten after 5 quiet minutes

static struct { const char *name, *key, *def; char value[96]; } cfg[] = {
    {.name = "base", .key = "ai_base", .def = CONFIG_HAPANEL_AI_BASE_URL},
    {.name = "chat", .key = "ai_chat", .def = CONFIG_HAPANEL_AI_CHAT_MODEL},
    {.name = "stt", .key = "ai_stt", .def = CONFIG_HAPANEL_AI_STT_MODEL},
    {.name = "voice", .key = "ai_voice", .def = CONFIG_HAPANEL_AI_VOICE},
    {.name = "speech", .key = "ai_speech", .def = CONFIG_HAPANEL_AI_SPEECH_MODEL},
};
#define NCFG (sizeof(cfg) / sizeof(cfg[0]))
static bool has_key, active;
static EXT_RAM_BSS_ATTR ai_said_t history[AI_HISTORY];
static int history_n;
static int64_t last_turn;

static void publish(void) { status_edit()->openai = active; status_done(); }

void openai_init(void) {
    for (size_t i = 0; i < NCFG; i++)
        if (!store_get_str(cfg[i].key, cfg[i].value, sizeof(cfg[i].value))) snprintf(cfg[i].value, sizeof(cfg[i].value), "%s", cfg[i].def);
    char k[200];
    has_key = store_get_str("ai_key", k, sizeof(k)) && k[0];
    memset(k, 0, sizeof(k));
    active = has_key && store_get_int("assistant", 0) == 1;
    publish();
}

bool openai_active(void) { return active; }
bool openai_has_key(void) { return has_key; }

bool openai_set_active(bool on) {
    if (on && !has_key) return false;
    active = on;
    store_set_int("assistant", on ? 1 : 0);
    history_n = 0;
    publish();
    printf("VOICE assistant: %s\n", on ? "OpenAI" : "Home Assistant");
    return true;
}

const char *openai_config_get(const char *name) {
    for (size_t i = 0; i < NCFG; i++) if (!strcmp(cfg[i].name, name)) return cfg[i].value;
    return NULL;
}

bool openai_config(const char *name, const char *value) {
    for (size_t i = 0; i < NCFG; i++) {
        if (strcmp(cfg[i].name, name)) continue;
        if (!value[0]) { store_erase(cfg[i].key); snprintf(cfg[i].value, sizeof(cfg[i].value), "%s", cfg[i].def); }
        else { if (strlen(value) >= sizeof(cfg[i].value)) return false; snprintf(cfg[i].value, sizeof(cfg[i].value), "%s", value); store_set_str(cfg[i].key, value); }
        return true;
    }
    return false;
}

static void url(char *out, size_t size, const char *path) {
    const char *b = openai_config_get("base");
    size_t n = strlen(b);
    while (n && b[n - 1] == '/') n--;
    snprintf(out, size, "%.*s%s", (int)n, b, path);
}

bool openai_set_key(const char *key, const char **why) {
    size_t n = strlen(key);
    bool chars_ok = n >= 20 && n < 200;
    for (size_t i = 0; chars_ok && i < n; i++) chars_ok = key[i] > ' ' && key[i] < 127;
    if (!chars_ok) { *why = "That does not look like an API key."; return false; }
    char u[160];
    url(u, sizeof(u), "/models");
    char *resp; size_t len;
    int http = http_request("GET", u, NULL, NULL, 0, key, 15000, &resp, &len, 4096);
    free(resp);
    if (http < 0) { *why = "The panel could not reach OpenAI. Check its internet connection."; return false; }
    if (http == 401 || http == 403) { *why = "OpenAI refused that key."; return false; }
    if (http != 200) { *why = "OpenAI did not accept the key just now. Try again later."; printf("AI key check: http %d\n", http); return false; }
    if (store_set_str("ai_key", key) != ESP_OK) { *why = "Could not save the key on the panel."; return false; }
    has_key = true;
    printf("AI key saved\n");
    return true;
}

void openai_remove_key(void) {
    store_erase("ai_key");
    has_key = false;
    if (active) openai_set_active(false);
    history_n = 0;
    printf("AI key removed\n");
}

static int ms_since(int64_t t0) { return (int)((esp_timer_get_time() - t0) / 1000); }

static void fail(const char *why) {
    status_t *s = status_edit();
    s->voice = VOICE_ERROR;
    snprintf(s->voice_error, sizeof(s->voice_error), "%s", why);
    s->turns_failed++;
    status_done();
    printf("VOICE turn failed: %s\n", why);
}

static const char *http_why(int http, const char *service_error) {
    if (http < 0) return "Could not reach OpenAI";
    if (http == 401) return "OpenAI refused the key";
    if (http == 429) return "OpenAI: too many requests or no credit";
    (void)service_error;   // the service's own words can carry anything; not shown
    return "OpenAI could not answer";
}

// Record until the end of speech, at most RECORD_MAX_MS of wall time (a stalled microphone stream ends it too, as on
// the Home Assistant path). Returns the sample count (0: nothing said).
#define RECORD_MAX_MS 12000
static size_t record(int16_t *pcm, size_t max) {
    vad_t v;
    vad_init(&v, AUDIO_RATE);
    size_t n = 0;
    int64_t until = esp_timer_get_time() + RECORD_MAX_MS * 1000LL;
    mic_record_begin();
    while (esp_timer_get_time() < until) {
        size_t got = mic_record_read(pcm + n, max - n < READ_SAMPLES ? max - n : READ_SAMPLES, 200);
        if (!got) continue;
        vad_state_t st = vad_feed(&v, pcm + n, got);
        n += got;
        if (st == VAD_DONE_SILENT) { n = 0; break; }
        if (st >= VAD_DONE_SPEECH || n >= max) break;
    }
    mic_record_end();
    return n;
}

// Ask Home Assistant's conversation agent (the tool behind "home_assistant"): HA's own exposure rules apply.
static void ha_command(const char *command, char *answer, size_t size) {
    char base[128], u[160];
    char *token = malloc(1024), *body = ai_ha_conversation_body(command), *resp = NULL;
    size_t len;
    snprintf(answer, size, "Home Assistant is not connected.");
    if (token && body && ha_auth_base(base, sizeof(base)) && ha_auth_token(token, 1024)) {
        snprintf(u, sizeof(u), "%s/api/conversation/process", base);
        int http = http_request("POST", u, "application/json", body, strlen(body), token, 20000, &resp, &len, 16384);
        if (http != 200 || !ai_ha_speech(resp, answer, size)) snprintf(answer, size, "Home Assistant did not answer (%d).", http);
    }
    if (token) { memset(token, 0, 1024); free(token); }
    free(body); free(resp);
}

static bool play_b64(char *b64, char *why, int why_size) {
    size_t in = strlen(b64), out = 0;
    unsigned char *wav = heap_caps_malloc(in / 4 * 3 + 4, MALLOC_CAP_SPIRAM);
    if (!wav) { snprintf(why, why_size, "Out of memory"); return false; }
    bool ok = mbedtls_base64_decode(wav, in / 4 * 3 + 4, &out, (const unsigned char *)b64, in) == 0;
    if (!ok) snprintf(why, why_size, "Bad audio from OpenAI");
    else ok = player_play_wav(wav, out, why, why_size);
    heap_caps_free(wav);
    return ok;
}

static bool chat(const ai_cfg_t *c, const char *key, const char *user, const ai_call_t *call, const char *result,
                 ai_reply_t *r, const char **why) {
    char u[160];
    url(u, sizeof(u), "/chat/completions");
    char *body = ai_chat_body(c, history, history_n, user, call, result), *resp = NULL;
    size_t len;
    int http = body ? http_request("POST", u, "application/json", body, strlen(body), key, 60000, &resp, &len, REPLY_CAP) : -1;
    free(body);
    bool ok = http == 200 && resp && ai_chat_parse(resp, r);
    if (!ok) {
        if (resp && http != 200) { ai_chat_parse(resp, r); ai_reply_free(r); }
        *why = http == 200 ? "OpenAI gave no answer" : http_why(http, r->error);
        printf("AI chat: http %d\n", http);
    }
    free(resp);
    return ok;
}

void openai_turn(int64_t t0) {
    char *key = malloc(200);
    int16_t *pcm = heap_caps_malloc(RECORD_MAX_S * AUDIO_RATE * 2, MALLOC_CAP_SPIRAM);
    ai_reply_t *r = calloc(1, sizeof(*r));
    char heard[400] = "", why_buf[64] = "";
    const char *why = NULL;
    ai_cfg_t c;
    snprintf(c.chat_model, sizeof(c.chat_model), "%s", openai_config_get("chat"));
    snprintf(c.stt_model, sizeof(c.stt_model), "%s", openai_config_get("stt"));
    snprintf(c.voice, sizeof(c.voice), "%s", openai_config_get("voice"));
    snprintf(c.speech_model, sizeof(c.speech_model), "%s", openai_config_get("speech"));
    if (!key || !pcm || !r) { why = "Out of memory"; goto out; }
    if (!store_get_str("ai_key", key, 200)) { why = "No OpenAI key"; goto out; }
    if (esp_timer_get_time() - last_turn > KEEP_US) history_n = 0;
    status_edit()->t_run_start = ms_since(t0); status_done();

    // 1. Listen. Nothing has left the panel until here.
    int64_t rec0 = esp_timer_get_time();
    size_t n = record(pcm, RECORD_MAX_S * AUDIO_RATE);
    int recorded_ms = ms_since(rec0);
    if (!n) { why = "Did not catch that"; goto out; }
    status_edit()->voice = VOICE_THINKING; status_done();

    // 2. What was said.
    char boundary[40], ctype[80], u[160];
    size_t len;
    uint8_t *mp = ai_multipart(c.stt_model, pcm, n, AUDIO_RATE, boundary, &len);
    if (!mp) { why = "Out of memory"; goto out; }
    snprintf(ctype, sizeof(ctype), "multipart/form-data; boundary=%s", boundary);
    url(u, sizeof(u), "/audio/transcriptions");
    char *resp = NULL, err[64];
    int http = http_request("POST", u, ctype, mp, len, key, 30000, &resp, &len, 16384);
    free(mp);
    bool heard_ok = http == 200 && resp && ai_transcript_parse(resp, heard, sizeof(heard), err, sizeof(err));
    free(resp);
    if (!heard_ok) { why = http == 200 ? "Did not catch that" : http_why(http, NULL); printf("AI transcription: http %d\n", http); goto out; }
    { status_t *s = status_edit(); snprintf(s->heard, sizeof(s->heard), "%s", heard); s->t_stt_end = ms_since(t0); status_done(); }

    // 3. The answer; a home command goes to Home Assistant first, then back to the model.
    if (!chat(&c, key, heard, NULL, NULL, r, &why)) goto out;
    if (r->call.id[0]) {
        ai_call_t call = r->call;
        char command[300] = "", result[320];
        ai_reply_free(r);
        if (!strcmp(call.name, "home_assistant") && ai_tool_command(call.args, command, sizeof(command))) ha_command(command, result, sizeof(result));
        else snprintf(result, sizeof(result), "Unknown tool.");
        printf("AI home command: %u chars, answer %u chars\n", (unsigned)strlen(command), (unsigned)strlen(result));
        if (!chat(&c, key, heard, &call, result, r, &why)) goto out;
    }
    { status_t *s = status_edit(); snprintf(s->answer, sizeof(s->answer), "%s", r->text); s->t_intent_end = ms_since(t0); s->t_tts_end = s->t_intent_end; status_done(); }
    ai_remember(history, &history_n, false, heard);
    if (r->text[0]) ai_remember(history, &history_n, true, r->text);
    last_turn = esp_timer_get_time();

    // 4. Speak it: audio from the chat reply, or from a separate speech model.
    status_edit()->voice = VOICE_SPEAKING; status_done();
    int64_t a0 = esp_timer_get_time();
    bool spoke = false;
    if (r->audio_b64) spoke = play_b64(r->audio_b64, why_buf, sizeof(why_buf));
    else if (c.speech_model[0] && r->text[0]) {
        char *body = ai_speech_body(&c, r->text), *wav = NULL;
        url(u, sizeof(u), "/audio/speech");
        http = body ? http_request("POST", u, "application/json", body, strlen(body), key, 30000, &wav, &len, REPLY_CAP) : -1;
        free(body);
        if (http == 200) spoke = player_play_wav((const uint8_t *)wav, len, why_buf, sizeof(why_buf));
        else snprintf(why_buf, sizeof(why_buf), "%s", http_why(http, NULL));
        free(wav);
    } else snprintf(why_buf, sizeof(why_buf), "OpenAI sent no audio");
    if (!spoke) { why = why_buf; goto out; }
    { status_t *s = status_edit(); s->t_audio_start = ms_since(a0) + s->t_tts_end; s->t_done = ms_since(t0); status_done(); }
    printf("VOICE turn: recorded %d ms, heard %u chars, answer %u chars, stt-end %d ms (OpenAI)\n", recorded_ms,
           (unsigned)strlen(heard), (unsigned)strlen(r->text), ms_since(t0));
    printf("VOICE answer spoken in %d ms\n", ms_since(a0));
out:
    if (why) fail(why);
    else { status_edit()->voice = VOICE_IDLE; status_done(); }
    if (r) { ai_reply_free(r); free(r); }
    if (key) { memset(key, 0, 200); free(key); }
    heap_caps_free(pcm);
}
