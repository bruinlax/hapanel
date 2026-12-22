// What tailnet.c reads from people and servers. No hardware: tested on the host (test/run.sh).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// "https://headscale.example.com/" -> "headscale.example.com"; nothing -> "". False with *why.
bool tailnet_parse_control(const char *in, char *host, size_t size, const char **why);
bool tailnet_key_ok(const char *key, size_t size);              // could be an auth key, and fits in size
bool tailnet_parse_server_key(const char *json, uint8_t key[32]);   // the answer to https://<host>/key
