// Firmware updates and the way back.
//
// Receiving: BEGIN <size> <sha256>, DATA <n> + n raw bytes (n <= 1024), SIGN <128 hex: ECDSA P-256 r||s over the
// SHA-256 of the image>, COMMIT. The image is written to the slot that is not running, checked (SHA-256, signature
// against the public key built into this firmware, ESP image validity), selected for the next boot, and the device
// restarts. The same protocol runs on the USB console and the authenticated network console (tools/update.py).
//
// Staying: a new image boots "pending verify". update_confirm_start() marks it valid once the screen is up, the
// network console is reachable and, when Home Assistant is configured, the panel has connected to it and has had the
// dashboard for 10 s (without Home Assistant: after 60 s up). If that has not happened within 180 s (300 s with Home
// Assistant) it is marked invalid and the device restarts into the previous slot. A crash before then also returns
// to the previous slot (the bootloader).
//
// Crash loops after that: update_crash_guard() (first thing at boot) counts crash and watchdog resets that came
// within 5 minutes of starting; three in a row select the previous firmware, if there is a usable one.
//
// Older images: any image signed with the update key is accepted, older versions too. That is deliberate: sending
// the previous signed image is how a firmware is replaced when GOBACK is not possible. See docs/SECURITY.md.
//
// Going back: GOBACK selects the other slot (if it holds a valid image) and restarts into it.
#pragma once
#include <stdbool.h>

// Handles BEGIN/DATA/SIGN/COMMIT/ABORT. in_fd is read for DATA bytes; replies go to out_fd. False if not an update
// command.
bool update_command(const char *line, int in_fd, int out_fd);
bool update_in_progress(void);
void update_abort(void);
const char *update_ota_state(void);
const char *update_running_slot(void);
// The other slot's firmware version, or "" when it holds none.
void update_other_slot(char *label, int label_size, char *version, int version_size);
bool update_go_back(char *why, int why_size);   // selects the other slot; the caller restarts
void update_confirm_start(void);
void update_crash_guard(void);
unsigned update_crash_count(void);
unsigned update_rtc_boots(void);   // starts since the last power cut, kept in RTC memory (proves it is kept)
