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
#define AGENT_ASK_MAX 200        // ask: bytes of the question
#define AGENT_CHOICES_MAX 6
#define AGENT_CHOICE_MAX 40      // ask: bytes of one choice
#define AGENT_ASK_EXPIRES_S 120  // ask: when no time is given
#define AGENT_SEAL_EXTRA 28      // a sealed blob: 12 bytes nonce, the ciphertext, 16 bytes tag

typedef struct {
    char from[AGENT_FROM_MAX + 1];
    char title[AGENT_TITLE_MAX + 1];
    char text[AGENT_TEXT_MAX + 1];
    bool sound;                  // show: play the notification sound chosen on the panel
    bool urgent;                 // show: the mascot turns red instead of amber
    int seconds;                 // listen: the longest recording
    int expires;                 // listen: the prompt closes unanswered after this many seconds; 0: it waits for an answer.
                                 // show: it closes by itself after this many seconds; 0: it stays until dismissed
} agent_req_t;

typedef enum { AGENT_REQ_SHOW, AGENT_REQ_SAY, AGENT_REQ_LISTEN } agent_req_kind_t;

// JSON {"from", "title", "text", "sound", "urgent", "seconds", "expires"} into r. NULL when it is fine, otherwise why not (an ERR word).
// `json` need not end with a zero. Control characters other than a line break are refused.
const char *agent_req_parse(agent_req_kind_t kind, const char *json, size_t len, agent_req_t *r);

typedef struct {
    char from[AGENT_FROM_MAX + 1];
    char text[AGENT_ASK_MAX + 1];
    char choices[AGENT_CHOICES_MAX][AGENT_CHOICE_MAX + 1];
    int count;                   // 2 to AGENT_CHOICES_MAX; 0: no question
    int expires;                 // as for listen
} agent_question_t;
// JSON {"from", "text", "choices": ["...", ...], "expires"} into q; every text is one line. NULL, or an ERR word (q is then empty).
const char *agent_question_parse(const char *json, size_t len, agent_question_t *q);

// A look through the camera: one picture, or a watch of a few minutes with a picture every so often.
#define AGENT_WATCH_MAX_MIN 30
#define AGENT_WATCH_EVERY_MIN_S 2
typedef struct {
    char from[AGENT_FROM_MAX + 1];
    char text[AGENT_ASK_MAX + 1];   // why, one line
    int expires;                 // as for a question
    int minutes, every;          // watch: the longest it lasts, and the seconds between pictures; 0 for one picture
    uint32_t client;             // the program that asks, as in AGENT HERE ("client": its 8 hex digits); 0: not given
} agent_look_t;
// JSON {"from", "text", "expires", "client"} and for a watch {"minutes", "every"} into l. NULL, or an ERR word (l is then empty).
const char *agent_look_parse(const char *json, size_t len, bool watch, agent_look_t *l);

// Text typed on a phone, for the screen: curly quotes, dashes and the ellipsis become plain ones, line breaks are kept
// when `lines`, and what the fonts lack (emoji, other scripts) becomes "?". Cut to `size`, never inside a character.
void agent_screen_text(const char *in, char *out, size_t size, bool lines);
// "<a> <b>" of decimal numbers and nothing else.
bool agent_two_numbers(const char *s, uint32_t *a, uint32_t *b);
