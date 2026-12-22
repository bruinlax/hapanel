#include "ai_msg.h"
#include "json_depth.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"

const char AI_SYSTEM_PROMPT[] =
    "You are Jarvis, the voice assistant on a wall panel at home. Your words are spoken aloud: answer in one or two "
    "short sentences, without lists, markdown or emoji. For anything about the home (lights, switches, climate, "
    "covers, media, scenes, or the state of a device), call home_assistant with a plain English command and then "
    "tell the person briefly what happened.";

static void str(char *out, size_t size, const cJSON *s) {
    snprintf(out, size, "%s", cJSON_IsString(s) ? s->valuestring : "");
}

static cJSON *msg(const char *role, const char *content) {
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "role", role);
    if (content) cJSON_AddStringToObject(m, "content", content);
    return m;
}

char *ai_chat_body(const ai_cfg_t *c, const ai_said_t *history, int n, const char *user, const ai_call_t *call,
                   const char *tool_result) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "model", c->chat_model);
    if (!c->speech_model[0]) {   // the answer as speech, from the same call
        cJSON *mod = cJSON_AddArrayToObject(root, "modalities");
        cJSON_AddItemToArray(mod, cJSON_CreateString("text"));
        cJSON_AddItemToArray(mod, cJSON_CreateString("audio"));
        cJSON *audio = cJSON_AddObjectToObject(root, "audio");
        cJSON_AddStringToObject(audio, "voice", c->voice);
        cJSON_AddStringToObject(audio, "format", "wav");
    }
    cJSON *msgs = cJSON_AddArrayToObject(root, "messages");
    cJSON_AddItemToArray(msgs, msg("system", AI_SYSTEM_PROMPT));
    for (int i = 0; i < n; i++) cJSON_AddItemToArray(msgs, msg(history[i].assistant ? "assistant" : "user", history[i].text));
    cJSON_AddItemToArray(msgs, msg("user", user));
    if (call && call->id[0]) {
        cJSON *a = msg("assistant", NULL);
        cJSON *calls = cJSON_AddArrayToObject(a, "tool_calls");
        cJSON *tc = cJSON_CreateObject();
        cJSON_AddStringToObject(tc, "id", call->id);
        cJSON_AddStringToObject(tc, "type", "function");
        cJSON *fn = cJSON_AddObjectToObject(tc, "function");
        cJSON_AddStringToObject(fn, "name", call->name);
        cJSON_AddStringToObject(fn, "arguments", call->args);
        cJSON_AddItemToArray(calls, tc);
        cJSON_AddItemToArray(msgs, a);
        cJSON *t = msg("tool", tool_result ? tool_result : "");
        cJSON_AddStringToObject(t, "tool_call_id", call->id);
        cJSON_AddItemToArray(msgs, t);
    }
    cJSON *tools = cJSON_AddArrayToObject(root, "tools");
    cJSON *tool = cJSON_CreateObject();
    cJSON_AddStringToObject(tool, "type", "function");
    cJSON *fn = cJSON_AddObjectToObject(tool, "function");
    cJSON_AddStringToObject(fn, "name", "home_assistant");
    cJSON_AddStringToObject(fn, "description",
                            "Control or ask about the home through Home Assistant, e.g. \"turn on the kitchen light\" "
                            "or \"is the front door locked\". Returns Home Assistant's answer.");
    cJSON *p = cJSON_AddObjectToObject(fn, "parameters");
    cJSON_AddStringToObject(p, "type", "object");
    cJSON *props = cJSON_AddObjectToObject(p, "properties");
    cJSON *cmd = cJSON_AddObjectToObject(props, "command");
    cJSON_AddStringToObject(cmd, "type", "string");
    cJSON_AddStringToObject(cmd, "description", "The command or question, in plain English.");
    cJSON *req = cJSON_AddArrayToObject(p, "required");
    cJSON_AddItemToArray(req, cJSON_CreateString("command"));
    cJSON_AddItemToArray(tools, tool);
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

bool ai_chat_parse(const char *json, ai_reply_t *r) {
    memset(r, 0, sizeof(*r));
    cJSON *root = json_parse_str(json);
    if (!root) return false;
    cJSON *err = cJSON_GetObjectItem(root, "error");
    if (err) str(r->error, sizeof(r->error), cJSON_GetObjectItem(err, "message"));
    cJSON *m = cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(root, "choices"), 0), "message");
    bool ok = m != NULL;
    if (m) {
        cJSON *tc = cJSON_GetArrayItem(cJSON_GetObjectItem(m, "tool_calls"), 0);
        if (tc) {
            cJSON *fn = cJSON_GetObjectItem(tc, "function");
            str(r->call.id, sizeof(r->call.id), cJSON_GetObjectItem(tc, "id"));
            str(r->call.name, sizeof(r->call.name), cJSON_GetObjectItem(fn, "name"));
            str(r->call.args, sizeof(r->call.args), cJSON_GetObjectItem(fn, "arguments"));
        }
        cJSON *audio = cJSON_GetObjectItem(m, "audio");
        cJSON *data = cJSON_GetObjectItem(audio, "data");
        if (cJSON_IsString(data) && data->valuestring[0]) {
            r->audio_b64 = data->valuestring;     // take the string over instead of copying it
            data->valuestring = NULL;
        }
        cJSON *content = cJSON_GetObjectItem(m, "content");
        if (cJSON_IsString(content) && content->valuestring[0]) str(r->text, sizeof(r->text), content);
        else str(r->text, sizeof(r->text), cJSON_GetObjectItem(audio, "transcript"));
        ok = r->call.id[0] || r->audio_b64 || r->text[0];
    }
    cJSON_Delete(root);
    return ok;
}

