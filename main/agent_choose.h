// A question with choices to tap (AGENT ASK): its state (agent_choose.c) and its screen (agent_choose_ui.c, on the
// agent's screen, agent_ui.c). agent.c hands the commands over and keeps it to one prompt at a time. No microphone and
// no sound. The question is in memory only and wiped when it closes; the log never says what was asked or answered.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "agent_req.h"
#include "lvgl.h"

void agent_choose_start(void);

// For agent.c. Prompts to listen and questions share one series of ids.
const char *agent_choose_request(const char *json, size_t len, uint32_t id);   // NULL, or the ERR word
bool agent_choose_waiting(void);                       // on the screen, unanswered
bool agent_choose_cancel(uint32_t id);                 // false: no question with that id
void agent_choose_state(uint32_t *id, const char **state, int *choice);   // choice: from 1; 0: none picked
bool agent_choose_view(uint32_t *id, int *left);       // on the screen now; left: seconds, -1 for no limit

// For the screen.
bool agent_choose_get(agent_question_t *q);
bool agent_choose_pick(uint32_t id, int choice);       // from a finger on the screen only
void agent_choose_dismiss(uint32_t id);
void agent_choose_draw(lv_obj_t *scr, int top, uint32_t id, int left);   // below the bar of height `top`
void agent_choose_left(int left);
