#include "stacks.h"
#include "agent.h"
#include "agent_choose.h"
#include "agent_look.h"
#include "assist.h"
#include "agent_keys.h"
#include "photo_api.h"
#include "clock.h"
#include "mqtt_link.h"
#include "audio.h"
#include "privacy.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"
#include <math.h>
#include <stdlib.h>
#include "store.h"
#include "sounds.h"
#include "clock.h"
#include "console.h"
#include "json_depth.h"
#include "mascot_view.h"
#include "player.h"
#include "status.h"
#include "vad.h"
#include "wake.h"
#include <stdio.h>
#include "esp_attr.h"
#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "psa/crypto.h"

#define UPLOAD_MAX (2 * 1024 * 1024)   // a minute of 16 kHz WAV
#define CHUNK_MAX 4096                 // plain bytes in one PUT or GET
#define KEEP_US (120 * 1000000LL)      // a recording nobody fetched is wiped
#define AFTER_DENY_US (30 * 1000000LL) // after Deny, no new prompt for this long
#define PAUSE_MS 2000                  // this much quiet after speech ends a recording
#define FRAME 512

typedef enum { L_NONE, L_ASKING, L_DENIED, L_EXPIRED, L_RECORDING, L_READY, L_SILENT, L_FAILED, L_CANCELLED } listen_t;
static const char *const listen_names[] = {"none", "asking", "denied", "expired", "recording", "ready", "silent", "failed", "cancelled"};
typedef enum { S_IDLE, S_BUSY, S_DONE, S_FAILED } speaker_t;
static const char *const speaker_names[] = {"idle", "busy", "done", "failed"};

enum { JOB_RECORD, JOB_PLAY, JOB_SAY };
typedef struct { int kind; uint8_t *data; size_t len; } job_t;   // data is the job's to free

static SemaphoreHandle_t lock;
static QueueHandle_t jobs;
// Everything below is under `lock`.
static struct { uint8_t *data; size_t size, have; } upload;
static EXT_RAM_BSS_ATTR struct { uint32_t id; bool showing, dismissed; int64_t since; agent_req_t req; } message;
static uint32_t prompt_ids;   // of requests to listen and of questions (agent_choose.c)
static EXT_RAM_BSS_ATTR struct {
    uint32_t id;
    listen_t state;
    int64_t since;            // when it entered this state
    int64_t denied_at;
    agent_req_t req;
    int16_t *pcm;
    size_t samples;
    volatile bool done, cancel;
} listening;
static struct { uint32_t id; speaker_t state; char error[64]; } speaker;
// Programs that said AGENT HERE. They say it again every 45 s; one that stops without AGENT BYE is dropped after GONE_US.
#define GONE_US (120 * 1000000LL)
static struct { uint32_t id; int64_t seen; char name[AGENT_FROM_MAX + 1], key[9], ip[16]; } clients[6];
static int64_t key_seen[AGENT_KEYS_MAX];   // when a key was last used, by its place in ids below
static char key_ids[AGENT_KEYS_MAX][9];
static struct { int face; bool once, had_clients; unsigned round; } shown_face = {.face = -1};
static volatile bool focus;
static bool usb_now;   // the command being run came over USB (agent_command)
#define N_CLIENTS (sizeof(clients) / sizeof(clients[0]))

static void take(void) { xSemaphoreTake(lock, portMAX_DELAY); }
static void give(void) { xSemaphoreGive(lock); }

static void enter(listen_t s) {
    listening.state = s;
    listening.since = esp_timer_get_time();
    printf("AGENT listen %s\n", listen_names[s]);   // never what was asked or said
}

static void wipe_recording(void) {
    if (listening.pcm) {
        memset(listening.pcm, 0, listening.samples * sizeof(int16_t));
        heap_caps_free(listening.pcm);
    }
    listening.pcm = NULL;
    listening.samples = 0;
}

static void drop_upload(void) {
    heap_caps_free(upload.data);
    memset(&upload, 0, sizeof(upload));
}

static void expire(void) {   // with the lock held
    int64_t age = esp_timer_get_time() - listening.since;
    // A prompt waits for its answer, unless the assistant gave it a time.
    if (listening.state == L_ASKING && listening.req.expires > 0 && age > listening.req.expires * 1000000LL) enter(L_EXPIRED);
    if (listening.state == L_READY && age > KEEP_US) { wipe_recording(); enter(L_EXPIRED); }
    if (message.showing && message.req.expires > 0 && esp_timer_get_time() - message.since > message.req.expires * 1000000LL) {
        message.showing = false;
        memset(&message.req, 0, sizeof(message.req));
    }
}

