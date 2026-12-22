// Host tests for the camera for assistants: the request (agent_req.c), who may look and when (look_rules.c), and the
// exposure and white balance (camera_ae.c).
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "camera_ae.h"
#include "look_rules.h"

extern int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define S(n) ((int64_t)((n) * LOOK_S))

static agent_look_t r;
static const char *parse(const char *json, bool watch) { return agent_look_parse(json, strlen(json), watch, &r); }
static bool bad(const char *json, bool watch, const char *want) { const char *w = parse(json, watch); return w && !strcmp(w, want) && !r.text[0]; }

static void test_request(void) {
    CHECK(!parse("{\"from\":\"Claude\",\"text\":\"The label?\",\"expires\":30,\"client\":\"0badcafe\"}", false));
    CHECK(!strcmp(r.from, "Claude") && r.expires == 30 && r.client == 0x0badcafe && !r.minutes);
    CHECK(!parse("{\"text\":\"x\"}", false) && r.expires == 120 && !r.client && !strcmp(r.from, "An agent"));
    CHECK(!parse("{\"text\":\"x\",\"minutes\":30,\"every\":2}", true) && r.minutes == 30 && r.every == 2);
    CHECK(bad("{\"text\":\"x\",\"minutes\":31,\"every\":2}", true, "bad-minutes") && bad("{\"text\":\"x\",\"every\":2}", true, "bad-minutes"));
    CHECK(bad("{\"text\":\"x\",\"minutes\":0,\"every\":2}", true, "bad-minutes") && bad("{\"text\":\"x\",\"minutes\":1.5,\"every\":2}", true, "bad-minutes"));
    CHECK(bad("{\"text\":\"x\",\"minutes\":5,\"every\":1}", true, "bad-every") && bad("{\"text\":\"x\",\"minutes\":5,\"every\":\"9\"}", true, "bad-every"));
    CHECK(bad("{}", false, "no-text") && bad("{\"text\":\" \"}", false, "no-text") && bad("[]", false, "bad-json") && bad("{", false, "bad-json"));
    CHECK(bad("{\"text\":\"a\\nb\"}", false, "bad-text") && bad("{\"text\":\"x\",\"client\":\"xyz\"}", false, "bad-client"));
    CHECK(bad("{\"text\":\"x\",\"expires\":-1}", false, "bad-expires"));
}

static look_t l;
static const char *request(bool watch, int64_t now) {
    parse("{\"from\":\"Claude\",\"text\":\"x\",\"expires\":60,\"client\":\"1\",\"minutes\":2,\"every\":5}", true);
    return look_request(&l, watch, &r, "aaaa", 7, now);
}
static bool act(look_act_t a, int64_t now) { return look_act(&l, 7, a, false, now); }

