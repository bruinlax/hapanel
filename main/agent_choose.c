#include "agent_choose.h"
#include <stdio.h>
#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define PICKED_US 1000000LL   // the picked button is seen this long, then the question closes

typedef enum { C_NONE, C_ASKING, C_PICKED, C_DISMISSED, C_EXPIRED, C_CANCELLED } choose_t;
static const char *const names[] = {"none", "asking", "picked", "dismissed", "expired", "cancelled"};

static SemaphoreHandle_t lock;   // may be taken with agent.c's lock held, never the other way round
static struct { uint32_t id; choose_t state; int64_t since; int choice; agent_question_t q; } now;

static void enter(choose_t s) {
    now.state = s;
    now.since = esp_timer_get_time();
    if (s != C_ASKING && s != C_PICKED) memset(&now.q, 0, sizeof(now.q));
    printf("AGENT ask %s\n", names[s]);
}

static void take(void) {   // and lets the time run out
    xSemaphoreTake(lock, portMAX_DELAY);
    int64_t age = esp_timer_get_time() - now.since;
    if (now.state == C_ASKING && now.q.expires > 0 && age > now.q.expires * 1000000LL) enter(C_EXPIRED);
    if (now.state == C_PICKED && age > PICKED_US) memset(&now.q, 0, sizeof(now.q));
}
static void give(void) { xSemaphoreGive(lock); }

void agent_choose_start(void) { lock = xSemaphoreCreateMutex(); }

const char *agent_choose_request(const char *json, size_t len, uint32_t id) {
    agent_question_t q;
    const char *why = agent_question_parse(json, len, &q);
    if (why) return why;
    take();
    if (now.state == C_ASKING) why = "busy";
    else { now.q = q; now.id = id; now.choice = 0; enter(C_ASKING); }
    give();
    return why;
}

bool agent_choose_waiting(void) { take(); bool w = now.state == C_ASKING; give(); return w; }

bool agent_choose_view(uint32_t *id, int *left) {
    take();
    bool on = now.q.count > 0;
    if (on) {
        *id = now.id;
        *left = now.q.expires > 0 ? (int)((now.q.expires * 1000000LL - (esp_timer_get_time() - now.since)) / 1000000) + 1 : -1;
    }
    give();
    return on;
}

bool agent_choose_get(agent_question_t *q) { take(); *q = now.q; give(); return q->count > 0; }

bool agent_choose_pick(uint32_t id, int choice) {
    take();
    bool ok = now.state == C_ASKING && now.id == id && choice >= 1 && choice <= now.q.count;
    if (ok) { now.choice = choice; enter(C_PICKED); }
    give();
    return ok;
}

static bool end(uint32_t id, choose_t how) {
    take();
    bool ours = now.state != C_NONE && now.id == id;
    if (ours && now.state == C_ASKING) enter(how);
    give();
    return ours;
}
void agent_choose_dismiss(uint32_t id) { end(id, C_DISMISSED); }
bool agent_choose_cancel(uint32_t id) { return end(id, C_CANCELLED); }

void agent_choose_state(uint32_t *id, const char **state, int *choice) {
    take();
    *id = now.id; *state = names[now.state]; *choice = now.state == C_PICKED ? now.choice : 0;
    give();
}