// ---------------------------------------------------------------- the screen's side
agent_mode_t agent_view(uint32_t *id, int *left) {
    take();
    expire();
    agent_mode_t m = AGENT_SHOW_NOTHING;
    int64_t age = esp_timer_get_time() - listening.since;
    *id = 0; *left = 0;
    if (listening.state == L_ASKING) {
        m = AGENT_SHOW_ASK; *id = listening.id;
        *left = listening.req.expires > 0 ? (int)((listening.req.expires * 1000000LL - age) / 1000000) + 1 : -1;   // -1: no limit
    }
    else if (listening.state == L_RECORDING) {
        m = AGENT_SHOW_RECORDING; *id = listening.id;
        *left = listening.req.seconds - (int)(age / 1000000);
        if (*left < 0) *left = 0;
    } else if (agent_choose_view(id, left)) m = AGENT_SHOW_CHOICES;
    else {   // a message waits while a picture is taken, and comes in front of a watch
        uint32_t seq = 0;
        int n = 0;
        bool aside, look = agent_look_view(&seq, &n, &aside);
        if (message.showing && (!look || aside)) { m = AGENT_SHOW_MESSAGE; *id = message.id; }
        else if (look) { m = AGENT_SHOW_LOOK; *id = seq; *left = n; }
    }
    give();
    return m;
}

void agent_view_full(agent_view_t *out) {
    out->mode = agent_view(&out->id, &out->left);
    take();
    if (out->mode == AGENT_SHOW_MESSAGE) out->req = message.req;
    else if (out->mode == AGENT_SHOW_CHOICES) {   // the question itself: agent_choose_ui.c
        agent_question_t q;
        memset(&out->req, 0, sizeof(out->req));
        if (agent_choose_get(&q)) memcpy(out->req.from, q.from, sizeof(out->req.from));
        memset(&q, 0, sizeof(q));
    } else if (out->mode == AGENT_SHOW_LOOK) {    // the rest: agent_look_ui.c
        look_t l;
        int left;
        agent_look_get_rules(&l, &left);
        memset(&out->req, 0, sizeof(out->req));
        snprintf(out->req.from, sizeof(out->req.from), "%s", l.kind == LOOK_SHOW ? "Show the assistant something" : l.req.from);
        memset(&l, 0, sizeof(l));
    } else out->req = listening.req;
    out->seconds = listening.req.seconds;
    give();
}

void agent_allow(uint32_t id) {
    take();
    expire();
    if (listening.state == L_ASKING && listening.id == id) {
        job_t j = {.kind = JOB_RECORD};
        if (!audio_ok() || !assist_claim()) enter(L_FAILED);   // a voice turn started meanwhile, or no microphone
        else {
            listening.done = listening.cancel = false;
            enter(L_RECORDING);
            status_edit()->voice = VOICE_RECORDING; status_done();   // the red microphone goes up first
            if (xQueueSend(jobs, &j, 0) != pdTRUE) {
                status_edit()->voice = VOICE_IDLE; status_done();
                assist_release();
                enter(L_FAILED);
            }
        }
    }
    give();
}

void agent_deny(uint32_t id) {
    take();
    if (listening.state == L_ASKING && listening.id == id) { listening.denied_at = esp_timer_get_time(); enter(L_DENIED); }
    give();
}

void agent_done(uint32_t id) { take(); if (listening.id == id) listening.done = true; give(); }
void agent_cancel(uint32_t id) { take(); if (listening.id == id) listening.cancel = true; give(); }

void agent_dismiss(uint32_t id) {
    take();
    if (message.id == id && message.showing) {
        message.showing = false; message.dismissed = true;
        memset(&message.req, 0, sizeof(message.req));
    }
    give();
}

bool agent_show_text(const char *from, const char *title, const char *text) {
    take();
    memset(&message.req, 0, sizeof(message.req));
    agent_screen_text(from, message.req.from, sizeof(message.req.from), false);
    agent_screen_text(title, message.req.title, sizeof(message.req.title), false);
    agent_screen_text(text, message.req.text, sizeof(message.req.text), true);
    bool ok = message.req.text[0] != 0;
    message.showing = ok; message.dismissed = false;
    if (ok) message.id++;
    give();
    if (ok) screen_wake();
    return ok;
}

// "MCP: Claude Code (100.100.0.11)" for one; "MCP: 2 connected" for more (the screen's fonts have no middle dot).
int agent_clients(char *who, size_t size) {
    int n = 0, last = -1;
    take();
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < (int)N_CLIENTS; i++) {
        if (!clients[i].seen || now - clients[i].seen > GONE_US) continue;
        n++;
        if (last < 0 || clients[i].seen > clients[last].seen) last = i;
    }
    if (!n) who[0] = 0;
    else if (n == 1 && clients[last].ip[0]) snprintf(who, size, "MCP: %s (%s)", clients[last].name, clients[last].ip);
    else if (n == 1) snprintf(who, size, "MCP: %s", clients[last].name);
    else snprintf(who, size, "MCP: %d connected", n);
    give();
    return n;
}