static void test_one(void) {
    memset(&l, 0, sizeof(l));
    CHECK(!look_wants_camera(&l) && !look_active(&l) && !request(false, S(100)) && l.state == LOOK_ASKING);
    CHECK(!look_wants_camera(&l) && look_busy(&l) && look_left(&l, S(100)) == 60);
    CHECK(!strcmp(request(false, S(101)), "busy"));
    CHECK(!look_act(&l, 7, LOOK_ALLOW, true, S(110)) && !act(LOOK_ALLOW, S(100.5)) && !look_act(&l, 8, LOOK_ALLOW, false, S(110)));
    CHECK(!act(LOOK_TAKE, S(110)) && !act(LOOK_SEND, S(110)) && l.state == LOOK_ASKING);
    CHECK(act(LOOK_ALLOW, S(110)) && l.state == LOOK_LIVE && look_wants_camera(&l) && !look_due(&l, S(110)));
    CHECK(!look_may_fetch(&l, 7, "aaaa") && !act(LOOK_SEND, S(115)));
    CHECK(!look_act(&l, 7, LOOK_COUNT3, true, S(111)) && act(LOOK_COUNT3, S(111)) && look_left(&l, S(111)) == 3);
    look_tick(&l, S(113.9), true); CHECK(l.state == LOOK_COUNTDOWN && !look_due(&l, S(113.9)));
    look_tick(&l, S(114), true); CHECK(l.state == LOOK_TAKING && look_due(&l, S(114)));
    look_taken(&l, true, S(114.2)); CHECK(l.state == LOOK_REVIEW && !look_wants_camera(&l) && !look_may_fetch(&l, 7, "aaaa"));
    CHECK(act(LOOK_AGAIN, S(115)) && l.state == LOOK_LIVE && act(LOOK_TAKE, S(116)));
    look_taken(&l, true, S(116.2));
    CHECK(!look_act(&l, 7, LOOK_SEND, true, S(118)) && !act(LOOK_SEND, S(116.4)) && !look_may_fetch(&l, 7, "aaaa"));
    CHECK(act(LOOK_SEND, S(118)) && look_may_fetch(&l, 7, "aaaa") && !look_may_fetch(&l, 7, "bbbb") && !look_may_fetch(&l, 6, "aaaa"));
    CHECK(!look_done(&l, 7, "bbbb", true, S(119)) && look_done(&l, 7, "aaaa", true, S(119)) && l.state == LOOK_FETCHED && l.pictures == 1);
    CHECK(!look_may_fetch(&l, 7, "aaaa") && look_on_screen(&l, S(121)) && !look_on_screen(&l, S(122.1)));

    CHECK(!request(false, S(200)) && act(LOOK_REFUSE, S(200)) && l.state == LOOK_REFUSED);   // at once: no is never too early
    CHECK(!strcmp(request(false, S(229)), "refused-recently") && !strcmp(request(true, S(229)), "refused-recently") && !request(false, S(231)));
    look_tick(&l, S(291), true); CHECK(l.state == LOOK_ASKING);
    look_tick(&l, S(292), true); CHECK(l.state == LOOK_EXPIRED && !act(LOOK_ALLOW, S(293)));
    CHECK(!request(false, S(300)) && look_done(&l, 7, "aaaa", false, S(301)) && l.state == LOOK_CANCELLED);
    CHECK(!request(false, S(300)) && !look_done(&l, 7, "aaaa", true, S(301)));   // nothing to drop yet
    look_tick(&l, S(302), false); CHECK(l.state == LOOK_GONE);
    CHECK(!request(false, S(400)) && act(LOOK_ALLOW, S(402)));
    look_tick(&l, S(583), true); CHECK(l.state == LOOK_EXPIRED);                 // nobody took a picture
    CHECK(!request(false, S(600)) && act(LOOK_ALLOW, S(602)) && act(LOOK_TAKE, S(603)));
    look_taken(&l, false, S(604)); CHECK(l.state == LOOK_FAILED);
    CHECK(!request(false, S(700)) && act(LOOK_ALLOW, S(702)) && look_act(&l, 7, LOOK_END, true, S(702)) && l.state == LOOK_CANCELLED);
}

static void test_watch(void) {
    memset(&l, 0, sizeof(l));
    CHECK(!request(true, S(10)) && !look_due(&l, S(11)) && act(LOOK_ALLOW, S(12)) && l.state == LOOK_WATCHING);
    CHECK(look_due(&l, S(12)) && look_wants_camera(&l) && !look_busy(&l) && !strcmp(request(false, S(13)), "busy"));
    look_taken(&l, true, S(13)); CHECK(l.state == LOOK_WATCHING && !look_due(&l, S(17.9)) && look_due(&l, S(18)));
    CHECK(look_may_fetch(&l, 7, "aaaa") && !look_may_fetch(&l, 7, "") && !act(LOOK_TAKE, S(18)));
    CHECK(act(LOOK_HIDE, S(20)) && !look_due(&l, S(60)) && !look_wants_camera(&l) && !look_on_screen(&l, S(20)));
    look_unhide(&l); CHECK(look_due(&l, S(60)) && look_left(&l, S(60)) == 72);   // a pause does not make it longer
    look_tick(&l, S(131), true); CHECK(l.state == LOOK_WATCHING);
    look_tick(&l, S(132), true); CHECK(l.state == LOOK_STOPPED && !look_wants_camera(&l) && !look_may_fetch(&l, 7, "aaaa"));
    CHECK(!request(true, S(200)) && act(LOOK_ALLOW, S(202)) && look_act(&l, 7, LOOK_END, true, S(202)) && l.state == LOOK_STOPPED);
    CHECK(!request(true, S(210)) && act(LOOK_ALLOW, S(212)));
    look_tick(&l, S(213), false); CHECK(l.state == LOOK_GONE);
    CHECK(!request(true, S(220)) && act(LOOK_ALLOW, S(222)) && look_done(&l, 7, "aaaa", false, S(223)) && l.state == LOOK_STOPPED);
}

static void test_show(void) {
    memset(&l, 0, sizeof(l));
    CHECK(look_show(&l, 7, S(5)) && l.state == LOOK_LIVE && !look_show(&l, 8, S(6)) && !strcmp(request(false, S(6)), "busy"));
    CHECK(act(LOOK_TAKE, S(7))); look_taken(&l, true, S(8));
    CHECK(!look_may_fetch(&l, 7, "bbbb") && act(LOOK_SEND, S(9)) && look_may_fetch(&l, 7, "bbbb") && !look_busy(&l));
    CHECK(!strcmp(request(false, S(10)), "picture-waits") && !look_done(&l, 7, "bbbb", true, S(10)));   // before it fetched
    look_tick(&l, S(11), false); CHECK(l.state == LOOK_SENT);   // it need not stay connected
    look_fetching(&l, "bbbb"); CHECK(!look_may_fetch(&l, 7, "cccc") && look_may_fetch(&l, 7, "bbbb"));
    CHECK(act(LOOK_HIDE, S(12)) && !look_on_screen(&l, S(12)) && look_done(&l, 7, "bbbb", true, S(13)) && look_on_screen(&l, S(20)));
    CHECK(look_show(&l, 7, S(100)) && act(LOOK_TAKE, S(101))); look_taken(&l, true, S(102)); act(LOOK_SEND, S(103));
    look_tick(&l, S(402), false); CHECK(l.state == LOOK_SENT);
    look_tick(&l, S(404), false); CHECK(l.state == LOOK_EXPIRED);
}

