// Line commands on the USB serial console and on TCP port 3232 (the network console).
// The network console authenticates each connection with a challenge: the device sends "NONCE <64 hex>", the client
// answers "AUTH <hex HMAC-SHA256(console key, nonce bytes)>". The key never crosses the network.
// Commands (HELP lists them): STATUS, VOLUME, WAKE, ASK, SAY, PLAY, TONES, GOBACK, REBOOT, SIGNOUT, the update
// commands (update.h); on USB only: WIFI (sets the network) and KEY (prints the console key).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void console_start(void);          // the network console; the USB console runs in console_usb_loop()
void console_usb_loop(void);       // never returns
bool console_listening(void);
void console_printf(int fd, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void console_send_bytes(int fd, const uint8_t *buf, size_t n);
bool console_read_exact(int fd, uint8_t *buf, size_t n, int timeout_ms);
const char *console_agent_key_id(void);   // in an AGENT command: the id of the assistant key that signed in ("" for the console key)