int agent_key_last_seen_s(const char *id) {
    int64_t best = 0;
    take();
    for (int i = 0; i < (int)N_CLIENTS; i++)
        if (clients[i].seen && !strcmp(clients[i].key, id) && clients[i].seen > best) best = clients[i].seen;
    for (int i = 0; i < AGENT_KEYS_MAX; i++) if (!strcmp(key_ids[i], id) && key_seen[i] > best) best = key_seen[i];
    give();
    return best ? (int)((esp_timer_get_time() - best) / 1000000) : -1;
}

void agent_forget_key(const char *id) {   // NULL: every key
    take();
    for (int i = 0; i < (int)N_CLIENTS; i++) if (!id || !strcmp(clients[i].key, id)) memset(&clients[i], 0, sizeof(clients[i]));
    give();
    agent_look_forget_key(id);
}

bool agent_client_here(uint32_t id) {
    bool here = false;
    take();
    for (int i = 0; i < (int)N_CLIENTS; i++) here |= clients[i].seen && clients[i].id == id && esp_timer_get_time() - clients[i].seen <= GONE_US;
    give();
    return here;
}

static const char *this_key(void) { return usb_now ? "usb" : console_agent_key_id(); }

static void this_name(char *out, size_t size) {   // of the program that sends this command, as well as it is known
    int64_t best = 0;
    agent_key_t k;
    snprintf(out, size, "%s", agent_key_get(this_key(), &k) ? k.name : "The assistant");
    memset(&k, 0, sizeof(k));
    take();
    for (int i = 0; i < (int)N_CLIENTS; i++)
        if (clients[i].seen > best && !strcmp(clients[i].key, this_key())) { best = clients[i].seen; snprintf(out, size, "%s", clients[i].name); }
    give();
}

const char *agent_listen_result(uint32_t id) {   // how a request to listen ended, for the screen
    take();
    const char *r = listening.id == id ? listen_names[listening.state] : "none";
    give();
    return r;
}

// The sound a message asks for ("sound": true) is the one chosen in Settings > Dashboard; None: no sound, whatever it asks.
static int note_sound = -1;
sound_t agent_sound(void) {
    if (note_sound < 0) { note_sound = store_get_int("agent_sound", SOUND_CHIME); if (note_sound >= SOUND_COUNT) note_sound = SOUND_CHIME; }
    return (sound_t)note_sound;
}
void agent_set_sound(sound_t s) { note_sound = s; store_set_int("agent_sound", s); printf("AGENT notification sound %s\n", sound_names[s]); }

int agent_face(bool *once, unsigned *round) {
    char who[96];
    int n = agent_clients(who, sizeof(who));
    take();
    if (!n && shown_face.had_clients) shown_face.face = -1;   // the last assistant has gone, and its face with it
    shown_face.had_clients = n > 0;
    *once = shown_face.once; *round = shown_face.round;
    int f = shown_face.face;
    give();
    return f;
}
// FACE <name> [once|hold]; FACE CLEAR. A prompt, a recording or a message on the panel always wins (mascot.c).
static const char *face(const char *args, int fd) {
    char name[ROUTINE_NAME], how[8] = "once", tail;
    int n = sscanf(args, "%15s %7s %c", name, how, &tail), f = -1;
    if (n < 1 || n > 2 || (strcmp(how, "once") && strcmp(how, "hold"))) return "bad-face";
    if (strcmp(name, "CLEAR") && (f = mascot_face_find(name)) < 0) return "no-such-face";
    take();
    shown_face.face = f; shown_face.once = !strcmp(how, "once"); shown_face.round++;
    give();
    console_printf(fd, "OK\n");
    return NULL;
}

// WEAR auto|off|<name>: what the mascot wears, as in Settings (docs/WEAR.md).
static const char *wear(const char *what, int fd) {
    if (!mascot_wear_set(what)) return "nothing-like-that";
    console_printf(fd, "OK\n");
    return NULL;
}

bool agent_take_focus(void) { bool f = focus; focus = false; return f; }

// ---------------------------------------------------------------- the jobs
// While it records: how loud, 0 to 100, and whether that counts as speech (the bar in the red band).
static volatile int rec_level, rec_speech;
static volatile bool job_running;   // the voice state is an assistant's (its prompt shows it), not a "Jarvis" turn
bool agent_owns_voice(void) { return job_running; }
int agent_level(bool *speech) { if (speech) *speech = rec_speech; return rec_level; }

