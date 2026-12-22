// One key per connected assistant (MCP server configuration). Each can do AGENT commands and STATUS only (console.c),
// and each can be removed alone, on the panel (Settings > Dashboard) or on the setup page (/connect).
#pragma once
#include <stdbool.h>

#define AGENT_KEYS_MAX 8
#define AGENT_KEY_NAME_MAX 32
typedef struct { char id[9], key[33], name[AGENT_KEY_NAME_MAX + 1]; } agent_key_t;

void agent_keys_init(void);   // keeps the one key of 0.12 and before, as "First connection"
int agent_keys_list(agent_key_t out[AGENT_KEYS_MAX]);
bool agent_key_get(const char *id, agent_key_t *out);
bool agent_key_new(const char *name, agent_key_t *out);   // false: AGENT_KEYS_MAX already
bool agent_key_remove(const char *id);                    // the programs that use it are cut off
void agent_keys_remove_all(void);
