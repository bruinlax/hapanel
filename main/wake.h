// The microphone task: hears every frame, runs the "Jarvis" wake word (ESP-SR WakeNet9) while wake listening is on,
// and while a voice turn records, copies the frames into a stream the turn sends to Home Assistant.
// Nothing heard while only listening for the wake word leaves this task.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void wake_start(void);
bool wake_enabled(void);
void wake_set_enabled(bool on);   // stored
const char *wake_model(void);

// Recording for a voice turn (assist.c).
void mic_record_begin(void);      // frames from now on go to the stream
void mic_record_end(void);
// Up to max samples; waits up to timeout_ms for the first. Returns the count (0 on timeout).
size_t mic_record_read(int16_t *out, size_t max, int timeout_ms);