// A made-up camera: a scene of one colour under a coloured light, through the same matrix and curves.
static uint16_t *shot(const ae_t *a, float brightness, const float light[3]) {
    static uint16_t px[128 * 72];
    int lines;
    float gain, m[3][3], v[3];
    ae_split(a, &lines, &gain);
    ae_matrix(a, m);
    for (int i = 0; i < 128 * 72; i++) {
        float grey = brightness * lines * gain * (0.4f + 1.2f * (i % 128) / 128), out[3] = {0};
        for (int c = 0; c < 3; c++) v[c] = fminf(1, grey * light[c]);
        for (int c = 0; c < 3; c++) {
            for (int k = 0; k < 3; k++) out[c] += m[c][k] * v[k];
            out[c] = powf(fminf(1, fmaxf(0, out[c])), 1 / 2.2f);
        }
        px[i] = (int)(out[0] * 31) << 11 | (int)(out[1] * 63) << 5 | (int)(out[2] * 31);
    }
    return px;
}

static void test_light(void) {
    static const float lights[][3] = {{0.6f, 1, 0.55f}, {0.8f, 1, 0.4f}, {0.45f, 1, 0.8f}};
    static const float scenes[] = {4e-6f, 4e-5f, 4e-4f, 4e-3f};   // a dim room to a window
    for (int hz = 50; hz <= 60; hz += 10) for (int i = 0; i < 3; i++) for (int k = 0; k < 4; k++) {
        ae_t a;
        ae_stats_t s;
        int n = 0, lines;
        float gain;
        ae_start(&a, hz);
        for (; n < 30 && !ae_settled(&a); n++) { ae_measure(shot(&a, scenes[k], lights[i]), 128, 72, &s); ae_step(&a, &s); }
        CHECK(n < 12);                                             // under 3 s
        for (n = 0; n < 10; n++) { ae_measure(shot(&a, scenes[k], lights[i]), 128, 72, &s); ae_step(&a, &s); }
        CHECK(ae_settled(&a) && s.mean > 0.11f && s.mean < 0.24f);
        CHECK(fabsf(s.r / s.g - 1) < 0.1f && fabsf(s.b / s.g - 1) < 0.1f);
        ae_split(&a, &lines, &gain);
        float periods = lines * AE_LINE_S * 2 * hz;
        CHECK(lines >= 4 && lines <= AE_VTS - 18 && gain >= 1 && gain <= AE_GAIN_MAX);
        CHECK(periods < 1 || fabsf(periods - roundf(periods)) < 0.01f);   // no bands from the lamps
    }
    ae_t a;
    ae_stats_t dark = {0};
    ae_start(&a, 60);
    for (int i = 0; i < 40; i++) ae_step(&a, &dark);               // a covered lens: the limits hold
    int lines; float gain, m[3][3];
    ae_split(&a, &lines, &gain);
    CHECK(lines <= AE_VTS - 18 && gain > 15 && gain <= AE_GAIN_MAX && a.wr == 1.6f);
    for (a.wr = 1; a.wr <= 3.5f; a.wr += 0.5f) for (a.wb = 1; a.wb <= 3.5f; a.wb += 0.5f) {
        ae_matrix(&a, m);
        for (int i = 0; i < 3; i++) {
            uint8_t x[AE_CURVE], y[AE_CURVE];
            CHECK(m[i][0] + m[i][1] + m[i][2] > (a.wr <= 2.5f && a.wb <= 2.5f ? 0.8f : 0.6f) && fabsf(m[i][i]) < 4);   // what is white beyond measure stays white
            ae_curve(m[i], x, y);
            int before = 0;
            for (int k = 0; k < AE_CURVE; k++) {   // steps of a power of two, as the image processor wants them
                int step = (k == AE_CURVE - 1 ? 256 : x[k]) - before;
                CHECK(step > 0 && !(step & (step - 1)) && (!k || y[k] >= y[k - 1]));
                before = x[k];
            }
            CHECK(y[0] == 0 && y[AE_CURVE - 1] == 255);
        }
    }
}

void test_look(void) { test_request(); test_one(); test_watch(); test_show(); test_light(); }
