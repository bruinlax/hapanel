// Host unit tests for the pure parts: sign-in URLs and parsing (oauth.c), Home Assistant messages (ha_msg.c) and the
// WAV reader / resampler (wav.c). Run with test/host/run.sh.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "oauth.h"
#include "ha_msg.h"
#include "wav.h"
#include "wifilist.h"
#include "vad.h"
#include "ai_msg.h"
#include "cJSON.h"

int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_STR(a, b) do { checks++; if (strcmp((a), (b))) { failures++; printf("FAIL %s:%d: \"%s\" != \"%s\"\n", __FILE__, __LINE__, (a), (b)); } } while (0)

static void test_url(void) {
    char out[512];
    CHECK(url_encode("http://192.168.1.50/", out, sizeof(out)));
    CHECK_STR(out, "http%3A%2F%2F192.168.1.50%2F");
    CHECK(url_encode("a b~c", out, sizeof(out)));
    CHECK_STR(out, "a%20b~c");
    CHECK(!url_encode("abcdef", out, 6));
    CHECK(url_decode("a%20b+c%2f", 10, out, sizeof(out)));
    CHECK_STR(out, "a b c/");
    CHECK(!url_decode("bad%2", 5, out, sizeof(out)));
    CHECK(!url_decode("nul%00", 6, out, sizeof(out)));
    CHECK(!url_decode("x%zz", 4, out, sizeof(out)));
    CHECK(query_param("code=abc123&state=s%201", "state", out, sizeof(out)));
    CHECK_STR(out, "s 1");
    CHECK(query_param("code=abc123&state=s%201", "code", out, sizeof(out)));
    CHECK_STR(out, "abc123");
    CHECK(!query_param("xcode=1", "code", out, sizeof(out)));
    CHECK(query_param("url=http%3A%2F%2Fha.local%3A8123", "url", out, sizeof(out)));
    CHECK_STR(out, "http://ha.local:8123");

    CHECK(ha_url_normalize("  homeassistant.local:8123/ ", out, sizeof(out)));
    CHECK_STR(out, "http://homeassistant.local:8123");
    CHECK(ha_url_normalize("https://ha.example.com", out, sizeof(out)));
    CHECK_STR(out, "https://ha.example.com");
    CHECK(ha_url_normalize("http://10.0.0.2:8123/proxy", out, sizeof(out)));
    CHECK_STR(out, "http://10.0.0.2:8123/proxy");
    CHECK(!ha_url_normalize("ftp://x", out, sizeof(out)));
    CHECK(!ha_url_normalize("http://user:pw@host", out, sizeof(out)));
    CHECK(!ha_url_normalize("http://host?x=1", out, sizeof(out)));
    CHECK(!ha_url_normalize("http://", out, sizeof(out)));
    CHECK(!ha_url_normalize("", out, sizeof(out)));
    CHECK(!ha_url_normalize("http://a b", out, sizeof(out)));
    CHECK(!ha_url_normalize("http://x\"><script>", out, sizeof(out)));

    CHECK(ha_ws_url("http://ha.local:8123", out, sizeof(out)));
    CHECK_STR(out, "ws://ha.local:8123/api/websocket");
    CHECK(ha_ws_url("https://ha.example.com", out, sizeof(out)));
    CHECK_STR(out, "wss://ha.example.com/api/websocket");
    CHECK(url_join("http://ha.local:8123", "/api/tts_proxy/x.wav", out, sizeof(out)));
    CHECK_STR(out, "http://ha.local:8123/api/tts_proxy/x.wav");
    CHECK(url_join("http://ha.local:8123/sub", "/api/x", out, sizeof(out)));
    CHECK_STR(out, "http://ha.local:8123/api/x");
    CHECK(url_join("http://ha.local:8123", "https://cdn.example/x.wav", out, sizeof(out)));
    CHECK_STR(out, "https://cdn.example/x.wav");
    CHECK(!url_join("http://ha.local:8123", "relative.wav", out, sizeof(out)));
    CHECK(url_same_origin("http://ha.local:8123", "http://ha.local:8123/api/x"));
    CHECK(!url_same_origin("http://ha.local:8123", "http://ha.local:81234/api/x"));
    CHECK(!url_same_origin("http://ha.local:8123", "http://evil.example/http://ha.local:8123"));

    CHECK(oauth_authorize_url("http://ha.local:8123", "http://192.168.1.50/", "http://192.168.1.50/auth/callback", "abc",
                              out, sizeof(out)));
    CHECK_STR(out, "http://ha.local:8123/auth/authorize?response_type=code&client_id=http%3A%2F%2F192.168.1.50%2F"
                   "&redirect_uri=http%3A%2F%2F192.168.1.50%2Fauth%2Fcallback&state=abc");
    CHECK(oauth_code_body("c0de", "http://192.168.1.50/", out, sizeof(out)));
    CHECK_STR(out, "grant_type=authorization_code&code=c0de&client_id=http%3A%2F%2F192.168.1.50%2F");
    CHECK(oauth_refresh_body("r+t", "http://d/", out, sizeof(out)));
    CHECK_STR(out, "grant_type=refresh_token&refresh_token=r%2Bt&client_id=http%3A%2F%2Fd%2F");
}

