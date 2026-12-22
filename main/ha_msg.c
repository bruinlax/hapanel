#include "ha_msg.h"
#include "json_depth.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void copy(char *out, size_t size, const char *in) {
    if (!size) return;
    snprintf(out, size, "%s", in ? in : "");
}

// Speech engines often pad their text with spaces or a newline; show it without.
static void copy_trimmed(char *out, size_t size, const char *in) {
    while (in && (*in == ' ' || *in == '\t' || *in == '\n' || *in == '\r')) in++;
    copy(out, size, in);
    size_t n = strlen(out);
    while (n && (out[n - 1] == ' ' || out[n - 1] == '\t' || out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = 0;
}

static const char *str_at(const cJSON *obj, const char *key) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

bool ha_msg_parse(const char *text, size_t len, ha_msg_t *out) {
    memset(out, 0, sizeof(*out));
    out->root = json_parse(text, len);
    if (!cJSON_IsObject(out->root)) { ha_msg_free(out); return false; }
    const char *type = str_at(out->root, "type");
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(out->root, "id");
    out->id = cJSON_IsNumber(id) ? id->valueint : 0;
    if (!type) out->type = HA_MSG_UNKNOWN;
    else if (!strcmp(type, "auth_required")) out->type = HA_MSG_AUTH_REQUIRED;
    else if (!strcmp(type, "auth_ok")) out->type = HA_MSG_AUTH_OK;
    else if (!strcmp(type, "auth_invalid")) out->type = HA_MSG_AUTH_INVALID;
    else if (!strcmp(type, "pong")) out->type = HA_MSG_PONG;
    else if (!strcmp(type, "event")) {
        out->type = HA_MSG_EVENT;
        out->event = cJSON_GetObjectItemCaseSensitive(out->root, "event");
    } else if (!strcmp(type, "result")) {
        out->type = HA_MSG_RESULT;
        out->success = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(out->root, "success"));
        out->result = cJSON_GetObjectItemCaseSensitive(out->root, "result");
        const cJSON *err = cJSON_GetObjectItemCaseSensitive(out->root, "error");
        copy(out->error_code, sizeof(out->error_code), str_at(err, "code"));
        copy(out->error_message, sizeof(out->error_message), str_at(err, "message"));
    }
    if (out->type == HA_MSG_AUTH_INVALID) copy(out->error_message, sizeof(out->error_message), str_at(out->root, "message"));
    return true;
}

void ha_msg_free(ha_msg_t *m) {
    if (m->root) cJSON_Delete(m->root);
    memset(m, 0, sizeof(*m));
}

static char *print(cJSON *o) {
    char *s = o ? cJSON_PrintUnformatted(o) : NULL;
    cJSON_Delete(o);
    return s;
}

char *ha_msg_auth(const char *access_token) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "type", "auth");
    cJSON_AddStringToObject(o, "access_token", access_token);
    return print(o);
}

char *ha_msg_simple(int id, const char *type) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "id", id);
    cJSON_AddStringToObject(o, "type", type);
    return print(o);
}

char *ha_msg_assist_run(int id, const char *start_stage, const char *end_stage, int sample_rate, const char *text,
                        const char *pipeline_id, const char *conversation_id) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "id", id);
    cJSON_AddStringToObject(o, "type", "assist_pipeline/run");
    cJSON_AddStringToObject(o, "start_stage", start_stage);
    cJSON_AddStringToObject(o, "end_stage", end_stage);
    cJSON *input = cJSON_AddObjectToObject(o, "input");
    if (sample_rate > 0) cJSON_AddNumberToObject(input, "sample_rate", sample_rate);
    else cJSON_AddStringToObject(input, "text", text ? text : "");
    if (pipeline_id && pipeline_id[0]) cJSON_AddStringToObject(o, "pipeline", pipeline_id);
    if (conversation_id && conversation_id[0]) cJSON_AddStringToObject(o, "conversation_id", conversation_id);
    return print(o);
}

static const struct { const char *name; assist_event_kind_t kind; } kinds[] = {
    {"run-start", AE_RUN_START}, {"stt-start", AE_STT_START}, {"stt-vad-start", AE_STT_VAD_START},
    {"stt-vad-end", AE_STT_VAD_END}, {"stt-end", AE_STT_END}, {"intent-start", AE_INTENT_START},
    {"intent-progress", AE_INTENT_PROGRESS}, {"intent-end", AE_INTENT_END}, {"tts-start", AE_TTS_START},
    {"tts-end", AE_TTS_END}, {"run-end", AE_RUN_END}, {"error", AE_ERROR},
};

bool ha_assist_event(const cJSON *event, assist_event_t *out) {
    memset(out, 0, sizeof(*out));
    out->stt_handler = -1;
    const char *type = str_at(event, "type");
    if (!type) return false;
    out->kind = AE_OTHER;
    for (size_t i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++)
        if (!strcmp(type, kinds[i].name)) out->kind = kinds[i].kind;
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(event, "data");
    switch (out->kind) {
    case AE_RUN_START: {
        const cJSON *runner = cJSON_GetObjectItemCaseSensitive(data, "runner_data");
        const cJSON *h = cJSON_GetObjectItemCaseSensitive(runner, "stt_binary_handler_id");
        if (cJSON_IsNumber(h)) out->stt_handler = h->valueint;
        copy(out->conversation_id, sizeof(out->conversation_id), str_at(data, "conversation_id"));
        break;
    }
    case AE_STT_END:
        copy_trimmed(out->text, sizeof(out->text), str_at(cJSON_GetObjectItemCaseSensitive(data, "stt_output"), "text"));
        break;
    case AE_INTENT_END: {
        const cJSON *io = cJSON_GetObjectItemCaseSensitive(data, "intent_output");
        const cJSON *speech = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(io, "response"), "speech");
        copy_trimmed(out->text, sizeof(out->text), str_at(cJSON_GetObjectItemCaseSensitive(speech, "plain"), "speech"));
        copy(out->conversation_id, sizeof(out->conversation_id), str_at(io, "conversation_id"));
        out->continue_conversation = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(io, "continue_conversation"));
        break;
    }
    case AE_TTS_END: {
        const cJSON *t = cJSON_GetObjectItemCaseSensitive(data, "tts_output");
        copy(out->url, sizeof(out->url), str_at(t, "url"));
        copy(out->mime, sizeof(out->mime), str_at(t, "mime_type"));
        break;
    }
    case AE_ERROR:
        copy(out->code, sizeof(out->code), str_at(data, "code"));
        copy(out->message, sizeof(out->message), str_at(data, "message"));
        break;
    default:
        break;
    }
    return true;
}

