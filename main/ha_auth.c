#include "esp_attr.h"
#include "ha_auth.h"
#include "oauth.h"
#include "ha_msg.h"
#include "http_util.h"
#include "store.h"
#include "status.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static SemaphoreHandle_t lock;
static char base[128], client_id[160];
static char pending_base[128], pending_client[160], pending_state[33];
static int64_t pending_at;
static EXT_RAM_BSS_ATTR char access[1024];
static int64_t access_expires_us;
static bool long_lived;   // signed in with a long-lived access token (no refresh)

static void set_state(ha_state_t st, const char *err) {
    status_t *s = status_edit();
    s->ha = st;
    snprintf(s->ha_url, sizeof(s->ha_url), "%s", base);
    snprintf(s->ha_error, sizeof(s->ha_error), "%s", err ? err : "");
    status_done();
}

void ha_auth_init(void) {
    lock = xSemaphoreCreateMutex();
    char refresh[512];
    if (store_get_str("ha_url", base, sizeof(base)) && store_get_str("ha_client", client_id, sizeof(client_id)) &&
        store_get_str("ha_refresh", refresh, sizeof(refresh)))
        set_state(HA_CONNECTING, NULL);
    else if (base[0] && store_get_str("ha_llat", access, sizeof(access))) {
        long_lived = true;
        set_state(HA_CONNECTING, NULL);
    }
    else {
        base[0] = 0;
        set_state(HA_NOT_SET, NULL);
    }
    memset(refresh, 0, sizeof(refresh));
}

bool ha_auth_configured(void) {
    char refresh[512];
    bool ok = base[0] && (long_lived || store_get_str("ha_refresh", refresh, sizeof(refresh)));
    memset(refresh, 0, sizeof(refresh));
    return ok;
}

bool ha_auth_base(char *out, size_t size) {
    xSemaphoreTake(lock, portMAX_DELAY);
    bool ok = base[0] && (size_t)snprintf(out, size, "%s", base) < size;
    xSemaphoreGive(lock);
    return ok;
}

bool ha_auth_begin(const char *ha_typed, const char *signin_typed, const char *device_base, char *authorize_url,
                   size_t size, const char **why) {
    char url[128], signin[128], cid[160], redirect[192];
    if (!ha_url_normalize(ha_typed, url, sizeof(url))) { *why = "That does not look like a Home Assistant address."; return false; }
    if (signin_typed && signin_typed[0]) {
        if (!ha_url_normalize(signin_typed, signin, sizeof(signin))) { *why = "That does not look like a sign-in address."; return false; }
    } else snprintf(signin, sizeof(signin), "%s", url);
    snprintf(cid, sizeof(cid), "%s/", device_base);
    snprintf(redirect, sizeof(redirect), "%s/auth/callback", device_base);
    uint8_t r[16];
    esp_fill_random(r, sizeof(r));
    xSemaphoreTake(lock, portMAX_DELAY);
    for (int i = 0; i < 16; i++) sprintf(pending_state + 2 * i, "%02x", r[i]);
    snprintf(pending_base, sizeof(pending_base), "%s", url);
    snprintf(pending_client, sizeof(pending_client), "%s", cid);
    pending_at = esp_timer_get_time();
    // The browser signs in at the sign-in address; the panel exchanges the code at its own address. Both are the
    // same Home Assistant, so the code is valid at either.
    bool ok = oauth_authorize_url(signin, cid, redirect, pending_state, authorize_url, size);
    xSemaphoreGive(lock);
    if (!ok) *why = "Address too long.";
    else {
        status_t *s = status_edit(); s->ha = HA_SIGNING_IN; status_done();
    }
    return ok;
}

// POST to <base>/auth/token. The reply holds tokens: parsed here, never logged.
static bool token_request(const char *b, const char *body, oauth_token_t *t, int *http) {
    char url[160];
    snprintf(url, sizeof(url), "%s/auth/token", b);
    char *resp = malloc(3072);
    if (!resp) return false;
    *http = http_post(url, "application/x-www-form-urlencoded", body, NULL, resp, 3072);
    bool ok = *http == 200 && oauth_parse_token(resp, t);
    if (*http >= 400) oauth_parse_token(resp, t);   // for t->error
    memset(resp, 0, 3072);
    free(resp);
    return ok;
}

bool ha_auth_finish(const char *code, const char *state, const char **why) {
    xSemaphoreTake(lock, portMAX_DELAY);
    bool match = pending_state[0] && !strcmp(state, pending_state) && esp_timer_get_time() - pending_at < 15 * 60 * 1000000LL;
    char b[128], cid[160];
    snprintf(b, sizeof(b), "%s", pending_base);
    snprintf(cid, sizeof(cid), "%s", pending_client);
    if (match) pending_state[0] = 0;   // one use
    xSemaphoreGive(lock);
    if (!match) { *why = "This sign-in link is old or was not started here. Start again."; return false; }
    char body[400];
    if (!oauth_code_body(code, cid, body, sizeof(body))) { *why = "Bad reply from Home Assistant."; return false; }
    oauth_token_t *t = calloc(1, sizeof(*t));
    if (!t) { *why = "Out of memory."; return false; }
    int http = 0;
    bool ok = token_request(b, body, t, &http);
    memset(body, 0, sizeof(body));
    if (ok && !t->refresh_token[0]) ok = false;
    if (ok) {
        esp_err_t err = store_set_str("ha_url", b);
        if (err == ESP_OK) err = store_set_str("ha_client", cid);
        if (err == ESP_OK) err = store_set_str("ha_refresh", t->refresh_token);
        if (err == ESP_OK) store_erase("ha_llat");
        if (err != ESP_OK) { ok = false; *why = "Could not save the sign-in on the device."; }
        else {
            xSemaphoreTake(lock, portMAX_DELAY);
            snprintf(base, sizeof(base), "%s", b);
            snprintf(client_id, sizeof(client_id), "%s", cid);
            snprintf(access, sizeof(access), "%s", t->access_token);
            access_expires_us = esp_timer_get_time() + (int64_t)t->expires_in * 1000000;
            long_lived = false;
            xSemaphoreGive(lock);
            set_state(HA_CONNECTING, NULL);
            printf("HA signed in to %s\n", b);
        }
    } else {
        *why = http < 0 ? "The device could not reach Home Assistant at that address." : "Home Assistant refused the sign-in.";
        printf("HA sign-in failed: http %d %s\n", http, t->error);
        set_state(HA_AUTH_FAILED, http < 0 ? "unreachable" : "refused");
    }
    memset(t, 0, sizeof(*t));
    free(t);
    return ok;
}

