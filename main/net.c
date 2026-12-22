#include "esp_attr.h"
#include "net.h"
#include "board.h"
#include "status.h"
#include "store.h"
#include "wifilist.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_random.h"
#include "esp_mac.h"
#include "esp_eth.h"
#include "esp_heap_caps.h"
#include "esp_eth_phy_ip101.h"
#include "esp_hosted.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#define SETUP_AFTER_S 120        // a known network not joined for this long: also open the setup hotspot
#define NO_ADDRESS_S 45          // joined a network but no address from DHCP for this long: join again
#define RETRY_MIN_S 5
#define RETRY_MAX_S 60
#define TRY_TIMEOUT_S 25        // a network chosen on screen: this long to get an address, or it counts as failed
#define SCAN_MAX 24

static esp_netif_t *sta, *ap, *eth_netif;
static char ssid[33], pass[65], key[33], ap_name[33], ap_key[17];
static volatile bool got_ip, eth_ip, setup_mode, wifi_started, disconnected, link_failed;
static volatile int last_reason;
static volatile TickType_t associated_at;   // when the station joined (0: not joined)
static char wifi_state[48] = "starting";
static SemaphoreHandle_t creds_changed, lock;
static EXT_RAM_BSS_ATTR wl_list_t saved;                    // saved networks, most recent first (NVS "wsaved")
// A network chosen on screen (or on the web page / USB console): tried, kept only if it works.
static struct { bool pending, direct; char ssid[33], pass[65]; } want;
static net_join_t join_result = {.state = NET_JOIN_IDLE};
static EXT_RAM_BSS_ATTR wl_seen_t scan_list[SCAN_MAX];
static size_t scan_count;
static volatile bool scan_wanted;
static volatile int scan_done;

const char *net_console_key(void) { return key; }
const char *net_wifi_state(void) { return wifi_state; }
bool net_has_wifi_settings(void) { return ssid[0] != 0; }
bool net_setup_mode(void) { return setup_mode; }
bool net_has_ip(void) { return got_ip || eth_ip; }

static bool netif_ip(esp_netif_t *n, char out[16]) {
    esp_netif_ip_info_t ip = {0};
    if (!n || esp_netif_get_ip_info(n, &ip) != ESP_OK || !ip.ip.addr) return false;
    snprintf(out, 16, IPSTR, IP2STR(&ip.ip));
    return true;
}

int net_addresses(char out[3][16]) {
    int n = 0;
    esp_netif_t *all[3] = {sta, eth_netif, ap};
    for (int i = 0; i < 3; i++)
        if (all[i] && (all[i] != ap || net_setup_mode()) && netif_ip(all[i], out[n])) n++;
    return n;
}

bool net_ip(char out[16]) {
    out[0] = 0;
    if (eth_ip && netif_ip(eth_netif, out)) return true;
    if (got_ip && netif_ip(sta, out)) return true;
    return false;
}

static void publish(net_state_t st) {
    status_t *s = status_edit();
    s->net = st;
    snprintf(s->ssid, sizeof(s->ssid), "%s", ssid);
    char ip[16];
    if (!net_ip(ip)) ip[0] = 0;
    snprintf(s->ip, sizeof(s->ip), "%s", ip);
    s->eth_up = eth_ip;
    snprintf(s->setup_ap, sizeof(s->setup_ap), "%s", setup_mode ? ap_name : "");
    snprintf(s->setup_ap_key, sizeof(s->setup_ap_key), "%s", setup_mode ? ap_key : "");
    status_done();
}

// The way out: the cable once it has an address, else Wi-Fi. esp_netif alone would choose a cable that is only plugged
// in (a switch without DHCP): it asks whether an interface is up, not whether it has an address.
static void choose_route(void) {
    esp_netif_t *n = eth_ip ? eth_netif : got_ip ? sta : NULL;
    if (n) esp_netif_set_default_netif(n);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        associated_at = xTaskGetTickCount();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        associated_at = 0;
        wifi_event_sta_disconnected_t *d = data;
        last_reason = d ? d->reason : 0;
        got_ip = false; disconnected = true;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        got_ip = true; associated_at = 0;
        ip_event_got_ip_t *e = data;
        printf("NET wifi connected " IPSTR "\n", IP2STR(&e->ip_info.ip));
    } else if (base == IP_EVENT && id == IP_EVENT_ETH_GOT_IP) {
        eth_ip = true;
        ip_event_got_ip_t *e = data;
        printf("NET ethernet connected " IPSTR "\n", IP2STR(&e->ip_info.ip));
    } else if (base == IP_EVENT && id == IP_EVENT_ETH_LOST_IP) {
        eth_ip = false;
    } else if (base == ETH_EVENT && id == ETHERNET_EVENT_DISCONNECTED) {
        eth_ip = false;
    } else if (base == ESP_HOSTED_EVENT && id == ESP_HOSTED_EVENT_TRANSPORT_FAILURE) {
        link_failed = true;
    }
    if (base == IP_EVENT || base == ETH_EVENT || base == WIFI_EVENT) choose_route();
}

