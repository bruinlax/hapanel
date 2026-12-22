// What an agent (an LLM, through tools/hapanel-mcp) may ask of the panel, parsed and bounded. Pure C, unit-tested on
// the host (test/host). The panel's side of the feature is agent.c; docs/AGENT.md describes it.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AGENT_FROM_MAX 32        // characters of the sender's name
#define AGENT_TITLE_MAX 80
#define AGENT_TEXT_MAX 4000      // bytes of markdown on the screen
#define AGENT_SAY_MAX 1000       // bytes spoken at once
#define AGENT_LISTEN_MAX_S 60
#define AGENT_LISTEN_DEFAULT_S 30
#define AGENT_EXPIRES_MAX 86400   // a day
#define AGENT_SEAL_EXTRA 28      // a sealed blob: 12 bytes nonce, the ciphertext, 16 bytes tag

typedef struct {
    char from[AGENT_FROM_MAX + 1];
    char title[AGENT_TITLE_MAX + 1];
    char text[AGENT_TEXT_MAX + 1];
    bool sound;                  // show: play the notification sound chosen on the panel
    int seconds;                 // listen: the longest recording
    int expires;                 // listen: the prompt closes unanswered after this many seconds; 0: it waits for an answer
} agent_req_t;

typedef enum { AGENT_REQ_SHOW, AGENT_REQ_SAY, AGENT_REQ_LISTEN } agent_req_kind_t;

// JSON {"from", "title", "text", "sound", "seconds", "expires"} into r. NULL when it is fine, otherwise why not (an ERR word).
// `json` need not end with a zero. Control characters other than a line break are refused.
const char *agent_req_parse(agent_req_kind_t kind, const char *json, size_t len, agent_req_t *r);
// Text typed on a phone, for the screen: curly quotes, dashes and the ellipsis become plain ones, line breaks are kept
// when `lines`, and what the fonts lack (emoji, other scripts) becomes "?". Cut to `size`, never inside a character.
void agent_screen_text(const char *in, char *out, size_t size, bool lines);
// "<a> <b>" of decimal numbers and nothing else.
bool agent_two_numbers(const char *s, uint32_t *a, uint32_t *b);
