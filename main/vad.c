#include "vad.h"
#include <math.h>

#define FLOOR_MS 300        // learn the room this long
#define END_QUIET_MS 800    // this much quiet after speech ends the turn
#define MIN_SPEECH_MS 200   // shorter bursts are noise, not speech
#define NO_SPEECH_MS 6000   // nothing said this long: give up
#define MAX_MS 12000        // the longest command
#define MAX_FLOOR 800.0     // someone already talking in the first 300 ms is not the room
#define ONSET_GAP_MS 300   // gaps this short, between short words ("test, test"), do not restart the count to MIN_SPEECH_MS
#define ABOVE_ROOM 2.5     // speech is this many times the room's level (3 missed soft speech on the panel)
#define MIN_LEVEL 300.0     // an absolute floor, so a silent room does not make every click "speech"

void vad_init(vad_t *v, int rate) {
    *v = (vad_t){.rate = rate, .end_quiet_ms = END_QUIET_MS, .max_ms = MAX_MS, .state = VAD_LISTENING};
    v->no_speech_ms = NO_SPEECH_MS;
}

double vad_threshold(const vad_t *v) { return fmax(fmin(v->floor, MAX_FLOOR) * ABOVE_ROOM, MIN_LEVEL); }

vad_state_t vad_feed(vad_t *v, const int16_t *pcm, size_t n) {
    if (v->state >= VAD_DONE_SPEECH || !n) return v->state;
    double sum = 0;
    for (size_t i = 0; i < n; i++) sum += (double)pcm[i] * pcm[i];
    double rms = sqrt(sum / n);
    int ms = (int)(n * 1000 / v->rate);
    v->ms += ms;
    if (rms > v->loudest) v->loudest = rms;
    if (v->ms <= FLOOR_MS) {   // the wake word's tail may still be in here: keep the quietest estimate
        v->floor = v->floor_frames++ ? fmin(v->floor, rms) : rms;
        return v->state;
    }
    double threshold = vad_threshold(v);
    if (rms > threshold) {
        v->speech_ms += ms;
        v->quiet_ms = 0;
        v->gap_ms = 0;
        if (v->speech_ms >= MIN_SPEECH_MS) v->state = VAD_SPEECH;
    } else if (v->state == VAD_SPEECH) {
        v->quiet_ms += ms;
        if (v->quiet_ms >= v->end_quiet_ms) v->state = VAD_DONE_SPEECH;
    } else if (v->speech_ms && (v->gap_ms += ms) <= ONSET_GAP_MS) {
        // a dip between syllables: keep counting towards speech
    } else {
        v->speech_ms = 0;   // a short burst that did not become speech
        v->gap_ms = 0;
        v->floor = v->floor * 0.95 + rms * 0.05;
    }
    if (v->state == VAD_LISTENING && v->ms >= v->no_speech_ms) v->state = VAD_DONE_SILENT;
    if (v->state < VAD_DONE_SPEECH && v->ms >= v->max_ms) v->state = v->state == VAD_SPEECH ? VAD_DONE_LONG : VAD_DONE_SILENT;
    return v->state;
}
