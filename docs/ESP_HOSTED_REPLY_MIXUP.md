# esp_hosted 2.13.1 (host): a synchronous request can return another request's reply

*A report for the authors of `espressif/esp_hosted`. Not sent yet.*

## Summary

When two tasks make synchronous RPC requests at the same time, one can get the other's reply. The call returns `ESP_OK`,
but its output is wrong. For example, `esp_wifi_get_mac()` gives `00:00:00:00:00:00`.

Seen with ESP-IDF 6.1, `esp_hosted` 2.13.1 and `esp_wifi_remote` 1.6.5, ESP32-P4 host and ESP32-C6 co-processor over SDIO.
All figures here are from an emulator of both chips (esp-emu 1.3.0), not from hardware.

`esp_hosted` 3.1.0 looks fixed: `eh_host_feat_rpc_uid.c` hands each reply over by its `uid`, and a reply nobody waits for
is dropped. That is from reading the source; it was not run. 2.13.1 is the newest 2.x release.

## Cause

In `host/drivers/rpc/core/rpc_core.c`, 2.13.1:

- The receive side puts every synchronous reply in one queue, `rpc_rx_q`, and then posts the semaphore that belongs to the
  reply's `uid`.
- `get_response()` waits for its own semaphore, then takes the **first** element of `rpc_rx_q`. It does not compare the
  element's `uid` with the request's.

So if the reply to task A arrives, and the reply to task B arrives before A has run, B can run first and take A's reply. A
then takes B's.

From the source, a reply that comes after its request timed out should be worse: nobody takes it, so each later request
would get the reply to the one before it. This was not reproduced with a real timeout. A request sent without waiting for its
reply did have the expected effect: the next requests got replies to other requests.

## Effect in a normal program

1. The application calls `esp_wifi_start()` and then, at once, another Wi-Fi function such as `esp_wifi_set_mode()`.
2. Meanwhile the default handler of `WIFI_EVENT_STA_START` calls `esp_wifi_get_mac()` in the event task.
3. If the replies are swapped, the station's network interface gets the MAC address `00:00:00:00:00:00`.
4. The station associates, but DHCP never completes. Only a restart helps.

One application that starts in station mode and then opens a soft-AP failed to get an address in 9 of 30 starts. All its
failures, and no other start, had the zero address in the DHCP request. After it sent one synchronous request at a time and
checked the reply's `uid`, 0 of 32 starts failed.

## Reproduction

Two tasks ask for different things. A third kind of task, with a priority between them, keeps both cores busy part of the
time, so that the task with the low priority is late to fetch its reply. No access point is needed.

Output:

```
144 requests for the MAC, 0 wrong answers; now with other tasks busy
ESP_OK, but the MAC is 00:00:00:00:00:00
ESP_OK, but the MAC is 00:00:00:00:00:00
ESP_OK, but the MAC is 00:00:00:00:00:00
277 requests for the MAC, 20 wrong answers
406 requests for the MAC, 40 wrong answers
```

`main/idf_component.yml`:

```yaml
dependencies:
  espressif/esp_wifi_remote: "1.6.5"
  espressif/esp_hosted: "2.13.1"
```

`main/CMakeLists.txt`:

```cmake
idf_component_register(SRCS "main.c" PRIV_REQUIRES esp_wifi esp_event esp_netif nvs_flash esp_timer)
```

`main/main.c`:

```c
#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

static uint8_t right[6];
static volatile unsigned asked, wrong;

static void ask_mac(void *arg) {
    for (;;) {
        uint8_t mac[6] = {0};
        esp_err_t err = esp_wifi_get_mac(WIFI_IF_STA, mac);
        asked++;
        if (err == ESP_OK && memcmp(mac, right, 6) && wrong++ < 3)
            printf("ESP_OK, but the MAC is %02x:%02x:%02x:%02x:%02x:%02x\n", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        vTaskDelay(1);
    }
}

static void ask_mode(void *arg) {
    for (;;) {
        wifi_mode_t mode;
        esp_wifi_get_mode(&mode);
        vTaskDelay(1);
    }
}

// Ordinary work at a priority between the two: 60 ms busy, 40 ms idle.
static void busy(void *arg) {
    for (;;) {
        int64_t end = esp_timer_get_time() + 60000;
        while (esp_timer_get_time() < end) {}
        vTaskDelay(pdMS_TO_TICKS(40));
    }
}

void app_main(void) {
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    vTaskDelay(pdMS_TO_TICKS(1000));
    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, right));   // one task alone: correct
    xTaskCreate(ask_mac, "ask_mac", 4096, NULL, 15, NULL);
    xTaskCreate(ask_mode, "ask_mode", 4096, NULL, 2, NULL);
    vTaskPrioritySet(NULL, 16);
    vTaskDelay(pdMS_TO_TICKS(10000));   // so far without the busy tasks
    printf("%u requests for the MAC, %u wrong answers; now with other tasks busy\n", asked, wrong);
    for (int core = 0; core < 2; core++) xTaskCreatePinnedToCore(busy, "busy", 4096, NULL, 10, NULL, core);
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(2000));
        printf("%u requests for the MAC, %u wrong answers\n", asked, wrong);
    }
}
```

`sdkconfig.defaults`: `CONFIG_IDF_TARGET="esp32p4"`, plus the board's own flash, PSRAM and SDIO settings.

## Suggestion

Would you take a fix in 2.x, for programs that cannot move to 3.x yet? For example: keep the reply in the entry of
`sync_rsp_table` that has its `uid`, instead of in a shared queue, and free a reply that has no entry. Until then, a program
can avoid the fault by making its synchronous requests one at a time, across all tasks, including those that the default
Wi-Fi event handlers make.
