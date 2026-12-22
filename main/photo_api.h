// "AGENT PHOTOS ...": the photos over the console, for assistants and scripts (docs/PHOTOS.md, docs/AGENT.md).
#pragma once
#include <stddef.h>
#include <stdint.h>

// One command: what follows PHOTOS. key: the session's, for what is read back (NULL: USB, as base64). data: the upload
// that ADD stores. Returns NULL (answered), or the ERR word.
const char *photo_api(const char *args, int fd, const uint8_t key[32], const uint8_t *data, size_t len);