void ai_reply_free(ai_reply_t *r) {
    if (r->audio_b64) cJSON_free(r->audio_b64);
    r->audio_b64 = NULL;
}

char *ai_speech_body(const ai_cfg_t *c, const char *text) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "model", c->speech_model);
    cJSON_AddStringToObject(root, "input", text);
    cJSON_AddStringToObject(root, "voice", c->voice);
    cJSON_AddStringToObject(root, "response_format", "wav");
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

bool ai_transcript_parse(const char *json, char *out, size_t size, char *error, size_t error_size) {
    out[0] = error[0] = 0;
    cJSON *root = json_parse_str(json);
    if (!root) return false;
    str(out, size, cJSON_GetObjectItem(root, "text"));
    cJSON *err = cJSON_GetObjectItem(root, "error");
    if (err) str(error, error_size, cJSON_GetObjectItem(err, "message"));
    cJSON_Delete(root);
    size_t a = strspn(out, " \t\r\n");   // trim
    memmove(out, out + a, strlen(out + a) + 1);
    for (size_t n = strlen(out); n && strchr(" \t\r\n", out[n - 1]); n--) out[n - 1] = 0;
    return out[0] != 0;
}

bool ai_tool_command(const char *args, char *out, size_t size) {
    out[0] = 0;
    cJSON *root = json_parse_str(args);
    if (root) str(out, size, cJSON_GetObjectItem(root, "command"));
    cJSON_Delete(root);
    return out[0] != 0;
}

bool ai_ha_speech(const char *json, char *out, size_t size) {
    out[0] = 0;
    cJSON *root = json_parse_str(json);
    cJSON *s = cJSON_GetObjectItem(cJSON_GetObjectItem(cJSON_GetObjectItem(cJSON_GetObjectItem(root, "response"), "speech"), "plain"), "speech");
    str(out, size, s);
    cJSON_Delete(root);
    return out[0] != 0;
}

char *ai_ha_conversation_body(const char *text) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "text", text);
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

static void le32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

uint8_t *ai_multipart(const char *model, const int16_t *pcm, size_t samples, int rate, char *boundary, size_t *len) {
    snprintf(boundary, 40, "hapanel-%08x%08x", (unsigned)samples, (unsigned)rand());
    char head[512], tail[64];
    int hn = snprintf(head, sizeof(head),
                      "--%s\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\n%s\r\n"
                      "--%s\r\nContent-Disposition: form-data; name=\"response_format\"\r\n\r\njson\r\n"
                      "--%s\r\nContent-Disposition: form-data; name=\"file\"; filename=\"speech.wav\"\r\n"
                      "Content-Type: audio/wav\r\n\r\n", boundary, model, boundary, boundary);
    int tn = snprintf(tail, sizeof(tail), "\r\n--%s--\r\n", boundary);
    if (hn <= 0 || (size_t)hn >= sizeof(head)) return NULL;
    size_t data = samples * 2;
    *len = hn + 44 + data + tn;
    uint8_t *b = malloc(*len), *p = b;
    if (!b) return NULL;
    memcpy(p, head, hn); p += hn;
    memcpy(p, "RIFF", 4); le32(p + 4, 36 + data); memcpy(p + 8, "WAVEfmt ", 8); le32(p + 16, 16);
    p[20] = 1; p[21] = 0; p[22] = 1; p[23] = 0;                       // PCM, mono
    le32(p + 24, rate); le32(p + 28, rate * 2); p[32] = 2; p[33] = 0; p[34] = 16; p[35] = 0;
    memcpy(p + 36, "data", 4); le32(p + 40, data); p += 44;
    memcpy(p, pcm, data); p += data;                                    // little-endian, as the chip is
    memcpy(p, tail, tn);
    return b;
}

void ai_remember(ai_said_t *history, int *n, bool assistant, const char *text) {
    if (*n == AI_HISTORY) { memmove(history, history + 1, sizeof(*history) * (AI_HISTORY - 1)); (*n)--; }
    history[*n].assistant = assistant;
    snprintf(history[*n].text, sizeof(history[*n].text), "%s", text);
    (*n)++;
}
