#include "photo_flash.h"
#include <string.h>

#define MAGIC 0x31465048u   // "HPF1"
#define HEAD 32
#define FIRST_DATA (HEAD + 48)   // the first sector has the name too
typedef struct {
    uint32_t magic, id;
    uint16_t part, count;        // count, size, extra, crc: in the first sector
    uint32_t size, extra, crc;
    uint32_t name_crc, head_crc;
} head_t;
_Static_assert(sizeof(head_t) == HEAD, "header");

static uint32_t crc32(uint32_t c, const void *p, size_t n) {
    static const uint32_t t[16] = {0, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
                                   0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c};
    c = ~c;
    for (const uint8_t *b = p; n--; b++) { c ^= *b; c = c >> 4 ^ t[c & 15]; c = c >> 4 ^ t[c & 15]; }
    return ~c;
}
static size_t room(int part) { return PF_SECTOR - (part ? HEAD : FIRST_DATA); }
static uint32_t data_at(int sector, int part) { return (uint32_t)sector * PF_SECTOR + (part ? HEAD : FIRST_DATA); }

int pf_sectors_for(size_t size) { return size <= room(0) ? 1 : 1 + (int)((size - room(0) + room(1) - 1) / room(1)); }
int pf_free_sectors(const pf_t *f) {
    int n = 0;
    for (int i = 0; i < f->sectors; i++) n += !f->owner[i];
    return n;
}
int pf_find(const pf_t *f, const char *name) {
    for (int i = 0; i < f->n_files; i++) if (!strcmp(f->file[i].name, name)) return i;
    return -1;
}
static int sector_of(const pf_t *f, uint32_t id, int part) {
    for (int i = 0; i < f->sectors; i++) if (f->owner[i] == id && f->part[i] == part) return i;
    return -1;
}

static void forget(pf_t *f, int i) {   // in memory only
    for (int s = 0; s < f->sectors; s++) if (f->owner[s] == f->file[i].id) f->owner[s] = 0;
    memmove(f->file + i, f->file + i + 1, (--f->n_files - i) * sizeof(pf_file_t));
}

bool pf_delete(pf_t *f, int i) {
    int s = sector_of(f, f->file[i].id, 0);
    if (s < 0 || !f->dev.erase(f->dev.ctx, (uint32_t)s * PF_SECTOR)) return false;
    forget(f, i);
    return true;
}

// The file's bytes, to `to` when there is one, against its checksum.
static bool walk(const pf_t *f, const pf_file_t *file, uint8_t *to) {
    uint8_t buf[256];
    head_t h = {0};
    size_t at = 0;
    uint32_t c = 0;
    for (int p = 0; p < file->count; p++) {
        int s = sector_of(f, file->id, p);
        if (s < 0 || (!p && !f->dev.read(f->dev.ctx, (uint32_t)s * PF_SECTOR, &h, HEAD))) return false;
        size_t n = file->size - at < room(p) ? file->size - at : room(p);
        for (size_t off = 0, k; off < n; off += k, at += k) {
            k = n - off < sizeof(buf) ? n - off : sizeof(buf);
            if (!f->dev.read(f->dev.ctx, data_at(s, p) + off, buf, k)) return false;
            c = crc32(c, buf, k);
            if (to) memcpy(to + at, buf, k);
        }
    }
    return at == file->size && c == h.crc;
}
bool pf_read(const pf_t *f, int i, uint8_t *to) { return walk(f, &f->file[i], to); }