static void test_msg(void) {
    ha_msg_t m;
    const char *t;
    t = "{\"type\":\"auth_required\",\"ha_version\":\"2026.6.2\"}";
    CHECK(ha_msg_parse(t, strlen(t), &m) && m.type == HA_MSG_AUTH_REQUIRED); ha_msg_free(&m);
    t = "{\"type\":\"auth_invalid\",\"message\":\"Invalid access token\"}";
    CHECK(ha_msg_parse(t, strlen(t), &m) && m.type == HA_MSG_AUTH_INVALID);
    CHECK_STR(m.error_message, "Invalid access token"); ha_msg_free(&m);
    t = "{\"id\":7,\"type\":\"result\",\"success\":false,\"error\":{\"code\":\"pipeline-not-found\",\"message\":\"nope\"}}";
    CHECK(ha_msg_parse(t, strlen(t), &m) && m.type == HA_MSG_RESULT && m.id == 7 && !m.success);
    CHECK_STR(m.error_code, "pipeline-not-found"); ha_msg_free(&m);
    t = "{\"id\":3,\"type\":\"pong\"}";
    CHECK(ha_msg_parse(t, strlen(t), &m) && m.type == HA_MSG_PONG && m.id == 3); ha_msg_free(&m);
    CHECK(!ha_msg_parse("[1,2]", 5, &m));
    CHECK(!ha_msg_parse("{bad", 4, &m));

    char *s = ha_msg_auth("tok");
    CHECK_STR(s, "{\"type\":\"auth\",\"access_token\":\"tok\"}"); free(s);
    s = ha_msg_assist_run(5, "stt", "intent", 16000, NULL, NULL, "conv1");
    CHECK_STR(s, "{\"id\":5,\"type\":\"assist_pipeline/run\",\"start_stage\":\"stt\",\"end_stage\":\"intent\","
                 "\"input\":{\"sample_rate\":16000},\"conversation_id\":\"conv1\"}"); free(s);
    s = ha_msg_assist_run(6, "intent", "tts", 0, "hi \"there\"", "p1", "");
    CHECK_STR(s, "{\"id\":6,\"type\":\"assist_pipeline/run\",\"start_stage\":\"intent\",\"end_stage\":\"tts\","
                 "\"input\":{\"text\":\"hi \\\"there\\\"\"},\"pipeline\":\"p1\"}"); free(s);

    // Events as Home Assistant sends them (assist_pipeline, 2026.x).
    assist_event_t e;
    t = "{\"id\":5,\"type\":\"event\",\"event\":{\"type\":\"run-start\",\"data\":{\"pipeline\":\"01j\",\"language\":\"en\","
        "\"conversation_id\":\"01k\",\"runner_data\":{\"stt_binary_handler_id\":1,\"timeout\":300}},\"timestamp\":\"x\"}}";
    CHECK(ha_msg_parse(t, strlen(t), &m) && m.type == HA_MSG_EVENT && m.id == 5);
    CHECK(ha_assist_event(m.event, &e) && e.kind == AE_RUN_START && e.stt_handler == 1);
    CHECK_STR(e.conversation_id, "01k"); ha_msg_free(&m);
    t = "{\"id\":5,\"type\":\"event\",\"event\":{\"type\":\"stt-end\",\"data\":{\"stt_output\":{\"text\":\" What time is it?\\n\"}}}}";
    CHECK(ha_msg_parse(t, strlen(t), &m) && ha_assist_event(m.event, &e) && e.kind == AE_STT_END);
    CHECK_STR(e.text, "What time is it?"); ha_msg_free(&m);
    t = "{\"id\":5,\"type\":\"event\",\"event\":{\"type\":\"intent-end\",\"data\":{\"processed_locally\":true,\"intent_output\":"
        "{\"response\":{\"speech\":{\"plain\":{\"speech\":\"It is 3:05 PM\",\"extra_data\":null}},\"card\":{},\"language\":\"en\","
        "\"response_type\":\"action_done\",\"data\":{}},\"conversation_id\":\"01k\",\"continue_conversation\":false}}}}";
    CHECK(ha_msg_parse(t, strlen(t), &m) && ha_assist_event(m.event, &e) && e.kind == AE_INTENT_END);
    CHECK_STR(e.text, "It is 3:05 PM"); CHECK(!e.continue_conversation); ha_msg_free(&m);
    t = "{\"id\":5,\"type\":\"event\",\"event\":{\"type\":\"tts-end\",\"data\":{\"tts_output\":{\"media_id\":\"m\",\"token\":\"t\","
        "\"url\":\"/api/tts_proxy/t.mp3\",\"mime_type\":\"audio/mpeg\"}}}}";
    CHECK(ha_msg_parse(t, strlen(t), &m) && ha_assist_event(m.event, &e) && e.kind == AE_TTS_END);
    CHECK_STR(e.url, "/api/tts_proxy/t.mp3"); CHECK_STR(e.mime, "audio/mpeg"); ha_msg_free(&m);
    t = "{\"id\":5,\"type\":\"event\",\"event\":{\"type\":\"error\",\"data\":{\"code\":\"stt-no-text-recognized\",\"message\":\"No text\"}}}";
    CHECK(ha_msg_parse(t, strlen(t), &m) && ha_assist_event(m.event, &e) && e.kind == AE_ERROR);
    CHECK_STR(e.code, "stt-no-text-recognized"); ha_msg_free(&m);
    // A pipeline with no speech-to-text: Home Assistant refuses the run in its result message.
    t = "{\"id\":6,\"type\":\"result\",\"success\":false,\"error\":{\"code\":\"stt-provider-missing\","
        "\"message\":\"No speech-to-text provider for: None\"}}";
    CHECK(ha_msg_parse(t, strlen(t), &m) && !m.success);
    CHECK_STR(ha_voice_error_words(m.error_code, m.error_message), "Home Assistant has no speech-to-text set up");
    ha_msg_free(&m);
    CHECK_STR(ha_voice_error_words("stt-no-text-recognized", "No text recognized"), "Did not catch that");
    CHECK_STR(ha_voice_error_words("validation-error", "the pipeline does not support speech-to-text"),
              "Home Assistant has no speech-to-text set up");
    CHECK_STR(ha_voice_error_words("validation-error", "something else"), "something else");
    CHECK_STR(ha_voice_error_words("pipeline-not-found", "x"), "Home Assistant has no voice assistant set up");
    CHECK_STR(ha_voice_error_words("something-new", "Something new happened"), "Something new happened");
    CHECK_STR(ha_voice_error_words("something-new", ""), "something-new");
    CHECK_STR(ha_voice_error_words("", NULL), "Voice failed");
    t = "{\"id\":5,\"type\":\"event\",\"event\":{\"type\":\"run-end\",\"data\":null}}";
    CHECK(ha_msg_parse(t, strlen(t), &m) && ha_assist_event(m.event, &e) && e.kind == AE_RUN_END); ha_msg_free(&m);
    t = "{\"id\":5,\"type\":\"event\",\"event\":{\"type\":\"wake_word-start\",\"data\":{}}}";
    CHECK(ha_msg_parse(t, strlen(t), &m) && ha_assist_event(m.event, &e) && e.kind == AE_OTHER); ha_msg_free(&m);

    t = "{\"id\":9,\"type\":\"result\",\"success\":true,\"result\":{\"id\":\"01p\",\"stt_engine\":\"stt.faster_whisper\","
        "\"tts_engine\":\"tts.piper\",\"tts_language\":\"en_US\",\"tts_voice\":null}}";
    ha_pipeline_t p;
    CHECK(ha_msg_parse(t, strlen(t), &m) && ha_pipeline_parse(m.result, &p));
    CHECK_STR(p.tts_engine, "tts.piper"); CHECK_STR(p.tts_language, "en_US"); CHECK_STR(p.tts_voice, ""); CHECK(p.has_stt);
    ha_msg_free(&m);
    s = ha_tts_get_url_body(&p, "Hello");
    CHECK_STR(s, "{\"engine_id\":\"tts.piper\",\"message\":\"Hello\",\"language\":\"en_US\",\"options\":{\"preferred_format\":"
                 "\"wav\",\"preferred_sample_rate\":16000,\"preferred_sample_channels\":1,\"preferred_sample_bytes\":2}}");
    free(s);
    char path[128];
    CHECK(ha_tts_get_url_parse("{\"url\":\"http://h:8123/api/tts_proxy/a.wav\",\"path\":\"/api/tts_proxy/a.wav\"}", path, sizeof(path)));
    CHECK_STR(path, "/api/tts_proxy/a.wav");

    oauth_token_t tok;
    CHECK(oauth_parse_token("{\"access_token\":\"AT\",\"token_type\":\"Bearer\",\"refresh_token\":\"RT\",\"expires_in\":1800}", &tok));
    CHECK_STR(tok.access_token, "AT"); CHECK_STR(tok.refresh_token, "RT"); CHECK(tok.expires_in == 1800);
    CHECK(!oauth_parse_token("{\"error\":\"invalid_grant\",\"error_description\":\"Invalid code\"}", &tok));
    CHECK_STR(tok.error, "invalid_grant");
    CHECK(!oauth_parse_token("not json", &tok));
}

