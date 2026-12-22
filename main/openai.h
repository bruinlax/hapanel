// The "OpenAI" assistant: after the wake word, what is said is recorded (end of speech found on the panel, vad.c),
// transcribed, answered by a chat model that can control the home through Home Assistant's own conversation API,
// and the answer is played. Three plain HTTPS calls (two without a home command). The API key and settings are
// kept in NVS; the key is never logged or shown. Conversation memory is a few messages in RAM only.
#pragma once
#include <stdbool.h>
#include <stdint.h>

void openai_init(void);
bool openai_active(void);                 // the owner chose OpenAI to answer (and a key is saved)
bool openai_has_key(void);
bool openai_set_active(bool on);          // stored; false (no change) when turning on without a key
// Check the key against the service (GET <base>/models), then store it. False with *why set in plain words.
bool openai_set_key(const char *key, const char **why);
void openai_remove_key(void);
// Settings that are not secret: base, chat, stt, voice, speech ("" restores the default). False for unknown names.
bool openai_config(const char *name, const char *value);
const char *openai_config_get(const char *name);
// One voice turn (on the assist task). Records, asks, plays; status shows progress. t0: when the turn began.
void openai_turn(int64_t t0);
