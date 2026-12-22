#pragma once
/* Force-included into the esp_hosted component (top-level CMakeLists.txt). esp_hosted aborts through ESP_ERROR_CHECK on
 * several co-processor paths (SDIO setup, its init event). A C6 that answers the first probe and then dies would
 * reboot the P4 in a loop. Here those checks log and carry on; net.c sees the failure and restarts the link while the
 * screen and consoles keep running. The component's own files are not edited. */
#include "esp_err.h"
#undef ESP_ERROR_CHECK
#define ESP_ERROR_CHECK(x) ((void)ESP_ERROR_CHECK_WITHOUT_ABORT(x))