bool ha_pipeline_parse(const cJSON *result, ha_pipeline_t *out) {
    memset(out, 0, sizeof(*out));
    if (!cJSON_IsObject(result)) return false;
    copy(out->id, sizeof(out->id), str_at(result, "id"));
    copy(out->tts_engine, sizeof(out->tts_engine), str_at(result, "tts_engine"));
    copy(out->tts_language, sizeof(out->tts_language), str_at(result, "tts_language"));
    copy(out->tts_voice, sizeof(out->tts_voice), str_at(result, "tts_voice"));
    out->has_stt = str_at(result, "stt_engine") != NULL;
    return true;
}

char *ha_tts_get_url_body(const ha_pipeline_t *p, const char *message) {
    if (!p->tts_engine[0]) return NULL;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "engine_id", p->tts_engine);
    cJSON_AddStringToObject(o, "message", message);
    if (p->tts_language[0]) cJSON_AddStringToObject(o, "language", p->tts_language);
    cJSON *opt = cJSON_AddObjectToObject(o, "options");
    if (p->tts_voice[0]) cJSON_AddStringToObject(opt, "voice", p->tts_voice);
    cJSON_AddStringToObject(opt, "preferred_format", "wav");
    cJSON_AddNumberToObject(opt, "preferred_sample_rate", 16000);
    cJSON_AddNumberToObject(opt, "preferred_sample_channels", 1);
    cJSON_AddNumberToObject(opt, "preferred_sample_bytes", 2);
    return print(o);
}

bool ha_tts_get_url_parse(const char *json, char *out, size_t size) {
    cJSON *o = json_parse_str(json);
    const char *v = str_at(o, "path");
    if (!v) v = str_at(o, "url");
    bool ok = v && (size_t)snprintf(out, size, "%s", v) < size;
    cJSON_Delete(o);
    return ok;
}

bool oauth_parse_token(const char *json, oauth_token_t *out) {
    memset(out, 0, sizeof(*out));
    cJSON *o = json_parse_str(json);
    if (!cJSON_IsObject(o)) { cJSON_Delete(o); copy(out->error, sizeof(out->error), "bad-reply"); return false; }
    const char *err = str_at(o, "error");
    const char *at = str_at(o, "access_token");
    const cJSON *exp = cJSON_GetObjectItemCaseSensitive(o, "expires_in");
    bool ok = !err && at && strlen(at) < sizeof(out->access_token);
    if (ok) {
        copy(out->access_token, sizeof(out->access_token), at);
        const char *rt = str_at(o, "refresh_token");
        if (rt && strlen(rt) < sizeof(out->refresh_token)) copy(out->refresh_token, sizeof(out->refresh_token), rt);
        out->expires_in = cJSON_IsNumber(exp) ? exp->valueint : 1800;
    } else copy(out->error, sizeof(out->error), err ? err : "no-token");
    cJSON_Delete(o);
    return ok;
}

const char *ha_voice_error_words(const char *code, const char *message) {
    static const struct { const char *code, *words; } known[] = {
        {"stt-provider-missing", "Home Assistant has no speech-to-text set up"},
        {"stt-provider-unsupported-metadata", "Home Assistant's speech-to-text does not support this language"},
        {"stt-stream-failed", "Home Assistant's speech-to-text failed"},
        {"stt-no-text-recognized", "Did not catch that"},
        {"intent-not-supported", "Home Assistant has no conversation agent set up"},
        {"intent-agent-not-found", "Home Assistant's conversation agent is gone"},
        {"intent-failed", "Home Assistant's conversation agent failed"},
        {"intent-busy", "Home Assistant is busy with another question"},
        {"intent-unauthorized", "The panel's user may not use that conversation agent"},
        {"tts-not-supported", "Home Assistant's text-to-speech does not support this language"},
        {"pipeline-not-found", "Home Assistant has no voice assistant set up"},
        {"cloud-auth-failed", "Home Assistant Cloud is not signed in"},
    };
    for (size_t i = 0; code && i < sizeof(known) / sizeof(known[0]); i++)
        if (!strcmp(code, known[i].code)) return known[i].words;
    // A pipeline with a stage left empty fails validation before it starts, with words in the message.
    if (code && !strcmp(code, "validation-error") && message) {
        if (strstr(message, "speech-to-text")) return "Home Assistant has no speech-to-text set up";
        if (strstr(message, "text-to-speech")) return "Home Assistant has no text-to-speech set up";
        if (strstr(message, "conversation")) return "Home Assistant has no conversation agent set up";
    }
    return message && message[0] ? message : code && code[0] ? code : "Voice failed";
}
