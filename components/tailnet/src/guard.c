#include "guard.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/netif.h"
#include "lwip/tcpip.h"

static struct netif guard;
static bool there;

static err_t drop(struct netif *n, struct pbuf *p, const ip4_addr_t *to) {
    (void)n; (void)p; (void)to;
    return ERR_RTE;
}
static err_t init(struct netif *n) {
    n->name[0] = 't'; n->name[1] = 'g';
    n->mtu = 1280;
    n->output = drop;
    return ERR_OK;
}

typedef struct { bool on; SemaphoreHandle_t done; } job_t;

static void work(void *arg) {   // in lwIP's task
    job_t *j = arg;
    if (j->on && !there) {
        ip4_addr_t ip, mask, none = {0};
        IP4_ADDR(&ip, 100, 127, 255, 254);
        IP4_ADDR(&mask, 255, 192, 0, 0);
        if (netif_add(&guard, &ip, &mask, &none, NULL, init, tcpip_input)) {
            // Last in the list: a local network inside that range, and the tunnel, come before it.
            if (netif_list == &guard && guard.next) {
                struct netif *last = guard.next;
                netif_list = guard.next;
                while (last->next) last = last->next;
                last->next = &guard;
                guard.next = NULL;
            }
            netif_set_up(&guard);
            netif_set_link_up(&guard);
            there = true;
        }
    } else if (!j->on && there) {
        netif_remove(&guard);   // also ends the connections begun meanwhile, so that the app tries again at once
        there = false;
    }
    xSemaphoreGive(j->done);
}

void tailnet_guard(bool on) {
    StaticSemaphore_t s;
    job_t j = {.on = on, .done = xSemaphoreCreateBinaryStatic(&s)};
    if (tcpip_callback(work, &j) == ERR_OK) xSemaphoreTake(j.done, portMAX_DELAY);
    vSemaphoreDelete(j.done);
}