// A received packet moves to PSRAM, as CONFIG_LWIP_L2_TO_L3_COPY does for Wi-Fi: the driver's buffers are internal RAM,
// and a burst of live video waiting for its reader would take 30 KB of it.
static esp_err_t eth_in(esp_eth_handle_t eth, uint8_t *buffer, uint32_t len, void *netif) {
    uint8_t *copy = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
    if (copy) { memcpy(copy, buffer, len); free(buffer); }
    return esp_netif_receive(netif, copy ? copy : buffer, len, NULL);   // freed with free() in the end
}

// Ethernet is optional: any failure leaves Wi-Fi and everything else running.
static void eth_start(void) {
    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_esp32_emac_config_t emac = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    emac.smi_gpio.mdc_num = BOARD_ETH_MDC; emac.smi_gpio.mdio_num = BOARD_ETH_MDIO;
    emac.interface = EMAC_DATA_INTERFACE_RMII;
    emac.clock_config.rmii.clock_mode = EMAC_CLK_EXT_IN; emac.clock_config.rmii.clock_gpio = BOARD_ETH_REF_CLK;
    emac.clock_config_out_in.rmii.clock_mode = EMAC_CLK_EXT_IN; emac.clock_config_out_in.rmii.clock_gpio = -1;
    emac.emac_dataif_gpio.rmii.tx_en_num = BOARD_ETH_TX_EN;
    emac.emac_dataif_gpio.rmii.txd0_num = BOARD_ETH_TXD0; emac.emac_dataif_gpio.rmii.txd1_num = BOARD_ETH_TXD1;
    emac.emac_dataif_gpio.rmii.crs_dv_num = BOARD_ETH_CRS_DV;
    emac.emac_dataif_gpio.rmii.rxd0_num = BOARD_ETH_RXD0; emac.emac_dataif_gpio.rmii.rxd1_num = BOARD_ETH_RXD1;
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = BOARD_ETH_PHY_ADDR; phy_cfg.reset_gpio_num = BOARD_ETH_PHY_RST;
    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac, &mac_cfg);
    esp_eth_phy_t *phy = mac ? esp_eth_phy_new_ip101(&phy_cfg) : NULL;
    esp_eth_handle_t eth = NULL;
    esp_eth_config_t cfg = ETH_DEFAULT_CONFIG(mac, phy);
    if (!phy || esp_eth_driver_install(&cfg, &eth) != ESP_OK) {
        printf("NET ethernet unavailable\n");
        if (phy) phy->del(phy);
        if (mac) mac->del(mac);
        return;
    }
    esp_netif_inherent_config_t inherent = ESP_NETIF_INHERENT_DEFAULT_ETH();
    esp_netif_config_t ncfg = {.base = &inherent, .stack = ESP_NETIF_NETSTACK_DEFAULT_ETH};
    eth_netif = esp_netif_new(&ncfg);
    void *glue = esp_eth_new_netif_glue(eth);
    if (!eth_netif || !glue || esp_netif_attach(eth_netif, glue) != ESP_OK ||
        esp_eth_update_input_path(eth, eth_in, eth_netif) != ESP_OK || esp_eth_start(eth) != ESP_OK)
        printf("NET ethernet start failed\n");
}

