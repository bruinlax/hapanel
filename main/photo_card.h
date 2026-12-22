// The memory card slot (docs/PHOTOS.md, Memory card). Nothing here touches the slot's pins or its supply until the owner
// turns the card on in Settings > Photos: the pins come from the schematic of a sister board, not of this one.
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Built only with HAPANEL_SD_CARD=ON (tools/build.sh), until those pins are proven on a real board: without it no code for the
// slot is in the image, and there is no switch for it.
#ifdef HAPANEL_SD_CARD
#define PHOTO_CARD_BUILT true
#else
#define PHOTO_CARD_BUILT false
#endif
#define PHOTO_CARD_DIR "/card/photos"
typedef enum { CARD_OFF, CARD_NONE, CARD_READY, CARD_UNFORMATTED, CARD_FAILED } card_t;   // OFF: not in use. NONE: no answer from a card
card_t photo_card_open(void);      // looks for a card and mounts it. Takes up to a second
card_t photo_card_format(void);    // erases the card: only after a yes on the screen
void photo_card_close(void);       // unmounts, releases the pins and turns the supply off
bool photo_card_there(void);       // asks the card itself; false: it was taken out
bool photo_card_space(uint64_t *total, uint64_t *free_bytes);
void photo_card_test_pull(bool out);   // tests: as if it had been taken out
