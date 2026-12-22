// The OpenAI messages for the "OpenAI" assistant (openai.c): request bodies and reply parsing for
// /audio/transcriptions, /chat/completions (text in, text and WAV audio out, one tool) and /audio/speech.
// Pure C with cJSON, unit-tested on the host. Nothing here logs.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AI_HISTORY 6   // remembered messages (3 turns), RAM only

typedef struct {
    char chat_model[48], stt_model[48], voice[24], speech_model[48];   // speech_model "": audio comes from the chat
} ai_cfg_t;

typedef struct { bool assistant; char text[400]; } ai_said_t;

typedef struct {                // the tool call the model asked for, if any
    char id[64], name[32], args[400];
} ai_call_t;

typedef struct {
    char text[400];             // what to show (the spoken transcript, or the text answer)
    char *audio_b64;            // WAV, base64 (malloc'd; free it), or NULL
    ai_call_t call;             // call.id[0] when the model wants a tool
    char error[160];            // the service's error message, when there was one
} ai_reply_t;

extern const char AI_SYSTEM_PROMPT[];

// A chat request: the system prompt, the remembered messages, what was just said, and (after a tool call) the
// call and its result. malloc'd; free it.
char *ai_chat_body(const ai_cfg_t *c, const ai_said_t *history, int n, const char *user, const ai_call_t *call,
                   const char *tool_result);
bool ai_chat_parse(const char *json, ai_reply_t *r);
void ai_reply_free(ai_reply_t *r);
char *ai_speech_body(const ai_cfg_t *c, const char *text);
bool ai_transcript_parse(const char *json, char *out, size_t size, char *error, size_t error_size);
bool ai_tool_command(const char *args, char *out, size_t size);   // the "command" argument of home_assistant
// The answer Home Assistant's conversation API gave (response.speech.plain.speech).
bool ai_ha_speech(const char *json, char *out, size_t size);
char *ai_ha_conversation_body(const char *text);
// A multipart/form-data upload of 16 kHz mono PCM as a WAV file. *len gets the body length; boundary is written
// to boundary (at least 40 bytes). malloc'd; free it.
uint8_t *ai_multipart(const char *model, const int16_t *pcm, size_t samples, int rate, char *boundary, size_t *len);
// Remember one message, dropping the oldest when full.
void ai_remember(ai_said_t *history, int *n, bool assistant, const char *text);
