// The agent link: an LLM on a computer (tools/hapanel-mcp) shows a message, speaks, plays a sound, or asks to listen.
//
// Listening needs a finger on Allow, every time: a request only draws a prompt, and the microphone is not touched
// until someone presses Allow on the panel itself. A TAP from the network console does not count (ui.h).
// The commands (AGENT ..., docs/AGENT.md) run on the signed network console only. What they carry (messages, sounds,
// recordings) is sealed with AES-256-GCM under a key made from the console session's.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "agent_req.h"

void agent_start(void);
// One "AGENT ..." line from a console session that has `seal_key`, or from USB (NULL: nothing sealed; uploads and
// recordings go as base64, PUT64/GET64). False: not an agent command.
bool agent_command(const char *line, int fd, const uint8_t seal_key[32]);

// For the screen (agent_ui.c).
typedef enum { AGENT_SHOW_NOTHING, AGENT_SHOW_MESSAGE, AGENT_SHOW_ASK, AGENT_SHOW_RECORDING, AGENT_SHOW_CHOICES, AGENT_SHOW_LOOK } agent_mode_t;
typedef struct {
    agent_mode_t mode;
    uint32_t id;           // of the message or the listen request
    int seconds;           // ask: the longest recording
    int left;              // ask: seconds until the prompt closes; recording: seconds of recording left
    agent_req_t req;
} agent_view_t;
agent_mode_t agent_view(uint32_t *id, int *left);   // cheap: what to show now
void agent_view_full(agent_view_t *out);
void agent_allow(uint32_t id);      // from a finger on the screen only
void agent_deny(uint32_t id);
void agent_done(uint32_t id);       // end the recording and keep it
void agent_cancel(uint32_t id);     // end the recording and wipe it
void agent_dismiss(uint32_t id);

// From the setup page (web.c): a message typed on a phone. Characters the screen's fonts lack are replaced.
bool agent_show_text(const char *from, const char *title, const char *text);
int agent_clients(char *who, size_t size);   // programs connected now, and their names in a few words ("" for none)
int agent_key_last_seen_s(const char *id);   // seconds since that assistant key was last used; -1: not since the restart
bool agent_client_here(uint32_t id);         // that program said AGENT HERE, and is not gone
// Seals n bytes for this session: `what` is authenticated with them. out: n + AGENT_SEAL_EXTRA bytes.
bool agent_seal(const uint8_t key[32], const char *what, const uint8_t *in, size_t n, uint8_t *out);
void agent_forget_key(const char *id);       // its programs are disconnected (NULL: all)
// The mascot's face chosen with AGENT FACE (mascot_view.h), or -1. once: played once; round: changes with each request.
int agent_face(bool *once, unsigned *round);
bool agent_take_focus(void);
#include "sounds.h"
sound_t agent_sound(void);        // the notification sound (Settings > Dashboard) for a message that asks for one
void agent_set_sound(sound_t s);
bool agent_owns_voice(void);     // a recording or sound for an assistant runs: not a "Jarvis" turn (voice_ui.c)
int agent_level(bool *speech);   // while recording: 0..100, and whether it counts as speech now
const char *agent_listen_result(uint32_t id);  // "ready", "silent", "denied", "expired", "cancelled", "failed" (agent_ui.c)                 // AGENT FOCUS asked for the Dashboard (and clears the request)
