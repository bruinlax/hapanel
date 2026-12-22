// Compiled into the esp_hosted component (top-level CMakeLists.txt), around two of its functions (linker --wrap); its own
// files are not edited. esp_hosted (seen in 2.13.1) hands every reply of the C6 to waiting requests through one queue and
// never checks whose it is: two tasks that ask at the same time can get each other's. Seen at the first start, where the
// station's MAC address is read while the mode changes to the setup hotspot: the address came back as 00:00:00:00:00:00,
// and no router answered until a restart. So: one waiting request at a time, and a reply is checked. The details, and a
// small program that shows it: docs/ESP_HOSTED_REPLY_MIXUP.md. esp_hosted 3.1.0 matches replies itself: then that part can go.
// Also here: a link that no longer answers is restarted, its large blocks of memory are kept, and its faults are counted.
#include <stdatomic.h>
#include <sys/lock.h>
#include "esp_log.h"
#include "esp_hosted_os_abstraction.h"
#include "rpc_core.h"

int __real_rpc_send_req(ctrl_cmd_t *req);
ctrl_cmd_t *__real_rpc_wait_and_parse_sync_resp(ctrl_cmd_t *req);
void net_hosted_out_of_step(void);   // net.c

static _lock_t one;
#define SILENT_MAX 3   // so many requests in a row without an answer: the link to the C6 stands still, and nothing else restarts it
static int silent;     // under `one`
static atomic_uint damaged, late, unanswered, restarts;

void hosted_link_damaged(void) { atomic_fetch_add(&damaged, 1); }   // hosted_no_abort.h
void hosted_link_late(void) { atomic_fetch_add(&late, 1); }
// Since the start, for STATUS: reads that arrived damaged; reads thrown away because the one before was still being taken
// apart; requests without an answer; restarts of the link.
void hosted_link_counts(unsigned *bad_reads, unsigned *late_reads, unsigned *no_answer, unsigned *restarted) {
    *bad_reads = atomic_load(&damaged); *late_reads = atomic_load(&late);
    *no_answer = atomic_load(&unanswered); *restarted = atomic_load(&restarts);
}
void hosted_link_restarted(void) { atomic_fetch_add(&restarts, 1); }   // net.c

// net.c, when it starts the link: what went unanswered before, or while it was being shut down, no longer counts.
void hosted_rpc_fresh(void) {
    _lock_acquire(&one);
    silent = 0;
    _lock_release(&one);
}

int __wrap_rpc_send_req(ctrl_cmd_t *req) {
    bool waits = req && !req->rpc_rsp_cb;   // then rpc_wait_and_parse_sync_resp follows, unless this fails (rpc_slave_if.c)
    if (waits) _lock_acquire(&one);
    int err = __real_rpc_send_req(req);
    if (waits && err) _lock_release(&one);
    return err;
}

ctrl_cmd_t *__wrap_rpc_wait_and_parse_sync_resp(ctrl_cmd_t *req) {
    uint32_t uid = req->uid;   // req is freed in there
    ctrl_cmd_t *resp = __real_rpc_wait_and_parse_sync_resp(req);
    silent = resp ? 0 : silent + 1;
    if (!resp) atomic_fetch_add(&unanswered, 1);
    bool dead = silent >= SILENT_MAX;
    if (dead) silent = 0;
    _lock_release(&one);
    if (dead) {
        ESP_LOGE("hosted_rpc", "no answer to %d requests in a row; restarting the link", SILENT_MAX);
        net_hosted_out_of_step();
    }
    if (resp && resp->uid != uid) {   // left over from a request that had timed out: every later one would be off by one
        ESP_LOGE("hosted_rpc", "a reply to another request; restarting the link");
        g_h.funcs->_h_free(resp);
        resp = NULL;
        net_hosted_out_of_step();
    }
    return resp;
}

// The link's three large blocks of internal RAM (its packets, about 48 KB, and two read buffers of 30 KB) are freed and made
// again at every restart of the link. With the tunnel up no piece that large is left by then, and an assert restarts the
// display. So they are kept: "free" marks one as unused, and the next request takes it back.
#define KEEP_MIN 16384
static struct { void *mem; size_t size; atomic_bool used; } kept[3];
static void *(*make_aligned)(size_t size, size_t align);
static void (*free_plain)(void *), (*free_aligned)(void *);

static bool keep(void *mem) {
    for (int i = 0; mem && i < 3; i++) if (kept[i].mem == mem) { atomic_store(&kept[i].used, false); return true; }
    return false;
}
static void keep_free(void *mem) { if (!keep(mem)) free_plain(mem); }
static void keep_free_aligned(void *mem) { if (!keep(mem)) free_aligned(mem); }
static void *keep_make(size_t size, size_t align) {
    if (size < KEEP_MIN) return make_aligned(size, align);
    for (int i = 0; i < 3; i++) {
        bool unused = false;
        if (kept[i].mem && kept[i].size == size && atomic_compare_exchange_strong(&kept[i].used, &unused, true)) return kept[i].mem;
    }
    void *mem = make_aligned(size, align);
    for (int i = 0; mem && i < 3; i++) {
        bool unused = false;
        if (!atomic_compare_exchange_strong(&kept[i].used, &unused, true)) continue;
        if (kept[i].mem) free_aligned(kept[i].mem);   // of another size: not asked for any more
        kept[i].size = size; kept[i].mem = mem;
        break;
    }
    return mem;
}
// Before esp_hosted's own constructor, which already makes the first of them.
static void __attribute__((constructor(101))) keep_blocks(void) {
    make_aligned = g_hosted_osi_funcs._h_malloc_align; g_hosted_osi_funcs._h_malloc_align = keep_make;
    free_plain = g_hosted_osi_funcs._h_free; g_hosted_osi_funcs._h_free = keep_free;
    free_aligned = g_hosted_osi_funcs._h_free_align; g_hosted_osi_funcs._h_free_align = keep_free_aligned;
}
