/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SeqAdv project storage: 16 project slots in the user flash partition, as
 * a small log of 4 KB sectors. Pure C; flash access through callbacks, so it
 * is tested on a PC with simulated power cuts. Control task only.
 *
 * NEVER touched, whatever happens: partition offsets 0x44000..0x45FFF
 * (absolute 0xC0000..0xC1FFF: the unit's factory calibration and Bluetooth
 * pairing) and anything at or beyond STORE_BYTES. */
#ifndef SEQADV_STORE_H
#define SEQADV_STORE_H
#include <stdint.h>
enum { STORE_SLOTS = 16, STORE_SECTOR = 4096, STORE_BYTES = 0x83000,
       STORE_KEEP_FROM = 0x44000, STORE_KEEP_TO = 0x46000, STORE_NAME = 12 };
struct store_flash {                    /* 0 = success; offsets inside the user partition */
    int (*read)(uint32_t offset, void *data, uint32_t bytes);
    int (*write)(uint32_t offset, const void *data, uint32_t bytes);
    int (*erase)(uint32_t offset);      /* one sector */
};
/* Scans every usable sector's header. Returns 0, or -1 when flash cannot be read (then everything below fails safely). */
int store_open(const struct store_flash *flash);
int store_ready(void);
/* Data source/sink of a project: the engine's and the UI's save streams. read: up to room bytes, 0 at the end, negative on error. */
struct store_stream { uint32_t size; int (*read)(uint8_t *data, unsigned room); };
/* Saving in small slices, so the UI stays alive: begin, then step until it
 * returns something other than 1. One step erases or programs at most one sector. The previous version stays valid
 * until the new one is complete (a power cut leaves either the old or the new project). */
int store_save_begin(unsigned slot, const char *name, const struct store_stream *stream);  /* 0; -1 busy/invalid; -2 no room */
int store_save_step(void);              /* 1 more to do, 0 finished, negative failed (old version still valid) */
int store_saving(void);
void store_save_cancel(void);
/* Loading: checks the CRC of every sector first; only then data is passed to write (0 = ok, else abort). */
int store_load(unsigned slot, int (*write)(const uint8_t *data, unsigned bytes));  /* 0; -1 empty; -2 damaged; -3 the sink refused it */
int store_used(unsigned slot);
const char *store_name(unsigned slot);  /* "" when empty */
uint32_t store_size(unsigned slot);
/* Atomic too. 0 = the slot is now empty (also if it already was); -1 busy
 * (a save is running), invalid or flash error. */
int store_delete(unsigned slot);
/* Bytes that can still be stored, in steps of 4052. A save needs room for the
 * new version beside the old one. One or two sectors are held back for settings
 * and deletes; a deleted slot may keep one sector until it is saved again or
 * its old versions have been overwritten. */
uint32_t store_free(void);
/* Small settings record (last used slot, global settings), same guarantees.
 * write: 1..STORE_SETTINGS bytes, 0 or -1; allowed while a save is running. */
enum { STORE_SETTINGS = 256 };
int store_settings_write(const void *data, unsigned bytes);
int store_settings_read(void *data, unsigned bytes);    /* bytes read, or -1 */
#endif