static void load_credentials(void) {
    // Ours first; otherwise carry over what another firmware stored (read-only, see Kconfig), and keep a copy.
    if (!store_get_str("ssid", ssid, sizeof(ssid))) {
        char p[65];
        if (store_import_str("ssid", ssid, sizeof(ssid))) {
            store_import_str("pass", p, sizeof(p));
            if (store_set_str("ssid", ssid) == ESP_OK && store_set_str("pass", p) == ESP_OK)
                printf("NET carried over the stored Wi-Fi network\n");
        }
        memset(p, 0, sizeof(p));
    }
    if (ssid[0]) store_get_str("pass", pass, sizeof(pass));
    // The saved list; the current network is always in it (older firmware kept only "ssid" and "pass").
    if (!store_get_blob("wsaved", &saved, sizeof(saved)) || !wl_valid(&saved)) wl_init(&saved);
    if (ssid[0] && wl_find(&saved, ssid) < 0) {
        wl_remember(&saved, ssid, pass);
        store_set_blob("wsaved", &saved, sizeof(saved));
    }
    if (!store_get_str("conkey", key, sizeof(key))) {
        if (!store_import_str("key", key, sizeof(key)) || strlen(key) < 16) {
            uint8_t r[16];
            esp_fill_random(r, sizeof(r));
            for (int i = 0; i < 16; i++) sprintf(key + 2 * i, "%02x", r[i]);
        }
        store_set_str("conkey", key);
    }
    if (!store_get_str("apkey", ap_key, sizeof(ap_key))) {
        static const char letters[] = "abcdefghjkmnpqrstuvwxyz23456789";
        for (int i = 0; i < 10; i++) ap_key[i] = letters[esp_random() % (sizeof(letters) - 1)];
        ap_key[10] = 0;
        store_set_str("apkey", ap_key);
    }
}

esp_err_t net_set_wifi(const char *new_ssid, const char *new_pass) {
    if (!wl_check(new_ssid, new_pass)) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(lock, portMAX_DELAY);
    snprintf(want.ssid, sizeof(want.ssid), "%s", new_ssid);
    snprintf(want.pass, sizeof(want.pass), "%s", new_pass);
    want.pending = true; want.direct = false;
    join_result.state = NET_JOIN_TRYING;
    snprintf(join_result.ssid, sizeof(join_result.ssid), "%s", new_ssid);
    snprintf(join_result.message, sizeof(join_result.message), "Joining");
    xSemaphoreGive(lock);
    printf("NET wifi trying \"%s\"\n", new_ssid);
    xSemaphoreGive(creds_changed);
    return ESP_OK;
}

esp_err_t net_join_saved(const char *name) {
    xSemaphoreTake(lock, portMAX_DELAY);
    int at = wl_find(&saved, name);
    char p[65] = "";
    if (at >= 0) snprintf(p, sizeof(p), "%s", saved.net[at].pass);
    xSemaphoreGive(lock);
    esp_err_t err = at < 0 ? ESP_ERR_NOT_FOUND : net_set_wifi(name, p);
    memset(p, 0, sizeof(p));
    return err;
}

net_join_t net_join_status(void) {
    xSemaphoreTake(lock, portMAX_DELAY);
    net_join_t r = join_result;
    xSemaphoreGive(lock);
    return r;
}

int net_saved_names(char names[][33], int max) {
    xSemaphoreTake(lock, portMAX_DELAY);
    int n = saved.count < max ? saved.count : max;
    for (int i = 0; i < n; i++) snprintf(names[i], 33, "%s", saved.net[i].ssid);
    xSemaphoreGive(lock);
    return n;
}

static void persist_current(void) {   // the current network and the saved list, after a successful join
    xSemaphoreTake(lock, portMAX_DELAY);
    wl_remember(&saved, ssid, pass);
    store_set_blob("wsaved", &saved, sizeof(saved));
    xSemaphoreGive(lock);
    char stored[33];
    if (!store_get_str("ssid", stored, sizeof(stored)) || strcmp(stored, ssid)) {
        store_set_str("ssid", ssid);
        store_set_str("pass", pass);
    }
}

// Switch the current network at once, without the try-and-return of net_set_wifi ("" = none: setup hotspot).
static void net_set_wifi_now(const char *new_ssid, const char *new_pass) {
    xSemaphoreTake(lock, portMAX_DELAY);
    snprintf(want.ssid, sizeof(want.ssid), "%s", new_ssid);
    snprintf(want.pass, sizeof(want.pass), "%s", new_pass);
    want.pending = true; want.direct = true;
    xSemaphoreGive(lock);
    xSemaphoreGive(creds_changed);
}

