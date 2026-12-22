#include "http_util.h"
#include <stdio.h>
#include <string.h>
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include <stdlib.h>

int http_post(const char *url, const char *content_type, const char *body, const char *bearer, char *resp,
              size_t resp_size) {
    esp_http_client_config_t cfg = {.url = url, .method = HTTP_METHOD_POST, .timeout_ms = 15000,
                                    .crt_bundle_attach = esp_crt_bundle_attach, .buffer_size = 2048};
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return -1;
    esp_http_client_set_header(c, "Content-Type", content_type);
    if (bearer) {
        char auth[1100];
        snprintf(auth, sizeof(auth), "Bearer %s", bearer);
        esp_http_client_set_header(c, "Authorization", auth);
        memset(auth, 0, sizeof(auth));
    }
    int status = -1;
    size_t len = strlen(body);
    if (esp_http_client_open(c, len) == ESP_OK && esp_http_client_write(c, body, len) == (int)len &&
        esp_http_client_fetch_headers(c) >= 0) {
        status = esp_http_client_get_status_code(c);
        size_t n = 0;
        while (resp && n + 1 < resp_size) {
            int r = esp_http_client_read(c, resp + n, resp_size - 1 - n);
            if (r <= 0) break;
            n += r;
        }
        if (resp && resp_size) resp[n] = 0;
    }
    esp_http_client_cleanup(c);
    return status;
}

int http_get_status(const char *url, const char *bearer) {
    esp_http_client_config_t cfg = {.url = url, .method = HTTP_METHOD_GET, .timeout_ms = 15000,
                                    .crt_bundle_attach = esp_crt_bundle_attach, .buffer_size = 2048};
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return -1;
    if (bearer) {
        char auth[1100];
        snprintf(auth, sizeof(auth), "Bearer %s", bearer);
        esp_http_client_set_header(c, "Authorization", auth);
        memset(auth, 0, sizeof(auth));
    }
    int status = -1;
    if (esp_http_client_open(c, 0) == ESP_OK && esp_http_client_fetch_headers(c) >= 0) {
        status = esp_http_client_get_status_code(c);
        char sink[256];
        while (esp_http_client_read(c, sink, sizeof(sink)) > 0) {}
    }
    esp_http_client_cleanup(c);
    return status;
}

int http_request(const char *method, const char *url, const char *content_type, const void *body, size_t len,
                 const char *bearer, int timeout_ms, char **resp, size_t *resp_len, size_t cap) {
    *resp = NULL; *resp_len = 0;
    esp_http_client_config_t cfg = {.url = url, .timeout_ms = timeout_ms, .crt_bundle_attach = esp_crt_bundle_attach,
                                    .buffer_size = 4096, .buffer_size_tx = 2048};
    cfg.method = !strcmp(method, "GET") ? HTTP_METHOD_GET : HTTP_METHOD_POST;
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return -1;
    if (content_type) esp_http_client_set_header(c, "Content-Type", content_type);
    if (bearer) {
        char auth[1100];
        snprintf(auth, sizeof(auth), "Bearer %s", bearer);
        esp_http_client_set_header(c, "Authorization", auth);
        memset(auth, 0, sizeof(auth));
    }
    int status = -1;
    size_t size = 16384;
    char *buf = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    if (buf && esp_http_client_open(c, body ? len : 0) == ESP_OK) {
        size_t sent = 0;
        while (body && sent < len) {   // in pieces: the upload can be large
            int w = esp_http_client_write(c, (const char *)body + sent, len - sent > 8192 ? 8192 : len - sent);
            if (w <= 0) break;
            sent += w;
        }
        if ((!body || sent == len) && esp_http_client_fetch_headers(c) >= 0) {
            status = esp_http_client_get_status_code(c);
            size_t n = 0;
            for (;;) {
                if (n + 4096 + 1 > size && size < cap) {
                    size_t bigger = size * 2 > cap ? cap : size * 2;
                    char *b = heap_caps_realloc(buf, bigger, MALLOC_CAP_SPIRAM);
                    if (!b) break;
                    buf = b; size = bigger;
                }
                if (n + 1 >= size) break;   // cut at cap
                int r = esp_http_client_read(c, buf + n, size - 1 - n);
                if (r <= 0) break;
                n += r;
            }
            buf[n] = 0;
            *resp_len = n;
        }
    }
    esp_http_client_cleanup(c);
    if (status < 0) { free(buf); buf = NULL; }
    *resp = buf;
    return status;
}
