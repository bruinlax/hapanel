// End of speech for the OpenAI route (Home Assistant's pipeline has its own detector). A plain energy detector:
// the first 300 ms set the room's noise floor; speech is energy well above it; the turn ends after a pause once
// something was said, when nothing is said at all, or at the length limit. Pure C, unit-tested on the host.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { VAD_LISTENING, VAD_SPEECH, VAD_DONE_SPEECH, VAD_DONE_SILENT, VAD_DONE_LONG } vad_state_t;

typedef struct {
    int rate;
    int ms;                 // audio seen so far
    int speech_ms;          // audio above the threshold
    int quiet_ms;           // current run of quiet audio after speech
    int gap_ms;             // current run of quiet before it counts as speech (short dips between syllables are allowed)
    double loudest;         // the loudest block (RMS), for the log
    double floor;           // the room's noise level (RMS)
    int floor_frames;
    int end_quiet_ms;       // this much quiet after speech ends it; vad_init sets it and max_ms for a command
    int max_ms;             // the longest recording
    int no_speech_ms;       // nothing said this long: give up
    vad_state_t state;
} vad_t;

void vad_init(vad_t *v, int rate);
// Feed one block of samples (any size up to a second). Returns the state after it; VAD_DONE_* means stop recording.
vad_state_t vad_feed(vad_t *v, const int16_t *pcm, size_t n);
double vad_threshold(const vad_t *v);   // the level that counts as speech now
