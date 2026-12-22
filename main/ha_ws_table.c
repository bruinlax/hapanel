#include "ha_ws_table.h"
#include <string.h>

bool ws_table_add(ws_table_t *t, int id, ha_ws_handler_t fn, void *ctx) {
    if (id <= 0 || !fn) return false;
    for (int i = 0; i < WS_TABLE_SLOTS; i++)
        if (!t->slot[i].id) { t->slot[i] = (ws_slot_t){id, fn, ctx}; return true; }
    return false;
}

void ws_table_remove(ws_table_t *t, int id) {
    for (int i = 0; i < WS_TABLE_SLOTS; i++) if (t->slot[i].id == id) t->slot[i].id = 0;
}

bool ws_table_find(const ws_table_t *t, int id, ha_ws_handler_t *fn, void **ctx) {
    for (int i = 0; i < WS_TABLE_SLOTS; i++)
        if (id > 0 && t->slot[i].id == id) { *fn = t->slot[i].fn; *ctx = t->slot[i].ctx; return true; }
    return false;
}

int ws_table_take_all(ws_table_t *t, ws_slot_t out[WS_TABLE_SLOTS]) {
    int n = 0;
    for (int i = 0; i < WS_TABLE_SLOTS; i++) if (t->slot[i].id) out[n++] = t->slot[i];
    memset(t, 0, sizeof(*t));
    return n;
}

int ws_table_count(const ws_table_t *t) {
    int n = 0;
    for (int i = 0; i < WS_TABLE_SLOTS; i++) if (t->slot[i].id) n++;
    return n;
}