static void record(void) {
    take();
    size_t max = (size_t)listening.req.seconds * AUDIO_RATE, n = 0;
    give();
    int16_t *pcm = heap_caps_malloc(max * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    listen_t end = pcm ? L_READY : L_FAILED;
    if (pcm) {
        vad_t v;
        vad_init(&v, AUDIO_RATE);
        v.end_quiet_ms = PAUSE_MS;
        v.max_ms = AGENT_LISTEN_MAX_S * 1000;
        v.no_speech_ms = 10000;   // someone who just pressed Allow may take a moment to start
        int peak = 0;
        int64_t until = esp_timer_get_time() + (int64_t)(max / AUDIO_RATE) * 1000000;
        mic_record_begin();
        while (n < max && esp_timer_get_time() < until && !listening.done && !listening.cancel) {
            size_t got = mic_record_read(pcm + n, max - n < FRAME ? max - n : FRAME, 100);
            if (!got) continue;
            vad_state_t s = vad_feed(&v, pcm + n, got);
            double sum = 0;
            for (size_t i = 0; i < got; i++) { int a = abs(pcm[n + i]); sum += (double)a * a; if (a > peak) peak = a; }
            double rms = sqrt(sum / got);   // 30 (a quiet room) to 3000 (close, loud speech), on a log scale
            rec_level = rms <= 30 ? 0 : rms >= 3000 ? 100 : (int)(50 * log10(rms / 30));
            rec_speech = s == VAD_SPEECH;
            n += got;
            if (s == VAD_DONE_SILENT) { end = L_SILENT; break; }
            if (s >= VAD_DONE_SPEECH) break;
        }
        mic_record_end();
        rec_level = 0; rec_speech = 0;
        printf("AGENT recorded %u ms, peak %d, loudest %.0f, room %.0f, threshold %.0f, speech %d ms, %s\n", (unsigned)(n * 1000 / AUDIO_RATE), peak,
               v.loudest, v.floor, vad_threshold(&v), v.speech_ms,
               listening.cancel ? "cancelled" : listening.done ? "Done pressed" : end == L_SILENT ? "no speech" : "a pause");
        if (listening.cancel) end = L_CANCELLED;
        else if (!n) end = L_FAILED;
    }
    take();
    wipe_recording();
    listening.pcm = pcm;
    listening.samples = n;
    if (end != L_READY) wipe_recording();
    enter(end);
    give();
    status_edit()->voice = VOICE_IDLE; status_done();
    assist_release();
}

static void sound(const job_t *j) {
    char why[64] = "";
    bool ok;
    status_edit()->voice = VOICE_SPEAKING; status_done();
    if (j->kind == JOB_SAY) ok = assist_speak_blocking((const char *)j->data, why, sizeof(why));
    else ok = player_play_wav(j->data, j->len, why, sizeof(why));
    status_edit()->voice = VOICE_IDLE; status_done();
    assist_release();
    take();
    speaker.state = ok ? S_DONE : S_FAILED;
    snprintf(speaker.error, sizeof(speaker.error), "%s", ok ? "" : why);
    give();
    printf("AGENT sound %s\n", ok ? "played" : "failed");
}

static void task(void *arg) {
    job_t j;
    for (;;) {
        if (xQueueReceive(jobs, &j, pdMS_TO_TICKS(1000)) == pdTRUE) {
            job_running = true;
            if (j.kind == JOB_RECORD) record();
            else sound(&j);
            job_running = false;
            heap_caps_free(j.data);
        }
        take(); expire(); give();
    }
}

// ---------------------------------------------------------------- sealed blobs: nonce (12), ciphertext, tag (16)
// The key is this session's alone; `what` (the direction, the place and the length) is authenticated with the bytes, so
// a blob cannot be moved, replayed into another session or sent back.
static psa_key_id_t import(const uint8_t key[32], psa_key_usage_t use) {
    psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
    psa_key_id_t k = 0;
    psa_set_key_type(&a, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&a, 256);
    psa_set_key_usage_flags(&a, use);
    psa_set_key_algorithm(&a, PSA_ALG_GCM);
    if (psa_crypto_init() != PSA_SUCCESS || psa_import_key(&a, key, 32, &k) != PSA_SUCCESS) k = 0;
    return k;
}

static bool unseal(const uint8_t key[32], const char *what, const uint8_t *in, size_t len, uint8_t *out, size_t want) {
    psa_key_id_t k = import(key, PSA_KEY_USAGE_DECRYPT);
    size_t n = 0;
    bool ok = k && psa_aead_decrypt(k, PSA_ALG_GCM, in, 12, (const uint8_t *)what, strlen(what), in + 12, len - 12, out,
                                    want, &n) == PSA_SUCCESS && n == want;
    if (k) psa_destroy_key(k);
    return ok;
}

bool agent_seal(const uint8_t key[32], const char *what, const uint8_t *in, size_t len, uint8_t *out) {
    psa_key_id_t k = import(key, PSA_KEY_USAGE_ENCRYPT);
    size_t n = 0;
    esp_fill_random(out, 12);
    bool ok = k && psa_aead_encrypt(k, PSA_ALG_GCM, out, 12, (const uint8_t *)what, strlen(what), in, len, out + 12,
                                    len + 16, &n) == PSA_SUCCESS && n == len + 16;
    if (k) psa_destroy_key(k);
    return ok;
}

// ---------------------------------------------------------------- the commands
static uint8_t *box;   // one sealed chunk; the console runs one command at a time

static const char *put(const char *args, int fd, const uint8_t key[32]) {
    uint32_t at, len;
    char what[40];
    if (!agent_two_numbers(args, &at, &len) || !len || len > CHUNK_MAX) return "bad-chunk";
    if (!console_read_exact(fd, box, len + AGENT_SEAL_EXTRA, 5000)) return "chunk-timeout";
    snprintf(what, sizeof(what), "put %u %u", (unsigned)at, (unsigned)len);
    take();
    const char *why = NULL;
    if (!upload.data || at != upload.have || len > upload.size - upload.have) why = "bad-chunk";
    else if (!unseal(key, what, box, len + AGENT_SEAL_EXTRA, upload.data + at, len)) why = "bad-seal";
    else upload.have += len;
    give();
    if (!why) console_printf(fd, "ACK %u\n", (unsigned)(at + len));
    return why;
}

static const char *get(const char *args, int fd, const uint8_t key[32]) {
    uint32_t id, at, len = 0;
    char what[40];
    const char *why = NULL;
    if (!agent_two_numbers(args, &id, &at)) return "bad-range";
    take();
    expire();
    size_t bytes = listening.samples * sizeof(int16_t);
    if (listening.state != L_READY || listening.id != id) why = "no-recording";
    else if (at >= bytes) why = "bad-range";
    else {
        len = bytes - at > CHUNK_MAX ? CHUNK_MAX : bytes - at;
        snprintf(what, sizeof(what), "get %u %u %u", (unsigned)id, (unsigned)at, (unsigned)len);
        if (!agent_seal(key, what, (const uint8_t *)listening.pcm + at, len, box)) why = "seal";
    }
    give();
    if (why) return why;
    console_printf(fd, "BLOB %u\n", (unsigned)len);
    console_send_bytes(fd, box, len + AGENT_SEAL_EXTRA);
    return NULL;
}

static bool voice_idle(void) { status_t s; status_get(&s); return s.voice == VOICE_IDLE && !s.playing; }

// A message, a request to listen, or words to speak: the JSON that was uploaded.
// With the lock held. Skipped quietly when the sound is None or the speaker is in use.
static void notify_sound(void) {
    size_t len = 0;
    uint8_t *wav = sound_wav(agent_sound(), &len);
    if (!wav) return;
    if (speaker.state == S_BUSY || listening.state == L_RECORDING || !audio_ok() || !assist_claim()) { free(wav); return; }
    job_t j = {.kind = JOB_PLAY, .data = wav, .len = len};
    ++speaker.id; speaker.state = S_BUSY;
    if (xQueueSend(jobs, &j, 0) != pdTRUE) { free(wav); assist_release(); speaker.state = S_IDLE; }
}

static const char *request(agent_req_kind_t kind, int fd) {
    agent_req_t *r = heap_caps_malloc(sizeof(*r), MALLOC_CAP_SPIRAM);
    if (!r) return "memory";
    uint32_t id = 0;
    take();
    expire();
    const char *why = !upload.data || upload.have != upload.size ? "incomplete"
                    : agent_req_parse(kind, (const char *)upload.data, upload.have, r);
    drop_upload();
    if (!why && kind == AGENT_REQ_SHOW) {
        message.req = *r;
        message.showing = true; message.dismissed = false;
        message.since = esp_timer_get_time();
        id = ++message.id;
        if (r->sound) notify_sound();
    } else if (!why && kind == AGENT_REQ_LISTEN) {
        if (privacy_muted()) why = "muted";
        else if (listening.state == L_ASKING || listening.state == L_RECORDING || agent_choose_waiting() || agent_look_busy() || speaker.state == S_BUSY || !voice_idle()) why = "busy";
        else if (listening.denied_at && esp_timer_get_time() - listening.denied_at < AFTER_DENY_US) why = "denied-recently";
        else if (!audio_ok()) why = "no-microphone";
        else {
            wipe_recording();
            listening.req = *r;
            id = listening.id = ++prompt_ids;
            enter(L_ASKING);
        }
    } else if (!why) {
        job_t j = {.kind = JOB_SAY, .data = heap_caps_malloc(strlen(r->text) + 1, MALLOC_CAP_SPIRAM)};
        if (!j.data) why = "memory";
        else if (listening.state == L_ASKING || !assist_claim()) why = "busy";
        else {
            strcpy((char *)j.data, r->text);
            id = ++speaker.id; speaker.state = S_BUSY;
            if (xQueueSend(jobs, &j, 0) == pdTRUE) j.data = NULL;
            else { assist_release(); speaker.state = S_IDLE; why = "busy"; }
        }
        heap_caps_free(j.data);
    }
    give();
    memset(r, 0, sizeof(*r));
    heap_caps_free(r);
    if (why) return why;
    if (kind != AGENT_REQ_SAY) screen_wake();
    console_printf(fd, "OK %u\n", (unsigned)id);
    return NULL;
}

static const char *ask(int fd) {   // a question with choices: no microphone and no sound
    take();
    expire();
    const char *why = !upload.data || upload.have != upload.size ? "incomplete"
                    : listening.state == L_ASKING || listening.state == L_RECORDING || agent_look_busy() ? "busy"
                    : agent_choose_request((const char *)upload.data, upload.have, prompt_ids + 1);
    unsigned id = why ? 0 : ++prompt_ids;
    drop_upload();
    give();
    if (why) return why;
    screen_wake();
    console_printf(fd, "OK %u\n", id);
    return NULL;
}

static const char *look(int fd, bool watch) {   // the camera: agent_look.c
    take();
    expire();
    const char *why = !upload.data || upload.have != upload.size ? "incomplete"
                    : listening.state == L_ASKING || listening.state == L_RECORDING || agent_choose_waiting() ? "busy"
                    : agent_look_request((const char *)upload.data, upload.have, watch, this_key(), prompt_ids + 1);
    unsigned id = why ? 0 : ++prompt_ids;
    drop_upload();
    give();
    if (why) return why;
    screen_wake();
    console_printf(fd, "OK %u\n", id);
    return NULL;
}

static const char *play(int fd) {
    const char *why = NULL;
    uint32_t id = 0;
    take();
    expire();
    if (!upload.data || upload.have != upload.size) why = "incomplete";
    else if (!audio_ok()) why = "no-speaker";
    else if (listening.state == L_ASKING || !assist_claim()) why = "busy";
    else {
        job_t j = {.kind = JOB_PLAY, .data = upload.data, .len = upload.have};
        id = ++speaker.id; speaker.state = S_BUSY;
        if (xQueueSend(jobs, &j, 0) == pdTRUE) upload.data = NULL;
        else { assist_release(); speaker.state = S_IDLE; why = "busy"; }
    }
    drop_upload();
    give();
    if (!why) console_printf(fd, "OK %u\n", (unsigned)id);
    return why;
}

static void state(int fd) {
    static EXT_RAM_BSS_ATTR char names[768];   // always the same
    char err[140];
    uint32_t aid;
    const char *as;
    int choice;
    agent_choose_state(&aid, &as, &choice);
    mascot_face_names(names, sizeof(names));
    char wears[160] = "";
    for (int i = 0; i < mascot_wear_count() && strlen(wears) + ROUTINE_NAME + 4 < sizeof(wears); i++)
        snprintf(wears + strlen(wears), sizeof(wears) - strlen(wears), "%s\"%s\"", i ? "," : "", mascot_wear_name(i));
    take();
    expire();
    json_escape(err, sizeof(err), speaker.error);
    unsigned lid = listening.id, mid = message.id, sid = speaker.id;
    const char *ls = listen_names[listening.state], *ss = speaker_names[speaker.state];
    const char *ms = message.showing ? "showing" : message.dismissed ? "dismissed" : "none";
    unsigned bytes = listening.samples * sizeof(int16_t);
    char looks[260];
    agent_look_state(looks, sizeof(looks));
    const char *fn = mascot_face_name(shown_face.once ? -1 : shown_face.face);
    give();
    console_printf(fd, "{\"type\":\"agent\",\"api\":1,\"listen\":{\"id\":%u,\"state\":\"%s\",\"bytes\":%u,\"rate\":%d},"
                       "\"ask\":{\"id\":%u,\"state\":\"%s\",\"choice\":%d},\"message\":{\"id\":%u,\"state\":\"%s\"},\"speaker\":{\"id\":%u,\"state\":\"%s\",\"error\":\"%s\"},"
                       "\"face\":{\"held\":\"%s\",\"names\":[%s]},\"wear\":{\"set\":\"%s\",\"now\":\"%s\",\"names\":[%s]},%s,\"camera\":%s}\n", lid, ls, bytes, AUDIO_RATE, (unsigned)aid, as, choice, mid, ms, sid, ss, err, fn, names, mascot_wear_get(), mascot_wear_now(), wears, looks,
                       agent_look_allowed() ? "true" : "false");
}

// HERE <8 hex digits, this run of the program> <its clock, seconds since 1970> <name>; BYE <the same digits>
static const char *presence(const char *line, int fd) {
    unsigned id;
    long long epoch = 0;
    int at = 0;
    bool here = line[0] == 'H';
    if (here ? sscanf(line + 5, "%8x %lld %n", &id, &epoch, &at) != 2 || !at || !line[5 + at] : sscanf(line + 4, "%8x", &id) != 1) return "bad-client";
    if (here) clock_hint(epoch);
    take();
    int slot = -1, oldest = 0;
    for (int i = 0; i < (int)N_CLIENTS; i++) {
        if (clients[i].seen && clients[i].id == id) slot = i;
        if (clients[i].seen < clients[oldest].seen) oldest = i;
    }
    if (here) {
        if (slot < 0) slot = oldest;
        clients[slot].id = id;
        clients[slot].seen = esp_timer_get_time();
        agent_screen_text(line + 5 + at, clients[slot].name, sizeof(clients[slot].name), false);
        snprintf(clients[slot].key, sizeof(clients[slot].key), "%s", this_key());
        agent_key_t k;   // a client that gave no name of its own: the name given to its key
        if (!strcmp(clients[slot].name, "MCP client") && agent_key_get(clients[slot].key, &k))
            snprintf(clients[slot].name, sizeof(clients[slot].name), "%s", k.name);
        memset(&k, 0, sizeof(k));
        struct sockaddr_in peer;
        socklen_t len = sizeof(peer);
        clients[slot].ip[0] = 0;
        if (usb_now) snprintf(clients[slot].ip, sizeof(clients[slot].ip), "USB");
        else if (!getpeername(fd, (struct sockaddr *)&peer, &len) && peer.sin_family == AF_INET)
            inet_ntoa_r(peer.sin_addr, clients[slot].ip, sizeof(clients[slot].ip));
    } else if (slot >= 0) memset(&clients[slot], 0, sizeof(clients[slot]));
    give();
    console_printf(fd, "OK\n");
    return NULL;
}

// Over USB: "PUT64 <offset> <base64>" adds to the upload; "GET64 <id> <offset>" answers "BLOB64 <n> <base64>".
#define USB_CHUNK 600
static const char *put64(const char *args, int fd) {
    unsigned at;
    int skip = 0;
    if (sscanf(args, "%u %n", &at, &skip) != 1 || !skip) return "bad-chunk";
    static uint8_t raw[USB_CHUNK];
    size_t n = 0;
    if (mbedtls_base64_decode(raw, sizeof(raw), &n, (const unsigned char *)args + skip, strlen(args + skip)) || !n) return "bad-chunk";
    const char *why = NULL;
    take();
    if (!upload.data || at != upload.have || n > upload.size - upload.have) why = "bad-chunk";
    else { memcpy(upload.data + at, raw, n); upload.have += n; }
    give();
    if (!why) console_printf(fd, "ACK %u\n", (unsigned)(at + n));
    return why;
}
static const char *get64(const char *args, int fd) {
    uint32_t id, at;
    if (!agent_two_numbers(args, &id, &at)) return "bad-range";
    static unsigned char line[USB_CHUNK * 4 / 3 + 8];
    size_t len = 0, olen = 0;
    const char *why = NULL;
    take();
    expire();
    size_t bytes = listening.samples * sizeof(int16_t);
    if (listening.state != L_READY || listening.id != id) why = "no-recording";
    else if (at >= bytes) why = "bad-range";
    else {
        len = bytes - at > USB_CHUNK ? USB_CHUNK : bytes - at;
        if (mbedtls_base64_encode(line, sizeof(line), &olen, (const uint8_t *)listening.pcm + at, len)) why = "memory";
    }
    give();
    if (why) return why;
    line[olen] = 0;
    console_printf(fd, "BLOB64 %u %s\n", (unsigned)len, line);
    return NULL;
}

static void note_key(void) {
    const char *id = this_key();
    if (!id[0]) return;
    int free_at = -1, oldest = 0;
    take();
    for (int i = 0; i < AGENT_KEYS_MAX; i++) {
        if (!strcmp(key_ids[i], id)) { key_seen[i] = esp_timer_get_time(); give(); return; }
        if (!key_ids[i][0] && free_at < 0) free_at = i;
        if (key_seen[i] < key_seen[oldest]) oldest = i;
    }
    int i = free_at >= 0 ? free_at : oldest;
    snprintf(key_ids[i], sizeof(key_ids[i]), "%s", id);
    key_seen[i] = esp_timer_get_time();
    give();
}

// BRIGHTNESS <1-100>: the screen's, as its slider and Home Assistant set it. Wakes the screen.
static const char *set_brightness(const char *v, int fd) {
    int percent;
    char tail;
    if (sscanf(v, "%d%c", &percent, &tail) != 1 || percent < 1 || percent > 100) return "bad-value";
    screen_set_brightness(percent);
    mqtt_link_state_changed();
    console_printf(fd, "OK %d\n", screen_brightness());
    return NULL;
}

// The photos (photo_api.c). An upload is taken out of the lock: decoding and storing it takes a moment.
static const char *photos(const char *args, int fd, const uint8_t *key) {
    if (strncmp(args, " ADD ", 5)) return photo_api(args, fd, key, NULL, 0);
    take();
    bool whole = upload.data && upload.have == upload.size;
    uint8_t *data = whole ? upload.data : NULL;
    size_t len = upload.have;
    if (whole) upload.data = NULL;
    drop_upload();
    give();
    const char *why = whole ? photo_api(args, fd, key, data, len) : "incomplete";
    heap_caps_free(data);
    return why;
}

bool agent_command(const char *line, int fd, const uint8_t key[32]) {
    if (strncmp(line, "AGENT ", 6)) return false;
    line += 6;
    const char *why = NULL;
    uint32_t n;
    char tail;
    usb_now = !key;   // the USB console: a cable, so no session key and nothing sealed (PUT64/GET64 carry base64)
    note_key();
    if (!key && (!strncmp(line, "PUT ", 4) || !strncmp(line, "GET ", 4))) why = "usb-use-put64";
    else if (!key && !strncmp(line, "PUT64 ", 6)) why = put64(line + 6, fd);
    else if (!key && !strncmp(line, "GET64 ", 6)) why = get64(line + 6, fd);
    else if (!strcmp(line, "STATE")) state(fd);
    else if (!strncmp(line, "HERE ", 5) || !strncmp(line, "BYE ", 4)) why = presence(line, fd);
    else if (!strncmp(line, "FACE ", 5)) why = face(line + 5, fd);
    else if (!strncmp(line, "WEAR ", 5)) why = wear(line + 5, fd);
    else if (!strcmp(line, "BRIGHTNESS")) console_printf(fd, "OK %d\n", screen_brightness());
    else if (!strncmp(line, "BRIGHTNESS ", 11)) why = set_brightness(line + 11, fd);
    else if (!strcmp(line, "FOCUS")) { focus = true; console_printf(fd, "OK\n"); }
    else if (!strncmp(line, "BEGIN ", 6)) {
        unsigned size;
        if (sscanf(line + 6, "%u%c", &size, &tail) != 1 || !size || size > UPLOAD_MAX) why = "bad-size";
        else {
            take();
            drop_upload();
            upload.data = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
            if (upload.data) upload.size = size; else why = "memory";
            give();
            if (!why) console_printf(fd, "OK\n");
        }
    } else if (!strncmp(line, "PUT ", 4)) why = put(line + 4, fd, key);
    else if (!strcmp(line, "SHOW")) why = request(AGENT_REQ_SHOW, fd);
    else if (!strcmp(line, "SAY")) why = request(AGENT_REQ_SAY, fd);
    else if (!strcmp(line, "LISTEN")) why = request(AGENT_REQ_LISTEN, fd);
    else if (!strcmp(line, "ASK")) why = ask(fd);
    else if (!strcmp(line, "PLAY")) why = play(fd);
    else if (!strcmp(line, "LOOK") || !strcmp(line, "WATCH")) why = look(fd, line[0] == 'W');
    else if (!strncmp(line, "PIC ", 4)) why = key ? agent_look_get(line + 4, fd, this_key(), key) : "usb-use-pic64";
    else if (!key && !strncmp(line, "PIC64 ", 6)) why = agent_look_get(line + 6, fd, this_key(), NULL);
    else if (!strncmp(line, "PHOTOS", 6) && (!line[6] || line[6] == ' ')) why = photos(line + 6, fd, key);
    else if (!strncmp(line, "GET ", 4)) why = get(line + 4, fd, key);
    else if (!strncmp(line, "DROP ", 5) || !strncmp(line, "CANCEL ", 7)) {   // done with a recording / withdraw a request
        bool drop = line[0] == 'D';
        unsigned id;
        n = sscanf(line + (drop ? 5 : 7), "%u%c", &id, &tail);
        char by[AGENT_FROM_MAX + 1];
        this_name(by, sizeof(by));
        take();
        if (n == 1 && agent_look_done(id, this_key(), by, drop)) {}   // a look through the camera
        else if (n == 1 && !drop && agent_choose_cancel(id)) {}   // a question
        else if (n != 1 || id != listening.id) why = "no-recording";
        else if (listening.state == L_READY) { wipe_recording(); enter(L_NONE); }
        else if (!drop && listening.state == L_ASKING) enter(L_CANCELLED);
        else if (!drop && listening.state == L_RECORDING) listening.cancel = true;
        give();
        if (!why) console_printf(fd, "OK\n");
    } else why = "unknown-command";
    if (why) console_printf(fd, "ERR %s\n", why);
    return true;
}

void agent_start(void) {
    lock = xSemaphoreCreateMutex();
    agent_choose_start();
    agent_look_start();
    jobs = xQueueCreate(2, sizeof(job_t));
    box = heap_caps_malloc(CHUNK_MAX + AGENT_SEAL_EXTRA, MALLOC_CAP_SPIRAM);
    task_in_psram(task, "agent", 8192, 5, NULL, 0);
}
