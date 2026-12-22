// A voice turn through Home Assistant's Assist pipeline:
//   wake word (or ASK / a tap) -> record and stream 16 kHz PCM over the websocket (start_stage "stt", end_stage
//   "intent") -> Home Assistant's speech-to-text and conversation agent -> the answer text -> Home Assistant's
//   text-to-speech as 16 kHz WAV (POST /api/tts_get_url) -> the speaker.
// Neither audio nor what was said is logged; STATUS reports timings and lengths only.
#pragma once
#include <stdbool.h>

void assist_start(void);
bool assist_wake(const char *why);       // start a turn now (false when one is running)
bool assist_say(const char *text);       // speak text through Home Assistant's text-to-speech
// The microphone and speaker for something else (agent.c): while claimed, no voice turn starts. False: in use.
bool assist_claim(void);
void assist_release(void);
bool assist_speak_blocking(const char *text, char *why, int why_size);