static size_t make_wav(uint8_t *buf, int rate, int channels, int frames, bool extra_chunk, uint32_t data_size_field) {
    size_t n = 0;
    #define PUT(p, l) do { memcpy(buf + n, p, l); n += l; } while (0)
    #define U32(v) do { uint32_t x = (v); PUT(&x, 4); } while (0)
    #define U16(v) do { uint16_t x = (v); PUT(&x, 2); } while (0)
    PUT("RIFF", 4); U32(0); PUT("WAVE", 4);
    if (extra_chunk) { PUT("LIST", 4); U32(5); PUT("abcde", 5); buf[n++] = 0; }
    PUT("fmt ", 4); U32(16); U16(1); U16(channels); U32(rate); U32(rate * channels * 2); U16(channels * 2); U16(16);
    PUT("data", 4); U32(data_size_field == 1 ? (uint32_t)(frames * channels * 2) : data_size_field);
    for (int i = 0; i < frames; i++)
        for (int c = 0; c < channels; c++) { int16_t v = (int16_t)(i * 10 + c * 4); PUT(&v, 2); }
    return n;
}

static void test_wav(void) {
    static uint8_t buf[200000];
    static int16_t mono[100000];
    // Whole file at once, mono 16 kHz.
    size_t len = make_wav(buf, 16000, 1, 1000, false, 1);
    wav_reader_t w; wav_init(&w);
    size_t n = wav_feed(&w, buf, len, mono, len / 2 + 4);
    CHECK(n == 1000 && w.stage == WAV_DONE && w.rate == 16000 && w.channels == 1);
    CHECK(mono[0] == 0 && mono[999] == 9990);
    // Byte by byte, stereo with an extra chunk: channels averaged, same result whatever the chunking.
    len = make_wav(buf, 22050, 2, 500, true, 1);
    wav_init(&w);
    size_t total = 0;
    for (size_t i = 0; i < len; i++) total += wav_feed(&w, buf + i, 1, mono + total, 4);
    CHECK(total == 500 && w.stage == WAV_DONE && w.rate == 22050 && w.channels == 2);
    CHECK(mono[10] == (int16_t)((100 + 104) / 2));
    // Streamed WAV with an unknown length (0xFFFFFFFF): stays in DATA until the stream ends.
    len = make_wav(buf, 16000, 1, 300, false, 0xFFFFFFFFu);
    wav_init(&w);
    n = wav_feed(&w, buf, len, mono, len);
    CHECK(n == 300 && w.stage == WAV_DATA);
    // Not a WAV, and not PCM-16.
    wav_init(&w);
    n = wav_feed(&w, (const uint8_t *)"ID3\x04\x00\x00\x00\x00\x00\x00\x00\x00", 12, mono, 10);
    CHECK(n == 0 && w.stage == WAV_ERROR);
    len = make_wav(buf, 16000, 1, 10, false, 1);
    buf[34] = 8;   // bits per sample
    wav_init(&w); wav_feed(&w, buf, len, mono, 100);
    CHECK(w.stage == WAV_ERROR && !strcmp(w.error, "not 16-bit"));

    // Resampler: 22050 -> 16000 keeps duration and the shape of a tone, across block boundaries.
    resampler_t r; resampler_init(&r, 22050, 16000);
    static int16_t in[22050], out[20000];
    for (int i = 0; i < 22050; i++) in[i] = (int16_t)(10000 * sin(2 * M_PI * 440 * i / 22050.0));
    size_t got = 0;
    for (int off = 0; off < 22050; off += 1000) {
        int k = 22050 - off < 1000 ? 22050 - off : 1000;
        got += resampler_run(&r, in + off, k, out + got, resampler_max_out(&r, k));
    }
    CHECK(got >= 15995 && got <= 16001);
    double err = 0;
    for (size_t i = 100; i < got - 100; i++) {
        double want = 10000 * sin(2 * M_PI * 440 * i / 16000.0);
        err = fmax(err, fabs(out[i] - want));
    }
    CHECK(err < 200);   // linear interpolation error at 440 Hz
    resampler_init(&r, 16000, 16000);
    CHECK(resampler_run(&r, in, 100, out, 100) == 100 && out[50] == in[50]);
}

