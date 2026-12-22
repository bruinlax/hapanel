#include "stacks.h"
#include "discover.h"
#include "net.h"
#include "status.h"
#include <stdio.h>
#include <string.h>
#include "mdns.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define FOUND_MAX 4
static char found[FOUND_MAX][64];
static int found_count;
static SemaphoreHandle_t lock;

int discover_list(char out[][64], int max) {
    xSemaphoreTake(lock, portMAX_DELAY);
    int n = found_count < max ? found_count : max;
    for (int i = 0; i < n; i++) snprintf(out[i], 64, "%s", found[i]);
    xSemaphoreGive(lock);
    return n;
}

// Ask the network every 30 s while the panel is not connected to Home Assistant (and once a minute after).
static void task(void *arg) {
    bool started = false;
    for (;;) {
        status_t s; status_get(&s);
        if (net_has_ip()) {
            if (!started) started = mdns_init() == ESP_OK;
            mdns_result_t *r = NULL;
            if (started && mdns_query_ptr("_home-assistant", "_tcp", 3000, FOUND_MAX, &r) == ESP_OK) {
                char list[FOUND_MAX][64];
                int n = 0;
                // In the order the answers came: these are unauthenticated (anyone on the network can answer), so
                // none is preferred, not even an https one. The setup page offers them for the owner to check.
                for (mdns_result_t *x = r; x && n < FOUND_MAX; x = x->next) {
                    for (mdns_ip_addr_t *a = x->addr; a && n < FOUND_MAX; a = a->next) {
                        if (a->addr.type != ESP_IPADDR_TYPE_V4) continue;
                        snprintf(list[n], 64, "http://" IPSTR ":%u", IP2STR(&a->addr.u_addr.ip4), x->port);
                        bool dup = false;
                        for (int k = 0; k < n; k++) dup |= !strcmp(list[k], list[n]);
                        if (!dup) n++;
                    }
                    for (size_t t = 0; t < x->txt_count && n < FOUND_MAX; t++)
                        if (!strcmp(x->txt[t].key, "internal_url") && x->txt[t].value && x->txt_value_len[t] < 64) {
                            snprintf(list[n], 64, "%.*s", (int)x->txt_value_len[t], x->txt[t].value);
                            bool dup = false;
                            for (int k = 0; k < n; k++) dup |= !strcmp(list[k], list[n]);
                            if (!dup) n++;
                        }
                }
                mdns_query_results_free(r);
                xSemaphoreTake(lock, portMAX_DELAY);
                memcpy(found, list, sizeof(list));
                found_count = n;
                xSemaphoreGive(lock);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(s.ha == HA_CONNECTED ? 60000 : 30000));
    }
}

void discover_start(void) {
    lock = xSemaphoreCreateMutex();
    task_in_psram(task, "discover", 4096, 2, NULL, tskNO_AFFINITY);
}
