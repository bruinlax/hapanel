// The table of who waits for which Home Assistant message id (pure: no FreeRTOS, host-tested). ha_ws.c holds the
// locks. A lost connection empties the whole table (ws_table_take_all): every id belonged to that connection, so
// nothing a module forgot to release can pile up across reconnects.
#pragma once
#include <stdbool.h>
#include "ha_ws.h"

#define WS_TABLE_SLOTS 48

typedef struct { int id; ha_ws_handler_t fn; void *ctx; } ws_slot_t;
typedef struct { ws_slot_t slot[WS_TABLE_SLOTS]; } ws_table_t;

bool ws_table_add(ws_table_t *t, int id, ha_ws_handler_t fn, void *ctx);   // false when full or id invalid
void ws_table_remove(ws_table_t *t, int id);
bool ws_table_find(const ws_table_t *t, int id, ha_ws_handler_t *fn, void **ctx);
int ws_table_take_all(ws_table_t *t, ws_slot_t out[WS_TABLE_SLOTS]);       // copies every entry out and empties t
int ws_table_count(const ws_table_t *t);
