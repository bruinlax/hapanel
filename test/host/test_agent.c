// Host tests for what an agent may ask of the panel (agent_req.c) and the longer pause its recordings allow (vad.c).
#include "timezone.h"
#include <stdlib.h>
#include <time.h>
#include <stdio.h>
#include <string.h>
#include "agent_req.h"
#include "vad.h"

extern int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static agent_req_t r;
static const char *parse(agent_req_kind_t k, const char *json) { return agent_req_parse(k, json, strlen(json), &r); }
static bool refused(agent_req_kind_t k, const char *json, const char *want) { const char *w = parse(k, json); return w && !strcmp(w, want); }

static agent_question_t q;
static const char *question(const char *json) { return agent_question_parse(json, strlen(json), &q); }
static bool no_question(const char *json, const char *want) { const char *w = question(json); return w && !strcmp(w, want) && !q.count && !q.text[0]; }

static void test_question(void) {   // AGENT ASK
    CHECK(!question("{\"from\":\"Claude\",\"text\":\"Lunch?\",\"choices\":[\"Pizza\",\"Salad\",\"Skip it\"],\"expires\":0}"));
    CHECK(q.count == 3 && !strcmp(q.choices[0], "Pizza") && !strcmp(q.choices[2], "Skip it") && !q.expires && !strcmp(q.from, "Claude"));
    CHECK(!question("{\"text\":\"x\",\"choices\":[\"1\",\"2\",\"3\",\"4\",\"5\",\"6\"]}") && q.count == 6 && q.expires == AGENT_ASK_EXPIRES_S);
    CHECK(!strcmp(q.from, "An agent"));
    static const char *const bad[] = {"[\"1\"]", "[]", "[\"1\",\"2\",\"3\",\"4\",\"5\",\"6\",\"7\"]", "[\"1\",2]", "[\"1\",null]", "[\"1\",\"\"]",
                                      "[\"1\",\"  \"]", "[\"1\",\"a\\nb\"]", "{\"a\":\"1\",\"b\":\"2\"}", "\"12\"", "[[\"1\"],[\"2\"]]"};
    char json[700], big[AGENT_ASK_MAX + 2];
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        snprintf(json, sizeof(json), "{\"text\":\"x\",\"choices\":%s}", bad[i]);
        CHECK(no_question(json, "bad-choices"));
    }
    CHECK(no_question("{\"text\":\"x\"}", "bad-choices"));
    CHECK(no_question("{\"choices\":[\"1\",\"2\"]}", "no-text") && no_question("[]", "bad-json") && no_question("{", "bad-json"));
    CHECK(no_question("{\"text\":\"a\\nb\",\"choices\":[\"1\",\"2\"]}", "bad-text"));
    CHECK(no_question("{\"text\":\"x\",\"choices\":[\"1\",\"2\"],\"expires\":86401}", "bad-expires"));
    CHECK(no_question("{\"text\":\"x\",\"choices\":[\"1\",\"2\"],\"expires\":\"9\"}", "bad-expires"));
    for (int over = 0; over < 2; over++) {   // the longest that fits, and one more
        memset(big, 'W', sizeof(big));
        big[AGENT_ASK_MAX + over] = 0;
        snprintf(json, sizeof(json), "{\"text\":\"%s\",\"choices\":[\"1\",\"2\"]}", big);
        CHECK(over ? no_question(json, "bad-text") : !question(json) && strlen(q.text) == AGENT_ASK_MAX);
        big[AGENT_CHOICE_MAX + over] = 0;
        snprintf(json, sizeof(json), "{\"text\":\"x\",\"choices\":[\"1\",\"%s\"]}", big);
        CHECK(over ? no_question(json, "bad-choices") : !question(json) && strlen(q.choices[1]) == AGENT_CHOICE_MAX);
    }
}