esp_err_t net_forget(const char *name) {
    xSemaphoreTake(lock, portMAX_DELAY);
    bool ok = wl_forget(&saved, name);
    if (ok) store_set_blob("wsaved", &saved, sizeof(saved));
    bool current = ok && !strcmp(name, ssid);
    char next_ssid[33] = "", next_pass[65] = "";
    if (current && saved.count) {   // forgetting the network in use: move on to the most recent other one
        snprintf(next_ssid, sizeof(next_ssid), "%s", saved.net[0].ssid);
        snprintf(next_pass, sizeof(next_pass), "%s", saved.net[0].pass);
    }
    xSemaphoreGive(lock);
    if (!ok) return ESP_ERR_NOT_FOUND;
    printf("NET wifi forgot \"%s\"\n", name);
    if (current) {
        if (next_ssid[0]) { store_set_str("ssid", next_ssid); store_set_str("pass", next_pass); }
        else { store_erase("ssid"); store_erase("pass"); }
        net_set_wifi_now(next_ssid, next_pass);
    }
    memset(next_pass, 0, sizeof(next_pass));
    return ESP_OK;
}

void net_scan_request(void) { scan_wanted = true; }
int net_scan_generation(void) { return scan_done; }

int net_scan_results(net_seen_t *out, int max) {
    xSemaphoreTake(lock, portMAX_DELAY);
    int n = (int)scan_count < max ? (int)scan_count : max;
    for (int i = 0; i < n; i++) {
        snprintf(out[i].ssid, sizeof(out[i].ssid), "%s", scan_list[i].ssid);
        out[i].rssi = scan_list[i].rssi;
        out[i].secured = scan_list[i].secured;
        out[i].saved = wl_find(&saved, scan_list[i].ssid) >= 0;
    }
    xSemaphoreGive(lock);
    return n;
}

// Scan from the Wi-Fi task (blocking, about 2 to 3 s). Fails while a join is in progress; the caller tries later.
static bool do_scan(void) {
    wifi_scan_config_t cfg = {.show_hidden = false};
    if (esp_wifi_scan_start(&cfg, true) != ESP_OK) return false;
    uint16_t n = SCAN_MAX;
    wifi_ap_record_t *rec = calloc(SCAN_MAX, sizeof(*rec));
    if (!rec) { esp_wifi_clear_ap_list(); return false; }
    esp_wifi_scan_get_ap_records(&n, rec);
    wl_seen_t seen[SCAN_MAX];
    for (int i = 0; i < n; i++) {
        snprintf(seen[i].ssid, sizeof(seen[i].ssid), "%s", (const char *)rec[i].ssid);
        seen[i].rssi = rec[i].rssi;
        seen[i].secured = rec[i].authmode != WIFI_AUTH_OPEN;
    }
    free(rec);
    size_t m = wl_tidy(seen, n);
    xSemaphoreTake(lock, portMAX_DELAY);
    memcpy(scan_list, seen, sizeof(seen[0]) * m);
    scan_count = m;
    xSemaphoreGive(lock);
    scan_done++;
    printf("NET scan: %d networks\n", (int)m);   // a count only: names stay out of the log
    return true;
}

void hosted_rpc_fresh(void); void hosted_link_restarted(void);   // hosted_rpc.c
void net_hosted_out_of_step(void) { link_failed = true; }   // hosted_rpc.c

// Its name and password, given to the co-processor before the radio starts: a hotspot that starts first and is named
// after is open, under a default name, in between.
static esp_err_t name_setup_hotspot(void) {
    wifi_config_t c = {0};
    snprintf((char *)c.ap.ssid, sizeof(c.ap.ssid), "%s", ap_name);
    snprintf((char *)c.ap.password, sizeof(c.ap.password), "%s", ap_key);
    c.ap.authmode = WIFI_AUTH_WPA2_PSK; c.ap.max_connection = 2; c.ap.channel = 1;
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);   // the config is refused in station mode
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &c);
    memset(&c, 0, sizeof(c));
    return err;
}

static void start_setup_hotspot(void) {
    if (setup_mode) return;
    if (esp_wifi_set_mode(WIFI_MODE_APSTA) == ESP_OK) {
        setup_mode = true;
        printf("NET setup hotspot %s at 192.168.4.1\n", ap_name);
    } else printf("NET setup hotspot failed\n");
}

static void stop_setup_hotspot(void) {
    if (!setup_mode) return;
    esp_wifi_set_mode(WIFI_MODE_STA);
    setup_mode = false;
    printf("NET setup hotspot closed\n");
}

