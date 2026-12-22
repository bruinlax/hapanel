#pragma once
/* Force-included into the esp_hosted component (top-level CMakeLists.txt). esp_hosted aborts through ESP_ERROR_CHECK on
 * several co-processor paths (SDIO setup, its init event). A C6 that answers the first probe and then dies would
 * reboot the P4 in a loop. Here those checks log and carry on; net.c sees the failure and restarts the link while the
 * screen and consoles keep running. The component's own files are not edited. */
#include "esp_err.h"
#undef ESP_ERROR_CHECK
#define ESP_ERROR_CHECK(x) ((void)ESP_ERROR_CHECK_WITHOUT_ABORT(x))
/* Damage in what the C6 sends shows only as an error line of the driver (sdio_drv.c): it drops the rest of that read and
 * tells no one. Those lines are counted for STATUS (hosted_rpc.c). */
#include <string.h>
#include "esp_log.h"
void hosted_link_damaged(void);
void hosted_link_late(void);
#undef ESP_LOGE
#define ESP_LOGE(tag, format, ...) do { \
        if (strstr(format, "from stream") || strstr(format, "remaining stream data")) hosted_link_damaged(); \
        if (strstr(format, "still writing Rx data")) hosted_link_late(); \
        ESP_LOG_LEVEL_LOCAL(ESP_LOG_ERROR, tag, format __VA_OPT__(,) __VA_ARGS__); \
    } while (0)