static void test_wifilist(void) {
    wl_list_t l; wl_init(&l);
    CHECK(wl_valid(&l) && l.count == 0 && wl_find(&l, "a") == -1);
    wl_remember(&l, "home", "password1");
    wl_remember(&l, "cabin", "password2");
    CHECK(l.count == 2 && !strcmp(l.net[0].ssid, "cabin") && wl_find(&l, "home") == 1);
    wl_remember(&l, "home", "newpassword");          // used again: moves to the front, password updated
    CHECK(l.count == 2 && !strcmp(l.net[0].ssid, "home") && !strcmp(l.net[0].pass, "newpassword"));
    char name[16];
    for (int i = 0; i < 10; i++) { snprintf(name, sizeof(name), "n%d", i); wl_remember(&l, name, ""); }
    CHECK(l.count == WL_MAX && !strcmp(l.net[0].ssid, "n9") && wl_find(&l, "home") == -1);   // oldest dropped
    CHECK(wl_forget(&l, "n5") && l.count == WL_MAX - 1 && wl_find(&l, "n5") == -1 && !wl_forget(&l, "n5"));
    CHECK(wl_valid(&l));
    wl_list_t bad = l; bad.version = 9; CHECK(!wl_valid(&bad));
    bad = l; bad.count = WL_MAX + 1; CHECK(!wl_valid(&bad));
    bad = l; memset(bad.net[0].ssid, 'x', sizeof(bad.net[0].ssid)); CHECK(!wl_valid(&bad));

    wl_init(&l); wl_remember(&l, "home", "password1"); wl_remember(&l, "cabin", "password2");
    wl_seen_t seen[] = {{"neighbour", -40, true}, {"home", -70, true}, {"cabin", -60, true}};
    CHECK(wl_pick(&l, seen, 3) == wl_find(&l, "cabin"));
    CHECK(wl_pick(&l, seen, 1) == -1);

    CHECK(wl_check("home", "") && wl_check("home", "12345678") && !wl_check("home", "1234567"));
    CHECK(!wl_check("", "12345678") && !wl_check("123456789012345678901234567890123", ""));
    char hex[65]; memset(hex, 'a', 64); hex[64] = 0; CHECK(wl_check("home", hex));
    hex[3] = 'z'; CHECK(!wl_check("home", hex));
    CHECK_STR(wl_reason_text(15), "Wrong password"); CHECK_STR(wl_reason_text(201), "Network not found");
    CHECK(wl_bars(-50) == 4 && wl_bars(-60) == 3 && wl_bars(-70) == 2 && wl_bars(-90) == 1);

    wl_seen_t scan[] = {{"b", -80, true}, {"", -30, true}, {"a", -60, false}, {"b", -50, true}, {"c", -70, true}};
    size_t n = wl_tidy(scan, 5);
    CHECK(n == 3 && !strcmp(scan[0].ssid, "b") && scan[0].rssi == -50 && !strcmp(scan[1].ssid, "a") &&
          !strcmp(scan[2].ssid, "c"));
}

