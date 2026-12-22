// hapanel: a Home Assistant panel for the Guition JC1070P470C. Start-up order and the USB console.
#include <stdio.h>
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "agent.h"
#include "privacy.h"
#include "agent_keys.h"
#include "assist.h"
#include "audio.h"
#include "console.h"
#include "display.h"
#include "ha_auth.h"
#include "ha_ws.h"
#include "net.h"
#include "player.h"
#include "panel_mqtt.h"
#include "status.h"
#include "store.h"
#include "ui.h"
#include "update.h"
#include "wake.h"
#include "web.h"
#include "discover.h"
#include "openai.h"
#include "tailnet.h"
#include "dash.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "bootloader_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// cJSON in PSRAM: a dashboard configuration or an entity list is thousands of small nodes, which would otherwise
// fill internal RAM (Wi-Fi, TLS and audio need it).
static void *json_malloc(size_t n) { return heap_caps_malloc_prefer(n, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_DEFAULT); }

// Internal RAM after each start-up step: where it goes (MEM lines in the log; STATUS has the totals).
static void mem(const char *step) {
    printf("MEM %-8s internal free %u, lowest %u, largest block %u\n", step,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}

// After start-up: a log line whenever the lowest-ever internal RAM, or the smallest largest free block seen so far,
// drops by 4 KB or more, to see when it happens (a big allocation can fail on a fragmented heap with plenty free).
static void mem_watch(void *arg) {
    size_t last = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    size_t last_block = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        size_t low = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
        size_t block = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
        if (low + 4096 <= last) { last = low; mem("lower"); }
        if (block + 4096 <= last_block) { last_block = block; mem("block"); }
    }
}

void app_main(void) {
    // True random numbers for the setup-page codes and cookies, the console's challenges and TLS. The P4 has no radio
    // of its own (Wi-Fi is on the C6), and the bootloader turns its SAR ADC entropy source off before the app starts,
    // which leaves only the secondary entropy. Turned on for good here: the panel does not use the SAR ADC.
    bootloader_random_enable();
    audio_amp_off();   // silent start: no tone, no amplifier pop; the amplifier is on only while something plays
    const esp_partition_t *running = esp_ota_get_running_partition();
    printf("hapanel %s booted from %s\n", esp_app_get_description()->version, running ? running->label : "?");
    update_crash_guard();   // three crashes in a row soon after starting: back to the previous firmware
    cJSON_Hooks hooks = {.malloc_fn = json_malloc, .free_fn = heap_caps_free};
    cJSON_InitHooks(&hooks);
    status_init();
    store_init();
    mem("start");
    dash_start();   // before the screen and console, which read it; it waits for Home Assistant by itself
    // The rollback timer first: whatever fails below, an unconfirmed new image goes back by itself.
    update_confirm_start();
    agent_keys_init();
    agent_start();   // before the screen and the console, which ask it
    if (display_start() == ESP_OK) ui_start();
    else printf("DISPLAY failed to start\n");
    mem("display");
    net_start();
    mem("network");
    console_start();
    web_start();
    mem("web");
    discover_start();
    tailnet_init();   // off until the owner joins a tailnet with a key
    ha_auth_init();
    ha_ws_start();
    mem("ha");
    audio_start();
    player_start();
    mem("audio");
    openai_init();
    assist_start();
    mem("assist");
    privacy_init();
    wake_start();
    mem("wake");
    panel_mqtt_start();   // off until a broker is entered on the setup page
    mem("mqtt");
    printf("hapanel ready\n");
    xTaskCreate(mem_watch, "mem", 2560, NULL, 1, NULL);
    console_usb_loop();
}
