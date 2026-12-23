/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SeqAdv project storage (contract: seqadv_store.h).
 *
 * The partition is a log of 4 KB sectors: a 44-byte header, then payload.
 * An "object" is a project slot (0..15) or the settings record (16). Every
 * save, delete or settings write makes a new version with a new generation.
 * A version counts only when all its sectors are there with valid headers;
 * the newest such version wins. Sector index 0 is written last, so the header
 * write of that sector is the single point at which a new version appears.
 * The stream's first bytes go to index count-1, its last bytes to index 0.
 *
 * A delete is a one-sector "tombstone" version. It is never erased while an
 * older complete version of its slot is still in flash.
 *
 * Sectors of current versions are never erased. All others (old versions,
 * aborted saves, other firmwares' data) are free. New sectors are taken in
 * ring order, for wear levelling.
 *
 * Generations are u32 and do not wrap: the flash wears out after some 1e7
 * sector writes. */
#include "seqadv_store.h"
#include <stddef.h>
#include <string.h>

enum { SECTORS = STORE_BYTES / STORE_SECTOR, HEADER = 44, PAYLOAD = STORE_SECTOR - HEADER,
       USABLE = SECTORS - (STORE_KEEP_TO - STORE_KEEP_FROM) / STORE_SECTOR,
       SETTINGS = STORE_SLOTS, OBJECTS = STORE_SLOTS + 1, NONE = 0xff, CHUNK = 256 };
enum { K_PROJECT = 1, K_SETTINGS, K_TOMBSTONE };
#define MAGIC 0x44415153u                               /* "SQAD" */
#define VERSION 1

struct header {
    uint32_t magic;
    uint8_t version, kind, slot, zero;
    uint32_t generation;
    uint16_t index, count;
    uint32_t bytes, total;              /* payload here / in the whole version */
    char name[STORE_NAME];
    uint32_t crc, header_crc;           /* of the payload / of all fields above */
};
_Static_assert(sizeof(struct header) == HEADER, "header layout");

/* RAM mirror of the headers, one per sector; obj == NONE: nothing of ours. */
static struct { uint32_t generation; uint8_t obj, kind, index, count; } table[SECTORS];
/* Current version of each object. live: its sectors must not be erased. */
static struct { uint32_t generation, size; uint8_t kind, live; } current[OBJECTS];
static char names[STORE_SLOTS][STORE_NAME + 1];
static struct store_flash dev;
static uint8_t buffer[CHUNK];
static uint32_t next_generation;
static unsigned cursor;
static uint8_t ready;
static struct {
    struct store_stream stream;
    uint32_t generation, left;
    char name[STORE_NAME];
    uint8_t reserved[(SECTORS + 7) / 8];
    uint8_t active, erased, obj, count, done, sector;
} save;

/* ---- flash access ---- */

static int in_bounds(uint32_t offset, uint32_t bytes)
{
    if (!bytes || bytes > STORE_BYTES || offset > STORE_BYTES - bytes) return 0;
    return offset + bytes <= STORE_KEEP_FROM || offset >= STORE_KEEP_TO;
}
/* THE ONLY PLACE that writes or erases. data == NULL: erase one sector. */
static int gate(uint32_t offset, const void *data, uint32_t bytes)
{
    if (!ready || !in_bounds(offset, bytes)) return -1;
    if (data) return dev.write(offset, data, bytes) ? -1 : 0;
    if (offset % STORE_SECTOR || bytes != STORE_SECTOR) return -1;
    return dev.erase(offset) ? -1 : 0;
}
static int flash_read(uint32_t offset, void *data, uint32_t bytes)
{
    if (!in_bounds(offset, bytes)) return -1;
    return dev.read(offset, data, bytes) ? -1 : 0;
}

static uint32_t crc32(uint32_t crc, const void *data, unsigned bytes)
{
    static const uint32_t nibble[16] = {
        0x00000000, 0x1db71064, 0x3b6e20c8, 0x26d930ac, 0x76dc4190, 0x6b6b51f4, 0x4db26158, 0x5005713c,
        0xedb88320, 0xf00f9344, 0xd6d6a3e8, 0xcb61b38c, 0x9b64c2b0, 0x86d3d2d4, 0xa00ae278, 0xbdbdf21c };
    const uint8_t *p = data;
    crc = ~crc;
    while (bytes--) {
        crc ^= *p++;
        crc = (crc >> 4) ^ nibble[crc & 15];
        crc = (crc >> 4) ^ nibble[crc & 15];
    }
    return ~crc;
}

/* ---- headers and versions ---- */

static int usable(unsigned s) { return in_bounds(s * STORE_SECTOR, STORE_SECTOR); }
static unsigned sectors_for(uint32_t total) { return total ? (total + PAYLOAD - 1) / PAYLOAD : 1; }
static uint32_t chunk_bytes(uint32_t total, unsigned chunk)     /* chunk: position in the stream */
{
    uint32_t left = total - chunk * PAYLOAD;
    return left < PAYLOAD ? left : PAYLOAD;
}
static int header_ok(const struct header *h)
{
    if (h->magic != MAGIC || h->version != VERSION || h->header_crc != crc32(0, h, offsetof(struct header, header_crc)))
        return 0;
    if (h->kind == K_SETTINGS) { if (h->slot || h->total > STORE_SETTINGS) return 0; }
    else if (h->kind == K_TOMBSTONE) { if (h->slot >= STORE_SLOTS || h->total) return 0; }
    else if (h->kind != K_PROJECT || h->slot >= STORE_SLOTS) return 0;
    if (!h->generation || h->total > (uint32_t)USABLE * PAYLOAD) return 0;
    return h->count == sectors_for(h->total) && h->index < h->count &&
           h->bytes == chunk_bytes(h->total, h->count - 1u - h->index);
}
/* Makes the RAM entry match what is in flash now. */
static void refresh(unsigned s)
{
    struct header h;
    table[s].obj = NONE;
    if (flash_read(s * STORE_SECTOR, &h, sizeof h)) { ready = 0; return; }
    if (!header_ok(&h)) return;
    table[s].obj = h.kind == K_SETTINGS ? SETTINGS : h.slot;
    table[s].kind = h.kind;
    table[s].index = (uint8_t)h.index;
    table[s].count = (uint8_t)h.count;
    table[s].generation = h.generation;
    if (h.generation >= next_generation) next_generation = h.generation + 1;
}
static int same_version(unsigned a, unsigned b)
{
    return table[a].obj == table[b].obj && table[a].generation == table[b].generation &&
           table[a].kind == table[b].kind && table[a].count == table[b].count;
}
static int complete(unsigned first)
{
    uint8_t seen[(SECTORS + 7) / 8] = { 0 };
    unsigned found = 0;
    for (unsigned s = 0; s < SECTORS; ++s) {
        unsigned i = table[s].index;
        if (table[s].obj == NONE || !same_version(first, s) || (seen[i / 8] & (1u << (i % 8)))) continue;
        seen[i / 8] |= (uint8_t)(1u << (i % 8));
        ++found;
    }
    return found == table[first].count;
}
/* Sector holding the newest complete version of obj older than `below`, or -1. */
static int newest(unsigned obj, uint32_t below)
{
    int best = -1;
    for (unsigned s = 0; s < SECTORS; ++s)
        if (table[s].obj == obj && !table[s].index && table[s].generation < below &&
            (best < 0 || table[s].generation > table[best].generation) && complete(s))
            best = (int)s;
    return best;
}
static void resolve(void)
{
    memset(current, 0, sizeof current);
    memset(names, 0, sizeof names);
    for (unsigned obj = 0; obj < OBJECTS && ready; ++obj) {
        int s = newest(obj, UINT32_MAX);
        struct header h;
        if (s < 0) continue;
        if (flash_read((uint32_t)s * STORE_SECTOR, &h, sizeof h)) { ready = 0; return; }
        current[obj].generation = table[s].generation;
        current[obj].kind = table[s].kind;
        current[obj].size = h.total;
        current[obj].live = table[s].kind != K_TOMBSTONE || newest(obj, table[s].generation) >= 0;
        if (obj < STORE_SLOTS && table[s].kind == K_PROJECT) memcpy(names[obj], h.name, STORE_NAME);
    }
}
static int exists(unsigned obj)
{
    return ready && current[obj].generation && current[obj].kind != K_TOMBSTONE;
}

/* ---- allocation ---- */

static int is_reserved(unsigned s) { return save.reserved[s / 8] & (1u << (s % 8)); }
static int is_free(unsigned s)
{
    unsigned obj = table[s].obj;
    if (!usable(s) || is_reserved(s)) return 0;
    return obj == NONE || !current[obj].live || table[s].generation != current[obj].generation;
}
static unsigned free_sectors(void)
{
    unsigned n = 0;
    for (unsigned s = 0; s < SECTORS; ++s) n += is_free(s) != 0;
    return n;
}
/* Sectors projects may not take, so that settings and deletes always work. */
static unsigned spare(void) { return current[SETTINGS].generation ? 1 : 2; }
static int take_free(void)
{
    for (unsigned i = 0; i < SECTORS; ++i) {
        unsigned s = (cursor + i) % SECTORS;
        if (is_free(s)) { cursor = (s + 1) % SECTORS; return (int)s; }
    }
    return -1;
}

int store_open(const struct store_flash *flash)
{
    uint32_t last = 0;
    unsigned last_index = 0;
    ready = 0;
    memset(&save, 0, sizeof save);
    memset(current, 0, sizeof current);
    memset(names, 0, sizeof names);
    for (unsigned s = 0; s < SECTORS; ++s) table[s].obj = NONE;
    next_generation = 1;
    cursor = 0;
    if (!flash || !flash->read || !flash->write || !flash->erase) return -1;
    dev = *flash;
    ready = 1;
    for (unsigned s = 0; s < SECTORS && ready; ++s) {
        if (!usable(s)) continue;
        refresh(s);
        if (table[s].obj == NONE) continue;
        /* Resume the ring after the sector written last. */
        if (table[s].generation > last || (table[s].generation == last && table[s].index < last_index)) {
            last = table[s].generation;
            last_index = table[s].index;
            cursor = (s + 1) % SECTORS;
        }
    }
    resolve();
    return ready ? 0 : -1;
}
int store_ready(void) { return ready; }

/* ---- writing ---- */

static void make_header(struct header *h, unsigned obj, unsigned kind, uint32_t generation,
                        unsigned index, uint32_t total, const char *name)
{
    unsigned count = sectors_for(total);
    memset(h, 0, sizeof *h);
    h->magic = MAGIC;
    h->version = VERSION;
    h->kind = (uint8_t)kind;
    h->slot = obj == SETTINGS ? 0 : (uint8_t)obj;
    h->generation = generation;
    h->index = (uint16_t)index;
    h->count = (uint16_t)count;
    h->total = total;
    h->bytes = chunk_bytes(total, count - 1 - index);
    if (name) memcpy(h->name, name, STORE_NAME);
}
static int write_header(unsigned s, struct header *h)
{
    h->header_crc = crc32(0, h, offsetof(struct header, header_crc));
    return gate(s * STORE_SECTOR, h, sizeof *h);
}
/* A whole one-sector version at once: settings record or tombstone. */
static int write_small(unsigned obj, unsigned kind, const void *data, unsigned bytes)
{
    struct header h;
    uint32_t generation = next_generation++;
    int s = take_free();
    if (s < 0) return -1;
    uint32_t at = (uint32_t)s * STORE_SECTOR;
    make_header(&h, obj, kind, generation, 0, bytes, NULL);
    h.crc = crc32(0, data, bytes);
    if (!gate(at, NULL, STORE_SECTOR) && (!bytes || !gate(at + HEADER, data, bytes)))
        (void)write_header((unsigned)s, &h);
    refresh((unsigned)s);
    resolve();
    /* What flash holds decides, not the error codes. */
    return ready && current[obj].generation == generation ? 0 : -1;
}

int store_save_begin(unsigned slot, const char *name, const struct store_stream *stream)
{
    if (!ready || save.active || slot >= STORE_SLOTS || !stream || !stream->read) return -1;
    if (stream->size > (uint32_t)USABLE * PAYLOAD) return -2;
    unsigned count = sectors_for(stream->size);
    if (count + spare() > free_sectors()) return -2;
    memset(&save, 0, sizeof save);
    save.stream = *stream;
    save.left = stream->size;
    save.obj = (uint8_t)slot;
    save.count = (uint8_t)count;
    save.generation = next_generation++;
    for (unsigned i = 0; name && i < STORE_NAME && name[i]; ++i) save.name[i] = name[i];
    unsigned first = 0;
    for (unsigned i = 0; i < count; ++i) {
        int s = take_free();
        if (s < 0) { store_save_cancel(); return -2; }
        if (!i) first = (unsigned)s;
        save.reserved[s / 8] |= (uint8_t)(1u << (s % 8));
    }
    save.sector = (uint8_t)first;
    save.active = 1;
    return 0;
}

/* Payload, then header, of the sector for the next part of the stream. */
static int program_sector(void)
{
    struct header h;
    uint32_t at = (uint32_t)save.sector * STORE_SECTOR;
    make_header(&h, save.obj, K_PROJECT, save.generation, save.count - 1u - save.done, save.stream.size, save.name);
    for (uint32_t done = 0; done < h.bytes; ) {
        uint32_t room = h.bytes - done < CHUNK ? h.bytes - done : CHUNK;
        uint32_t have = 0;
        while (have < room) {
            int n = save.stream.read(buffer + have, room - have);
            if (n <= 0 || (uint32_t)n > room - have) return -1;
            have += (uint32_t)n;
        }
        if (gate(at + HEADER + done, buffer, room)) return -1;
        h.crc = crc32(h.crc, buffer, room);
        done += room;
    }
    save.left -= h.bytes;
    /* The stream must end where it said it would. */
    if (!save.left && save.stream.read(buffer, 1) != 0) return -1;
    return write_header(save.sector, &h);
}
int store_save_step(void)
{
    if (!ready || !save.active) return -1;
    unsigned s = save.sector;
    int error, programmed = save.erased;
    if (!save.erased) {
        error = gate((uint32_t)s * STORE_SECTOR, NULL, STORE_SECTOR);
        refresh(s);
        save.erased = 1;
    } else {
        error = program_sector();
        refresh(s);
        save.erased = 0;
        ++save.done;
    }
    if (programmed && save.done == save.count) {        /* that was index 0 */
        uint32_t generation = save.generation;
        unsigned obj = save.obj;
        store_save_cancel();
        resolve();
        return ready && current[obj].generation == generation ? 0 : -1;
    }
    if (error || !ready) {
        store_save_cancel();
        resolve();
        return -1;
    }
    if (programmed) {
        do save.sector = (uint8_t)((save.sector + 1) % SECTORS);
        while (!is_reserved(save.sector));
    }
    return 1;
}
int store_saving(void) { return save.active; }
void store_save_cancel(void)
{
    save.active = 0;
    memset(save.reserved, 0, sizeof save.reserved);
}

/* ---- reading ---- */

/* One pass over the current version of obj, in stream order. write == NULL:
 * only check. Returns 0, -2 damaged, -3 refused. */
static int pass(unsigned obj, int (*write)(const uint8_t *, unsigned))
{
    uint32_t total = current[obj].size, generation = current[obj].generation;
    unsigned count = sectors_for(total);
    for (unsigned chunk = 0; chunk < count; ++chunk) {
        struct header h;
        unsigned s = 0;
        while (s < SECTORS && !(table[s].obj == obj && table[s].generation == generation &&
                                table[s].index == count - 1 - chunk)) ++s;
        if (s == SECTORS) return -2;
        uint32_t at = s * STORE_SECTOR, crc = 0;
        if (flash_read(at, &h, sizeof h) || !header_ok(&h) || h.total != total || h.generation != generation) return -2;
        for (uint32_t done = 0; done < h.bytes; ) {
            uint32_t n = h.bytes - done < CHUNK ? h.bytes - done : CHUNK;
            if (flash_read(at + HEADER + done, buffer, n)) return -2;
            crc = crc32(crc, buffer, n);
            if (write && write(buffer, n)) return -3;
            done += n;
        }
        if (crc != h.crc) return -2;
    }
    return 0;
}
int store_load(unsigned slot, int (*write)(const uint8_t *data, unsigned bytes))
{
    if (slot >= STORE_SLOTS || !exists(slot)) return -1;
    if (!write) return -3;
    int result = pass(slot, NULL);
    return result ? result : pass(slot, write);
}
int store_used(unsigned slot) { return slot < STORE_SLOTS && exists(slot); }
const char *store_name(unsigned slot) { return store_used(slot) ? names[slot] : ""; }
uint32_t store_size(unsigned slot) { return store_used(slot) ? current[slot].size : 0; }

int store_delete(unsigned slot)
{
    if (!ready || save.active || slot >= STORE_SLOTS) return -1;
    if (!exists(slot)) return 0;
    return write_small(slot, K_TOMBSTONE, NULL, 0);
}
uint32_t store_free(void)
{
    if (!ready) return 0;
    unsigned n = free_sectors(), keep = spare();
    return n > keep ? (uint32_t)(n - keep) * PAYLOAD : 0;
}

/* ---- settings ---- */

int store_settings_write(const void *data, unsigned bytes)
{
    if (!ready || !data || !bytes || bytes > STORE_SETTINGS) return -1;
    return write_small(SETTINGS, K_SETTINGS, data, bytes);
}
static uint8_t *settings_out;
static unsigned settings_room, settings_got;
static int settings_sink(const uint8_t *data, unsigned n)
{
    if (n > settings_room - settings_got) n = settings_room - settings_got;
    memcpy(settings_out + settings_got, data, n);
    settings_got += n;
    return 0;
}
int store_settings_read(void *data, unsigned bytes)
{
    if (!data || !exists(SETTINGS) || pass(SETTINGS, NULL)) return -1;
    settings_out = data;
    settings_room = bytes;
    settings_got = 0;
    if (pass(SETTINGS, settings_sink)) return -1;
    return (int)settings_got;
}