static void fill(int16_t *b, size_t n, int amp, int hz) {
    for (size_t i = 0; i < n; i++) b[i] = (int16_t)(amp * sin(2 * M_PI * hz * (double)i / 16000));
}

static void test_vad(void) {
    int16_t b[512];
    vad_t v;
    // quiet room, then speech, then a pause: ends with speech
    vad_init(&v, 16000);
    vad_state_t st = VAD_LISTENING;
    for (int i = 0; i < 15; i++) { fill(b, 512, 40, 200); st = vad_feed(&v, b, 512); }
    CHECK(st == VAD_LISTENING);
    for (int i = 0; i < 40; i++) { fill(b, 512, 6000, 300); st = vad_feed(&v, b, 512); }
    CHECK(st == VAD_SPEECH);
    for (int i = 0; i < 30 && st == VAD_SPEECH; i++) { fill(b, 512, 40, 200); st = vad_feed(&v, b, 512); }
    CHECK(st == VAD_DONE_SPEECH);
    // a short pause inside a sentence does not end it
    vad_init(&v, 16000);
    for (int i = 0; i < 15; i++) { fill(b, 512, 40, 200); vad_feed(&v, b, 512); }
    for (int i = 0; i < 20; i++) { fill(b, 512, 6000, 300); vad_feed(&v, b, 512); }
    for (int i = 0; i < 10; i++) { fill(b, 512, 40, 200); st = vad_feed(&v, b, 512); }   // 320 ms
    CHECK(st == VAD_SPEECH);
    // nothing said: gives up
    vad_init(&v, 16000);
    for (int i = 0; i < 400 && st < VAD_DONE_SPEECH; i++) { fill(b, 512, 40, 200); st = vad_feed(&v, b, 512); }
    CHECK(st == VAD_DONE_SILENT && v.ms <= 6100);
    // a single click is not speech
    vad_init(&v, 16000);
    for (int i = 0; i < 15; i++) { fill(b, 512, 40, 200); vad_feed(&v, b, 512); }
    fill(b, 512, 9000, 300); st = vad_feed(&v, b, 512);
    fill(b, 512, 40, 200); st = vad_feed(&v, b, 512);
    CHECK(st == VAD_LISTENING);
    // talking on and on: cut at the limit
    vad_init(&v, 16000);
    for (int i = 0; i < 15; i++) { fill(b, 512, 40, 200); vad_feed(&v, b, 512); }
    for (int i = 0; i < 500 && st < VAD_DONE_SPEECH; i++) { fill(b, 512, 6000, 300); st = vad_feed(&v, b, 512); }
    CHECK(st == VAD_DONE_LONG && v.ms <= 12100);
}