void test_agent(void) {
    CHECK(!parse(AGENT_REQ_SHOW, "{\"from\":\"Claude\",\"title\":\"T\",\"text\":\"# a\\n- b\"}"));
    CHECK(!strcmp(r.from, "Claude") && !strcmp(r.title, "T") && !strcmp(r.text, "# a\n- b"));
    CHECK(!parse(AGENT_REQ_LISTEN, "{}") && r.seconds == AGENT_LISTEN_DEFAULT_S && !strcmp(r.from, "An agent"));
    CHECK(!parse(AGENT_REQ_LISTEN, "{\"seconds\":60}") && r.seconds == 60);
    CHECK(refused(AGENT_REQ_LISTEN, "{\"seconds\":61}", "bad-seconds"));
    CHECK(refused(AGENT_REQ_LISTEN, "{\"seconds\":0}", "bad-seconds"));
    CHECK(refused(AGENT_REQ_LISTEN, "{\"seconds\":\"9\"}", "bad-seconds"));
    CHECK(refused(AGENT_REQ_SHOW, "{}", "no-text"));
    CHECK(refused(AGENT_REQ_SHOW, "[]", "bad-json"));
    CHECK(refused(AGENT_REQ_SHOW, "{\"text\":", "bad-json"));
    CHECK(refused(AGENT_REQ_SHOW, "{\"text\":5}", "bad-text"));
    CHECK(refused(AGENT_REQ_SHOW, "{\"text\":\"a\\u0007\"}", "bad-text"));
    CHECK(refused(AGENT_REQ_LISTEN, "{\"from\":\"Panel\\nPress Allow\"}", "bad-from"));   // one line only
    char big[AGENT_TEXT_MAX + 64];
    int n = snprintf(big, sizeof(big), "{\"text\":\"");
    memset(big + n, 'x', AGENT_TEXT_MAX);
    strcpy(big + n + AGENT_TEXT_MAX, "\"}");
    CHECK(!parse(AGENT_REQ_SHOW, big) && strlen(r.text) == AGENT_TEXT_MAX);
    CHECK(refused(AGENT_REQ_SAY, big, "bad-text"));
    strcpy(big + n + AGENT_TEXT_MAX, "x\"}");
    CHECK(refused(AGENT_REQ_SHOW, big, "bad-text"));

    CHECK(!parse(AGENT_REQ_SHOW, "{\"text\":\"a\",\"expires\":5}") && r.expires == 5);
    CHECK(!parse(AGENT_REQ_SHOW, "{\"text\":\"a\"}") && r.expires == 0);
    CHECK(refused(AGENT_REQ_SHOW, "{\"text\":\"a\",\"expires\":-1}", "bad-expires"));
    CHECK(!parse(AGENT_REQ_LISTEN, "{\"expires\":86400}") && r.expires == 86400);
    CHECK(refused(AGENT_REQ_LISTEN, "{\"expires\":86401}", "bad-expires"));
    test_question();

    uint32_t a, b;
    CHECK(agent_two_numbers("0 4096", &a, &b) && a == 0 && b == 4096);
    CHECK(agent_two_numbers("4294967295 1", &a, &b) && a == UINT32_MAX);
    CHECK(!agent_two_numbers("4294967296 1", &a, &b));
    CHECK(!agent_two_numbers("1", &a, &b) && !agent_two_numbers("1 ", &a, &b) && !agent_two_numbers("-1 2", &a, &b));
    CHECK(!agent_two_numbers("1 2 3", &a, &b) && !agent_two_numbers("", &a, &b));

    int16_t quiet[1600], loud[1600];   // 100 ms
    for (int i = 0; i < 1600; i++) { quiet[i] = i % 2 ? 20 : -20; loud[i] = i % 2 ? 6000 : -6000; }
    vad_t v;
    vad_init(&v, 16000);
    v.end_quiet_ms = 2000; v.max_ms = 60000;
    for (int i = 0; i < 5; i++) vad_feed(&v, quiet, 1600);
    for (int i = 0; i < 200; i++) vad_feed(&v, loud, 1600);   // 20 s: longer than a command
    CHECK(v.state == VAD_SPEECH);
    for (int i = 0; i < 19; i++) vad_feed(&v, quiet, 1600);
    CHECK(v.state == VAD_SPEECH);
    CHECK(vad_feed(&v, quiet, 1600) == VAD_DONE_SPEECH);
    // Talking from the first moment (straight after Allow): still speech, not the room's noise.
    vad_init(&v, 16000);
    for (int i = 0; i < 20; i++) vad_feed(&v, loud, 1600);
    CHECK(v.state == VAD_SPEECH);
    // Speech with short dips between syllables (64 ms loud, 32 ms quiet, in 32 ms blocks) still counts as speech.
    vad_init(&v, 16000);
    for (int i = 0; i < 12; i++) vad_feed(&v, quiet, 512);
    for (int i = 0; i < 12 && v.state == VAD_LISTENING; i++) { vad_feed(&v, loud, 512); vad_feed(&v, loud, 512); vad_feed(&v, quiet, 512); }
    CHECK(v.state == VAD_SPEECH);
    // Short words with pauses ("test, test, test", as recorded on the panel): 160 ms words, 200 ms gaps.
    vad_init(&v, 16000);
    for (int i = 0; i < 12; i++) vad_feed(&v, quiet, 512);
    for (int w = 0; w < 4 && v.state == VAD_LISTENING; w++) { for (int i = 0; i < 5; i++) vad_feed(&v, loud, 512); for (int i = 0; i < 6; i++) vad_feed(&v, quiet, 512); }
    CHECK(v.state == VAD_SPEECH);
    // A click with nothing after it is not speech.
    vad_init(&v, 16000);
    for (int i = 0; i < 12; i++) vad_feed(&v, quiet, 512);
    vad_feed(&v, loud, 512);
    for (int i = 0; i < 20; i++) vad_feed(&v, quiet, 512);
    CHECK(v.state == VAD_LISTENING && v.speech_ms == 0);

    char o[24];
    agent_screen_text("It\xE2\x80\x99s 5\xC2\xB0 \xE2\x80\x94 ok\r\nyes", o, sizeof(o), true);   // as an iPhone types it
    CHECK(!strcmp(o, "It's 5\xC2\xB0 - ok\nyes"));
    agent_screen_text("a\nb\tc\x07", o, sizeof(o), false);
    CHECK(!strcmp(o, "a b c"));
    agent_screen_text("\xF0\x9F\x98\x80!\xC3", o, sizeof(o), true);   // an emoji, and a cut-off character at the end
    CHECK(!strcmp(o, "?!?"));
    agent_screen_text("ab\xC2\xB0", o, 4, true);   // no room for the degree sign: left out whole
    CHECK(!strcmp(o, "ab"));

    CHECK(timezone_find("America/Los_Angeles") >= 0 && timezone_find("US/Pacific") == timezone_find("America/Los_Angeles"));
    CHECK(timezone_find("America/Indiana/Indianapolis") == timezone_find("America/New_York"));
    CHECK(timezone_find("") < 0 && timezone_find(NULL) < 0 && timezone_find("America/Los") < 0 && timezone_find("Mars/Base UTC") < 0);
    static const struct { const char *zone; time_t at; int hour, min; } when[] = {   // from Python's zoneinfo
        {"America/Los_Angeles", 1797883200, 12, 0}, {"America/Los_Angeles", 1783080000, 5, 0}, {"Europe/Berlin", 1783080000, 14, 0},
        {"Asia/Kolkata", 1797883200, 1, 30}, {"Australia/Sydney", 1797883200, 7, 0}, {"America/Sao_Paulo", 1797883200, 17, 0}};
    for (size_t k = 0; k < sizeof(when) / sizeof(when[0]); k++) {
        struct tm tm;
        setenv("TZ", TIMEZONES[timezone_find(when[k].zone)].posix, 1);
        tzset();
        localtime_r(&when[k].at, &tm);
        CHECK(tm.tm_hour == when[k].hour && tm.tm_min == when[k].min);
    }
    setenv("TZ", "UTC0", 1);
    tzset();
}
