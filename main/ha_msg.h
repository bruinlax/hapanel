// Home Assistant websocket messages: building requests and reading replies and Assist pipeline events.
// Pure cJSON code with no ESP-IDF dependencies: unit-tested on the host (test/host).
// Reference: https://developers.home-assistant.io/docs/api/websocket and
//            https://developers.home-assistant.io/docs/voice/pipelines
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "cJSON.h"

typedef enum {
    HA_MSG_UNKNOWN, HA_MSG_AUTH_REQUIRED, HA_MSG_AUTH_OK, HA_MSG_AUTH_INVALID, HA_MSG_RESULT, HA_MSG_EVENT, HA_MSG_PONG,
} ha_msg_type_t;

typedef struct {
    ha_msg_type_t type;
    int id;                 // 0 when the message has none
    bool success;           // result messages
    char error_code[48];    // result messages that failed
    char error_message[96];
    cJSON *root;            // the whole message (owned; free with ha_msg_free)
    const cJSON *result;    // result messages: "result"
    const cJSON *event;     // event messages: "event"
} ha_msg_t;

bool ha_msg_parse(const char *text, size_t len, ha_msg_t *out);
void ha_msg_free(ha_msg_t *m);

// Each returns a malloc'd JSON string (free() it) or NULL.
char *ha_msg_auth(const char *access_token);
char *ha_msg_simple(int id, const char *type);   // {"id":N,"type":T}
// Assist pipeline run. Audio input (start "stt"): sample_rate > 0. Text input (start "intent" or "tts"): text.
// pipeline_id and conversation_id may be NULL or "".
char *ha_msg_assist_run(int id, const char *start_stage, const char *end_stage, int sample_rate, const char *text,
                        const char *pipeline_id, const char *conversation_id);

typedef enum {
    AE_OTHER, AE_RUN_START, AE_STT_START, AE_STT_VAD_START, AE_STT_VAD_END, AE_STT_END, AE_INTENT_START,
    AE_INTENT_PROGRESS, AE_INTENT_END, AE_TTS_START, AE_TTS_END, AE_RUN_END, AE_ERROR,
} assist_event_kind_t;

typedef struct {
    assist_event_kind_t kind;
    int stt_handler;            // run-start: the binary handler id that prefixes each audio frame (-1 if none)
    char text[320];             // stt-end: what was heard; intent-end: the spoken answer
    char conversation_id[72];   // run-start / intent-end
    bool continue_conversation; // intent-end
    char url[256];              // tts-end: the audio (usually a path on the Home Assistant server)
    char mime[32];              // tts-end
    char code[48];              // error
    char message[128];          // error
} assist_event_t;

bool ha_assist_event(const cJSON *event, assist_event_t *out);

// Plain words for a failed voice turn, from Home Assistant's pipeline error code (and its message when the code is
// not one we know). Never contains what was said.
const char *ha_voice_error_words(const char *code, const char *message);

// The parts of a pipeline (assist_pipeline/pipeline/get) needed to speak the answer.
typedef struct {
    char id[64];
    char tts_engine[64];
    char tts_language[24];
    char tts_voice[64];
    bool has_stt;
} ha_pipeline_t;
bool ha_pipeline_parse(const cJSON *result, ha_pipeline_t *out);

// POST /api/tts_get_url body asking for 16 kHz mono 16-bit WAV, so no MP3 decoder is needed on the device.
char *ha_tts_get_url_body(const ha_pipeline_t *p, const char *message);
// {"url": ..., "path": ...} -> path (preferred) or url.
bool ha_tts_get_url_parse(const char *json, char *out, size_t size);

// Token endpoint reply.
typedef struct {
    char access_token[1024];
    char refresh_token[512];
    int expires_in;
    char error[64];
} oauth_token_t;
bool oauth_parse_token(const char *json, oauth_token_t *out);