static void test_ai(void) {
    ai_cfg_t c = {.chat_model = "gpt-audio-1.5", .stt_model = "gpt-transcribe", .voice = "cedar"};
    ai_said_t h[AI_HISTORY];
    int n = 0;
    for (int i = 0; i < 8; i++) { char t[16]; snprintf(t, sizeof(t), "m%d", i); ai_remember(h, &n, i & 1, t); }
    CHECK(n == AI_HISTORY);
    CHECK_STR(h[0].text, "m2");
    CHECK(h[0].assistant == false && h[1].assistant == true);
    char *body = ai_chat_body(&c, h, n, "turn on the \"kitchen\" light", NULL, NULL);
    cJSON *j = cJSON_Parse(body);
    CHECK(j != NULL);
    CHECK_STR(cJSON_GetObjectItem(j, "model")->valuestring, "gpt-audio-1.5");
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetObjectItem(j, "audio"), "format")->valuestring, "wav");
    cJSON *msgs = cJSON_GetObjectItem(j, "messages");
    CHECK(cJSON_GetArraySize(msgs) == 1 + AI_HISTORY + 1);
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetArrayItem(msgs, 0), "role")->valuestring, "system");
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetArrayItem(msgs, 7), "content")->valuestring, "turn on the \"kitchen\" light");
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(j, "tools"), 0), "function"), "name")->valuestring, "home_assistant");
    cJSON_Delete(j); free(body);
    // after a tool call: the call and its result follow the question
    ai_call_t call = {.id = "call_1", .name = "home_assistant", .args = "{\"command\":\"turn on the kitchen light\"}"};
    body = ai_chat_body(&c, h, 0, "q", &call, "Turned on the light");
    j = cJSON_Parse(body);
    msgs = cJSON_GetObjectItem(j, "messages");
    CHECK(cJSON_GetArraySize(msgs) == 4);
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetArrayItem(cJSON_GetObjectItem(cJSON_GetArrayItem(msgs, 2), "tool_calls"), 0), "id")->valuestring, "call_1");
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetArrayItem(msgs, 3), "tool_call_id")->valuestring, "call_1");
    CHECK_STR(cJSON_GetObjectItem(cJSON_GetArrayItem(msgs, 3), "content")->valuestring, "Turned on the light");
    cJSON_Delete(j); free(body);
    // a compatible service with a separate speech model: no audio in the chat request
    ai_cfg_t c2 = c; snprintf(c2.speech_model, sizeof(c2.speech_model), "tts-x");
    body = ai_chat_body(&c2, h, 0, "q", NULL, NULL);
    CHECK(strstr(body, "modalities") == NULL);
    free(body);
    body = ai_speech_body(&c2, "Hello");
    CHECK(strstr(body, "\"response_format\":\"wav\"") && strstr(body, "\"model\":\"tts-x\""));
    free(body);
    // replies
    ai_reply_t r;
    CHECK(ai_chat_parse("{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":null,\"audio\":{\"id\":\"a1\","
                        "\"data\":\"UklGRg==\",\"transcript\":\"It is noon.\"}}}]}", &r));
    CHECK_STR(r.text, "It is noon.");
    CHECK(r.audio_b64 && !strcmp(r.audio_b64, "UklGRg==") && !r.call.id[0]);
    ai_reply_free(&r);
    CHECK(ai_chat_parse("{\"choices\":[{\"message\":{\"content\":null,\"tool_calls\":[{\"id\":\"call_9\",\"type\":\"function\","
                        "\"function\":{\"name\":\"home_assistant\",\"arguments\":\"{\\\"command\\\":\\\"lights off\\\"}\"}}]}}]}", &r));
    CHECK_STR(r.call.id, "call_9");
    char cmd[64];
    CHECK(ai_tool_command(r.call.args, cmd, sizeof(cmd)));
    CHECK_STR(cmd, "lights off");
    CHECK(r.audio_b64 == NULL);
    ai_reply_free(&r);
    CHECK(!ai_chat_parse("{\"error\":{\"message\":\"Incorrect API key provided\",\"type\":\"invalid_request_error\"}}", &r));
    CHECK_STR(r.error, "Incorrect API key provided");
    CHECK(!ai_chat_parse("not json", &r));
    char t[64], e[64];
    CHECK(ai_transcript_parse("{\"text\":\"  What time is it?\\n\"}", t, sizeof(t), e, sizeof(e)));
    CHECK_STR(t, "What time is it?");
    CHECK(!ai_transcript_parse("{\"text\":\"\"}", t, sizeof(t), e, sizeof(e)));
    CHECK(ai_ha_speech("{\"response\":{\"speech\":{\"plain\":{\"speech\":\"Turned on the light\"}}}}", t, sizeof(t)));
    CHECK_STR(t, "Turned on the light");
    // the upload: a WAV inside a multipart body
    int16_t pcm[160]; fill(pcm, 160, 1000, 440);
    char boundary[40]; size_t len;
    uint8_t *mp = ai_multipart("gpt-transcribe", pcm, 160, 16000, boundary, &len);
    CHECK(mp != NULL);
    const char *wav = memmem(mp, len, "RIFF", 4);
    uint32_t rate = 0, size = 0;
    if (wav) { memcpy(&rate, wav + 24, 4); memcpy(&size, wav + 40, 4); }
    CHECK(wav && !memcmp(wav + 8, "WAVEfmt ", 8) && rate == 16000 && size == 320);
    CHECK(!memcmp(wav + 44, pcm, 320));
    char tail[64]; int tn = snprintf(tail, sizeof(tail), "\r\n--%s--\r\n", boundary);
    CHECK(len > (size_t)tn && !memcmp(mp + len - tn, tail, tn));
    CHECK(memmem(mp, len, "name=\"model\"\r\n\r\ngpt-transcribe\r\n", strlen("name=\"model\"\r\n\r\ngpt-transcribe\r\n")) != NULL);
    free(mp);
}

void test_dash(void);
void test_safety(void);
void test_agent(void);
void test_look(void);
void test_photos(void);
void test_wear(void);
void test_lvmem(void);
void test_audio(void);

int main(void) {
    test_dash();
    test_safety();
    test_agent();
    test_look();
    test_photos();
    test_wear();
    test_lvmem();
    test_audio();
    test_vad();
    test_ai();
    test_wifilist();
    test_url();
    test_msg();
    test_wav();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
