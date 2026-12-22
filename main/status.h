// One snapshot of what the device is doing, written by each module and read by the screen and the STATUS command.
// Never put secrets, audio or anything a person said into anything here except `heard`/`answer`, which only the
// screen shows (STATUS reports their lengths, not their text).
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { NET_STARTING, NET_SETUP, NET_CONNECTING, NET_CONNECTED, NET_FAILED } net_state_t;
typedef enum { HA_NOT_SET, HA_SIGNING_IN, HA_CONNECTING, HA_CONNECTED, HA_AUTH_FAILED, HA_UNREACHABLE } ha_state_t;
typedef enum { VOICE_OFF, VOICE_IDLE, VOICE_RECORDING, VOICE_THINKING, VOICE_SPEAKING, VOICE_ERROR } voice_state_t;

typedef struct {
    net_state_t net;
    char ssid[33];
    char ip[16];
    int rssi;
    bool eth_up;
    char setup_ap[33];         // the setup hotspot's name while in setup mode
    char setup_ap_key[17];     // its password (generated, not a home network password)
    ha_state_t ha;
    char ha_url[128];          // the Home Assistant address (no credentials)
    char ha_error[64];
    char ha_user[64];          // the Home Assistant user the panel is signed in as (its display name)
    voice_state_t voice;
    bool wake_enabled;
    bool mic_ok;
    char heard[160];
    char answer[320];
    char voice_error[80];
    char voice_error_code[48]; // Home Assistant's pipeline error code of the last turn, if any
    // Timings of the last voice turn, in ms from the wake word (no content).
    int t_run_start, t_stt_end, t_intent_end, t_tts_end, t_audio_start, t_done;
    unsigned turns, turns_failed;
    bool playing;
    int volume;
    bool openai;               // the OpenAI assistant answers (otherwise Home Assistant)
} status_t;

void status_init(void);
void status_get(status_t *out);
// Change fields under the lock: status_edit(s) { s->voice = VOICE_IDLE; } status_done();
status_t *status_edit(void);
void status_done(void);
