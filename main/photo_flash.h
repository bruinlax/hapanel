// A few files in a flash partition of their own, made so that a power cut at any moment leaves every file that was there
// before it. Pure (the flash is three functions): host-tested, with the power cut at every single step.
//
// Why not FAT: it keeps the list of all files in a few 4 KB sectors that it erases and writes again in place, and a cut
// between the two loses them all.
//
// Every 4 KB sector starts with a header: which file it belongs to and which part of it this is. A file exists only
// once its first sector's header is written, and that is written last, after the rest was read back and matched. A file
// is deleted by erasing that first sector. Sectors without a file are free. New files go on from where the last one
// ended, so that all of the flash wears alike.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PF_SECTOR 4096
#define PF_NAME 41
#define PF_SECTORS_MAX 256
#define PF_FILES_MAX 64

typedef struct {   // `at`: bytes from the start of the partition. Writes are at 4-byte places, in 4-byte lengths.
    void *ctx;
    bool (*read)(void *ctx, uint32_t at, void *to, size_t n);
    bool (*write)(void *ctx, uint32_t at, const void *from, size_t n);
    bool (*erase)(void *ctx, uint32_t at);   // one sector
} pf_dev_t;

typedef struct { uint32_t id, size, extra; uint16_t count; char name[PF_NAME]; } pf_file_t;   // extra: the caller's (the photo's size)
typedef struct {
    pf_dev_t dev;
    int sectors, n_files, cursor;
    uint32_t next_id;
    uint32_t owner[PF_SECTORS_MAX];   // the file a sector belongs to; 0: free
    uint16_t part[PF_SECTORS_MAX];
    pf_file_t file[PF_FILES_MAX];     // the oldest first
} pf_t;

void pf_mount(pf_t *f, const pf_dev_t *dev, int sectors, uint32_t anywhere);   // anywhere: a random number, where to start writing
int pf_find(const pf_t *f, const char *name);             // its place in file[], or -1
int pf_sectors_for(size_t size);
int pf_free_sectors(const pf_t *f);
// Adds a file, or replaces the one of that name (both are there until the new one is complete). False: no room, or the
// flash failed; then nothing has changed.
bool pf_put(pf_t *f, const char *name, uint32_t extra, const uint8_t *data, size_t size);
bool pf_read(const pf_t *f, int i, uint8_t *to);          // file[i].size bytes; false: it does not match its checksum
bool pf_delete(pf_t *f, int i);