bool ha_auth_token(char *out, size_t size) {
    xSemaphoreTake(lock, portMAX_DELAY);
    if (!base[0]) { xSemaphoreGive(lock); return false; }
    if (long_lived) {
        bool ok = access[0] && (size_t)snprintf(out, size, "%s", access) < size;
        xSemaphoreGive(lock);
        return ok;
    }
    if (access[0] && esp_timer_get_time() < access_expires_us - 60 * 1000000LL) {
        bool ok = (size_t)snprintf(out, size, "%s", access) < size;
        xSemaphoreGive(lock);
        return ok;
    }
    char b[128], cid[160], refresh[512], body[800];
    snprintf(b, sizeof(b), "%s", base);
    snprintf(cid, sizeof(cid), "%s", client_id);
    xSemaphoreGive(lock);
    if (!store_get_str("ha_refresh", refresh, sizeof(refresh))) return false;
    bool built = oauth_refresh_body(refresh, cid, body, sizeof(body));
    memset(refresh, 0, sizeof(refresh));
    if (!built) return false;
    oauth_token_t *t = calloc(1, sizeof(*t));
    if (!t) return false;
    int http = 0;
    bool ok = token_request(b, body, t, &http);
    memset(body, 0, sizeof(body));
    if (ok) {
        xSemaphoreTake(lock, portMAX_DELAY);
        snprintf(access, sizeof(access), "%s", t->access_token);
        access_expires_us = esp_timer_get_time() + (int64_t)t->expires_in * 1000000;
        ok = (size_t)snprintf(out, size, "%s", access) < size;
        xSemaphoreGive(lock);
    } else if (http == 400 || http == 401 || http == 403) {
        // The refresh token was revoked (the person removed it in their Home Assistant profile): sign in again.
        printf("HA refresh refused (http %d %s); sign in again\n", http, t->error);
        set_state(HA_AUTH_FAILED, "sign in again");
    } else {
        printf("HA refresh failed (http %d)\n", http);
        set_state(HA_UNREACHABLE, "unreachable");
    }
    memset(t, 0, sizeof(*t));
    free(t);
    return ok;
}

void ha_auth_token_rejected(void) {
    if (long_lived) {   // nothing to refresh: the person has to make a new token or sign in
        set_state(HA_AUTH_FAILED, "token refused");
        return;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    memset(access, 0, sizeof(access));
    access_expires_us = 0;
    xSemaphoreGive(lock);
}

bool ha_auth_set_token(const char *ha_typed, const char *token, const char **why) {
    char url[128];
    if (!ha_url_normalize(ha_typed, url, sizeof(url))) { *why = "That does not look like a Home Assistant address."; return false; }
    size_t n = strlen(token);
    bool chars_ok = n >= 20 && n < sizeof(access);
    for (size_t i = 0; chars_ok && i < n; i++) {
        char c = token[i];
        chars_ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
    }
    if (!chars_ok) { *why = "That does not look like an access token."; return false; }
    char api[160];
    snprintf(api, sizeof(api), "%s/api/", url);
    int http = http_get_status(api, token);
    if (http < 0) { *why = "The device could not reach Home Assistant at that address."; return false; }
    if (http != 200 && http != 201) { *why = "Home Assistant refused that token."; printf("HA token check: http %d\n", http); return false; }
    if (store_set_str("ha_url", url) != ESP_OK || store_set_str("ha_llat", token) != ESP_OK) {
        *why = "Could not save the sign-in on the device."; return false;
    }
    store_erase("ha_refresh");
    store_erase("ha_client");
    xSemaphoreTake(lock, portMAX_DELAY);
    snprintf(base, sizeof(base), "%s", url);
    client_id[0] = 0;
    snprintf(access, sizeof(access), "%s", token);
    long_lived = true;
    xSemaphoreGive(lock);
    set_state(HA_CONNECTING, NULL);
    printf("HA signed in to %s with an access token\n", url);
    return true;
}

void ha_auth_sign_out(void) {
    store_erase("ha_llat");
    store_erase("ha_refresh");
    store_erase("ha_client");
    store_erase("ha_url");
    xSemaphoreTake(lock, portMAX_DELAY);
    memset(access, 0, sizeof(access));
    base[0] = client_id[0] = 0;
    long_lived = false;
    xSemaphoreGive(lock);
    set_state(HA_NOT_SET, NULL);
    printf("HA signed out\n");
}