static void join(void) {
    wifi_config_t c = {0};
    memcpy(c.sta.ssid, ssid, strlen(ssid));
    memcpy(c.sta.password, pass, strlen(pass));
    esp_wifi_disconnect();
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &c);
    memset(&c, 0, sizeof(c));
    if (err == ESP_OK) err = esp_wifi_connect();
    disconnected = false;
    snprintf(wifi_state, sizeof(wifi_state), "joining");
    printf("NET wifi joining \"%s\"%s\n", ssid, err == ESP_OK ? "" : " (connect refused)");
}

// The Wi-Fi supervisor: bring up the co-processor (retrying with backoff if it is missing or resets), join the
// known network, and open the setup hotspot when there is none or it cannot be joined.
static void wifi_task(void *arg) {
    int backoff = RETRY_MIN_S;
    // A network chosen on the screen, being tried; it goes on when the link to the co-processor restarts meanwhile.
    bool trying = false;
    TickType_t try_since = 0;
    char prev_ssid[33] = "", prev_pass[65] = "";
    for (;;) {
        hosted_rpc_fresh();
        link_failed = false; got_ip = false; setup_mode = false;
        snprintf(wifi_state, sizeof(wifi_state), "starting");
        publish(NET_STARTING);
        wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
        esp_err_t err = esp_wifi_init(&init);   // resets and probes the C6; fails within seconds if it is absent
        if (err == ESP_OK) err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
        if (err == ESP_OK) err = name_setup_hotspot();
        if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_STA);
        if (err == ESP_OK) err = esp_wifi_start();
        if (err != ESP_OK) {
            snprintf(wifi_state, sizeof(wifi_state), "co-processor error");
            printf("NET wifi start failed (%s); retry in %ds\n", esp_err_to_name(err), backoff);
            publish(NET_FAILED);
            esp_wifi_deinit();
            esp_hosted_deinit(); esp_hosted_init();
            vTaskDelay(pdMS_TO_TICKS(backoff * 1000));
            backoff = backoff * 2 > RETRY_MAX_S ? RETRY_MAX_S : backoff * 2;
            continue;
        }
        backoff = RETRY_MIN_S;
        int retry = RETRY_MIN_S;
        TickType_t since = xTaskGetTickCount(), next_try = 0, asked = since;
        bool was_connected = false;
        if (!ssid[0]) start_setup_hotspot(); else join();
        while (!link_failed) {
            if (xSemaphoreTake(creds_changed, pdMS_TO_TICKS(500)) == pdTRUE) {
                xSemaphoreTake(lock, portMAX_DELAY);
                bool have = want.pending, direct = want.direct;
                if (have) {
                    if (!direct && !trying) {   // remember the network to return to if this one fails
                        snprintf(prev_ssid, sizeof(prev_ssid), "%s", ssid);
                        snprintf(prev_pass, sizeof(prev_pass), "%s", pass);
                    }
                    snprintf(ssid, sizeof(ssid), "%s", want.ssid);
                    snprintf(pass, sizeof(pass), "%s", want.pass);
                    memset(&want, 0, sizeof(want));
                }
                xSemaphoreGive(lock);
                if (have) {
                    trying = !direct; try_since = xTaskGetTickCount();
                    got_ip = false; was_connected = false;
                    if (ssid[0]) join(); else { esp_wifi_disconnect(); start_setup_hotspot(); }
                    since = xTaskGetTickCount(); retry = RETRY_MIN_S; next_try = 0;
                }
            }
            TickType_t now = xTaskGetTickCount();
            if (scan_wanted && !trying && !(associated_at && !got_ip) && do_scan()) scan_wanted = false;
            if (got_ip) {
                if (!was_connected) {
                    was_connected = true; retry = RETRY_MIN_S;
                    snprintf(wifi_state, sizeof(wifi_state), "connected");
                    stop_setup_hotspot();
                    persist_current();
                    if (trying) {
                        trying = false;
                        memset(prev_pass, 0, sizeof(prev_pass));
                        xSemaphoreTake(lock, portMAX_DELAY);
                        join_result.state = NET_JOIN_OK;
                        snprintf(join_result.message, sizeof(join_result.message), "Connected");
                        xSemaphoreGive(lock);
                    }
                }
                wifi_ap_record_t info;
                if (esp_wifi_sta_get_ap_info(&info) == ESP_OK) { status_edit()->rssi = info.rssi; status_done(); }
                since = now;
                publish(NET_CONNECTED);
                vTaskDelay(pdMS_TO_TICKS(2000));
                continue;
            }
            if (was_connected) { was_connected = false; printf("NET wifi lost (reason %d)\n", last_reason); }
            // Not connected: nothing else asks the C6 anything while joining, so ask here, or a link that stands still
            // would go unnoticed (hosted_rpc.c counts the requests without an answer).
            if (now - asked > pdMS_TO_TICKS(5000)) { wifi_mode_t mode; esp_wifi_get_mode(&mode); asked = xTaskGetTickCount(); }
            // A network chosen on screen that does not work: say why, and go back to the one before.
            bool refused = disconnected && last_reason != WIFI_REASON_ASSOC_LEAVE;
            if (trying && (refused || now - try_since > pdMS_TO_TICKS(TRY_TIMEOUT_S * 1000))) {
                const char *why = refused ? wl_reason_text(last_reason) : wl_reason_text(0);
                printf("NET wifi could not join \"%s\": %s\n", ssid, why);
                xSemaphoreTake(lock, portMAX_DELAY);
                join_result.state = NET_JOIN_FAILED;
                snprintf(join_result.message, sizeof(join_result.message), "%s", why);
                xSemaphoreGive(lock);
                trying = false; disconnected = false;
                snprintf(ssid, sizeof(ssid), "%s", prev_ssid);
                snprintf(pass, sizeof(pass), "%s", prev_pass);
                memset(prev_pass, 0, sizeof(prev_pass));
                if (ssid[0]) join(); else { esp_wifi_disconnect(); start_setup_hotspot(); }
                since = now; retry = RETRY_MIN_S; next_try = 0;
                continue;
            }
            if (trying) { publish(NET_CONNECTING); continue; }
            // A failed or lost join: wait, then try again, waiting longer each time (5 s up to 60 s).
            if (ssid[0] && disconnected && !next_try) {
                disconnected = false;
                next_try = now + pdMS_TO_TICKS(retry * 1000);
                snprintf(wifi_state, sizeof(wifi_state), "retrying (reason %d)", last_reason);
            }
            if (next_try && (int32_t)(now - next_try) >= 0) {
                next_try = 0;
                retry = retry * 2 > RETRY_MAX_S ? RETRY_MAX_S : retry * 2;
                // Failing for a while and other networks are saved: join the strongest saved one in range.
                if (retry >= 20 && saved.count > 1 && do_scan()) {
                    xSemaphoreTake(lock, portMAX_DELAY);
                    int at = wl_pick(&saved, scan_list, scan_count);
                    if (at >= 0 && strcmp(saved.net[at].ssid, ssid)) {
                        snprintf(ssid, sizeof(ssid), "%s", saved.net[at].ssid);
                        snprintf(pass, sizeof(pass), "%s", saved.net[at].pass);
                        printf("NET wifi trying saved network \"%s\"\n", ssid);
                    }
                    xSemaphoreGive(lock);
                }
                join();
            }
            // Joined but no address (DHCP never answered): leave and join again through the retry above.
            TickType_t joined = associated_at;
            if (joined && now - joined > pdMS_TO_TICKS(NO_ADDRESS_S * 1000)) {
                associated_at = 0;
                printf("NET wifi joined but no address after %ds; joining again\n", NO_ADDRESS_S);
                esp_wifi_disconnect();
            }
            if (ssid[0] && now - since > pdMS_TO_TICKS(SETUP_AFTER_S * 1000)) start_setup_hotspot();
            publish(setup_mode ? NET_SETUP : ssid[0] ? NET_CONNECTING : NET_SETUP);
        }
        printf("NET wifi co-processor link lost; restarting it\n");
        hosted_link_restarted();
        got_ip = false; setup_mode = false;
        esp_wifi_stop(); esp_wifi_deinit();
        esp_hosted_deinit(); esp_hosted_init();
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}

void net_start(void) {
    creds_changed = xSemaphoreCreateBinary();
    lock = xSemaphoreCreateMutex();
    load_credentials();
    uint8_t mac[6];
    esp_efuse_mac_get_default(mac);
    snprintf(ap_name, sizeof(ap_name), "hapanel-%02X%02X%02X", mac[3], mac[4], mac[5]);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    sta = esp_netif_create_default_wifi_sta();
    ap = esp_netif_create_default_wifi_ap();
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(ESP_HOSTED_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    eth_start();
    xTaskCreate(wifi_task, "wifi", 6144, NULL, 5, NULL);
}
