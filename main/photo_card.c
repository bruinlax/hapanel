#include "photo_card.h"
#ifdef HAPANEL_SD_CARD
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/unistd.h>
#include "driver/sdmmc_host.h"
#include "esp_heap_caps.h"
#include "esp_vfs_fat.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "sdmmc_cmd.h"

// From the schematic of the JC1060P470C_I_W_Y (docs/PHOTOS.md), which are also the only pins the chip's slot 0 can use:
// CLK 43, CMD 44, D0-D3 39-42. The card and its lines get their supply from the chip's regulator 4. The Wi-Fi chip is on
// slot 1 with pins of its own; both slots share one controller, whose driver lets one of them work at a time. So this one
// is opened after Wi-Fi (net.c), and only ever closes its own slot.
#define ROOT "/card"
#define SUPPLY 4
static sdmmc_card_t *card;
static sd_pwr_ctrl_handle_t power;
static bool pulled;

// Something that is a memory card and gives its first sector. Mounting alone calls a card that can't be read "not formatted",
// and that would offer to erase it.
static esp_err_t probe(const sdmmc_host_t *host, const sdmmc_slot_config_t *slot) {
    sdmmc_card_t c = {0};
    esp_err_t err = sdmmc_host_init();   // Wi-Fi has done it already: nothing then
    if (err == ESP_OK) err = sdmmc_host_init_slot(host->slot, slot);
    if (err != ESP_OK) return err;
    err = sdmmc_card_init(host, &c);
    if (err == ESP_OK && !c.is_mem) err = ESP_ERR_NOT_FOUND;
    if (err == ESP_OK) {
        void *sector = heap_caps_malloc(c.csd.sector_size, MALLOC_CAP_DMA);
        err = sector ? sdmmc_read_sectors(&c, sector, 0, 1) : ESP_ERR_NO_MEM;
        free(sector);
    }
    sdmmc_host_deinit_slot(host->slot);
    return err;
}

static card_t mount(bool format) {
    photo_card_close();
    const sd_pwr_ctrl_ldo_config_t pc = {.ldo_chan_id = SUPPLY};
    esp_err_t err = pulled ? ESP_ERR_TIMEOUT : sd_pwr_ctrl_new_on_chip_ldo(&pc, &power);
    if (err != ESP_OK) { power = NULL; return pulled ? CARD_NONE : CARD_FAILED; }
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();   // 20 MHz
    host.slot = SDMMC_HOST_SLOT_0;              // the default is slot 1, the Wi-Fi chip's: a failure here would close it
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    host.pwr_ctrl_handle = power;
    slot.clk = 43; slot.cmd = 44; slot.d0 = 39; slot.d1 = 40; slot.d2 = 41; slot.d3 = 42;
    slot.width = 4;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    const esp_vfs_fat_sdmmc_mount_config_t mc = {.format_if_mount_failed = format, .max_files = 3, .allocation_unit_size = 16 * 1024, .disk_status_check_enable = true};
    err = probe(&host, &slot);
    if (err == ESP_FAIL) err = ESP_ERR_INVALID_RESPONSE;   // ESP_FAIL is for "no format" below
    if (err == ESP_OK) err = esp_vfs_fat_sdmmc_mount(ROOT, &host, &slot, &mc, &card);
    if (err != ESP_OK) {
        card = NULL;
        photo_card_close();
        printf("CARD %s (%s)\n", err == ESP_FAIL ? "not formatted" : "none", esp_err_to_name(err));
        return err == ESP_FAIL ? CARD_UNFORMATTED : err == ESP_ERR_NO_MEM ? CARD_FAILED : CARD_NONE;
    }
    mkdir(PHOTO_CARD_DIR, 0777);
    printf("CARD ready, %llu MB\n", (unsigned long long)card->csd.capacity * card->csd.sector_size >> 20);
    return CARD_READY;
}

card_t photo_card_open(void) { return mount(false); }

card_t photo_card_format(void) {
    card_t c = mount(false);
    if (c == CARD_READY) {
        const esp_err_t err = esp_vfs_fat_sdcard_format(ROOT, card);
        printf("CARD formatted (%s)\n", esp_err_to_name(err));
        if (err != ESP_OK) { photo_card_close(); return CARD_FAILED; }
        mkdir(PHOTO_CARD_DIR, 0777);
        return CARD_READY;
    }
    return c == CARD_UNFORMATTED ? mount(true) : c;
}

void photo_card_close(void) {
    if (card) esp_vfs_fat_sdcard_unmount(ROOT, card);   // this slot only
    card = NULL;
    if (power) sd_pwr_ctrl_del_on_chip_ldo(power);
    power = NULL;
}

bool photo_card_there(void) { return card && !pulled && sdmmc_get_status(card) == ESP_OK; }
bool photo_card_space(uint64_t *total, uint64_t *free_bytes) { return card && !pulled && esp_vfs_fat_info(ROOT, total, free_bytes) == ESP_OK; }
void photo_card_test_pull(bool out) { pulled = out; }

#else
card_t photo_card_open(void) { return CARD_OFF; }
card_t photo_card_format(void) { return CARD_OFF; }
void photo_card_close(void) {}
bool photo_card_there(void) { return false; }
bool photo_card_space(uint64_t *total, uint64_t *free_bytes) { (void)total; (void)free_bytes; return false; }
void photo_card_test_pull(bool out) { (void)out; }
#endif