void pf_mount(pf_t *f, const pf_dev_t *dev, int sectors, uint32_t anywhere) {
    memset(f, 0, sizeof(*f));
    f->dev = *dev;
    f->sectors = sectors > PF_SECTORS_MAX ? PF_SECTORS_MAX : sectors;
    f->next_id = 1;
    f->cursor = f->sectors ? anywhere % f->sectors : 0;
    for (int s = 0; s < f->sectors; s++) {
        head_t h;
        char name[48];
        if (!dev->read(dev->ctx, (uint32_t)s * PF_SECTOR, &h, HEAD) || h.magic != MAGIC || !h.id || h.head_crc != crc32(0, &h, HEAD - 4)) continue;
        if (h.id >= f->next_id) f->next_id = h.id + 1;
        if (h.part) { f->owner[s] = h.id; f->part[s] = h.part; continue; }
        if (!dev->read(dev->ctx, (uint32_t)s * PF_SECTOR + HEAD, name, sizeof(name)) || h.name_crc != crc32(0, name, sizeof(name)) ||
            memchr(name, 0, PF_NAME) == NULL || h.count != pf_sectors_for(h.size) || f->n_files == PF_FILES_MAX) continue;
        f->owner[s] = h.id; f->part[s] = 0;
        int at = f->n_files++;   // by id: the oldest first
        while (at > 0 && f->file[at - 1].id > h.id) { f->file[at] = f->file[at - 1]; at--; }
        f->file[at] = (pf_file_t){.id = h.id, .size = h.size, .extra = h.extra, .count = h.count};
        strcpy(f->file[at].name, name);
    }
    for (int i = 0; i < f->n_files;) {   // the power went while it was being deleted: it is gone
        if (walk(f, &f->file[i], NULL)) i++; else forget(f, i);
    }
    for (int i = 0; i < f->n_files; i++)   // the power went between a replacement and the end of the old one: the newer stays
        for (int j = 0; j < i; j++)
            if (!strcmp(f->file[j].name, f->file[i].name)) { if (!pf_delete(f, j)) forget(f, j); i--; break; }
    for (int s = 0; s < f->sectors; s++) {   // parts of a file that was never finished, or is deleted
        bool of_file = false;
        for (int i = 0; i < f->n_files; i++) of_file |= f->file[i].id == f->owner[s];
        if (!of_file) f->owner[s] = 0;
    }
}

static bool write_part(pf_t *f, int s, int part, const uint8_t *data, size_t n) {   // the data, not the header
    uint32_t at = data_at(s, part);
    uint8_t buf[256];
    if (!f->dev.erase(f->dev.ctx, (uint32_t)s * PF_SECTOR)) return false;
    for (size_t off = 0; off < n; off += sizeof(buf)) {
        size_t k = n - off < sizeof(buf) ? n - off : sizeof(buf);
        memset(buf, 0xFF, sizeof(buf));
        memcpy(buf, data + off, k);
        if (!f->dev.write(f->dev.ctx, at + off, buf, (k + 3) & ~(size_t)3)) return false;
        if (!f->dev.read(f->dev.ctx, at + off, buf, k) || memcmp(buf, data + off, k)) return false;
    }
    return true;
}
static bool write_head(pf_t *f, int s, head_t *h) {
    h->head_crc = crc32(0, h, HEAD - 4);
    head_t back;
    return f->dev.write(f->dev.ctx, (uint32_t)s * PF_SECTOR, h, HEAD) && f->dev.read(f->dev.ctx, (uint32_t)s * PF_SECTOR, &back, HEAD) && !memcmp(&back, h, HEAD);
}

bool pf_put(pf_t *f, const char *name, uint32_t extra, const uint8_t *data, size_t size) {
    int need = pf_sectors_for(size), old = pf_find(f, name);
    if (strlen(name) >= PF_NAME || need > pf_free_sectors(f) || (f->n_files == PF_FILES_MAX && old < 0)) return false;
    uint32_t id = f->next_id++;
    int first = -1, s = f->cursor;
    bool ok = true;
    for (int p = 0; ok && p < need; p++) {
        while (f->owner[s]) s = (s + 1) % f->sectors;
        f->owner[s] = id; f->part[s] = p;
        size_t at = p ? room(0) + (p - 1) * room(1) : 0, n = size - at < room(p) ? size - at : room(p);
        ok = write_part(f, s, p, data + at, n);
        if (p) ok = ok && write_head(f, s, &(head_t){.magic = MAGIC, .id = id, .part = p});
        else first = s;
    }
    if (ok) {
        char padded[48] = "";
        strcpy(padded, name);
        head_t h = {.magic = MAGIC, .id = id, .count = need, .size = size, .extra = extra, .crc = crc32(0, data, size), .name_crc = crc32(0, padded, sizeof(padded))};
        ok = f->dev.write(f->dev.ctx, (uint32_t)first * PF_SECTOR + HEAD, padded, sizeof(padded)) && write_head(f, first, &h);
        if (!ok) f->dev.erase(f->dev.ctx, (uint32_t)first * PF_SECTOR);   // it may be readable after all
    }
    if (!ok) {
        for (int i = 0; i < f->sectors; i++) if (f->owner[i] == id) f->owner[i] = 0;
        f->cursor = (s + 1) % f->sectors;   // not the same place again
        return false;
    }
    f->cursor = (s + 1) % f->sectors;
    if (old >= 0 && !pf_delete(f, old)) forget(f, old);
    pf_file_t *n = &f->file[f->n_files++];
    *n = (pf_file_t){.id = id, .size = size, .extra = extra, .count = need};
    strcpy(n->name, name);
    return true;
}
