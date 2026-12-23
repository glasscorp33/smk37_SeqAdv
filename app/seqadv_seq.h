/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SeqAdv sequencer engine (v2): 16 sequences x 16 tracks of 1..128 steps at
 * 96 PPQN, kept as events in one shared pool.
 * Pure C without hardware or SDK headers, so it also runs in host tests.
 * The caller supplies the time base (one seq_tick per 96 PPQN tick) and the
 * outputs (struct seq_out). Control task only on the device: no locking, no
 * allocation, no I/O, bounded work per tick.
 *
 * Vocabulary: a PATTERN is one track of one sequence (tr, sq). */
#ifndef SEQADV_SEQ_H
#define SEQADV_SEQ_H
#include <stdint.h>

enum { SEQ_TRACKS = 16, SEQ_SEQUENCES = 16, SEQ_STEPS = 128, SEQ_EVENTS = 12288, SEQ_NAME = 12,
       SEQ_CHAIN = 16, SEQ_SONG = 64, SEQ_SLOTS = 40 };
enum { SEQ_PPQN = 96, SEQ_STEP_TICKS = 24, SEQ_BAR_TICKS = 384 };
enum { SEQ_PORT_DIN = 1, SEQ_PORT_USB = 2, SEQ_PORT_BLE = 4, SEQ_PORTS_ALL = 7 };
enum { SEQ_SCENES = 16, SEQ_STEP_NOTES = 16, SEQ_STEP_LOCKS = 64 };    /* per step; bounds the work of a tick */
enum { SEQ_NIL = 0xffff };              /* no event */
enum { SEQ_VOICES = 96 };               /* sounding or repeating notes, all tracks together */

/* ---- Events ---- (8 bytes; 98 KB for the pool)
 * note < 128: a note. note >= 128: a control lock, slot = note - 128:
 *   slot 0..31 knob (bank * 8 + knob), 32..35 fader, 36 pitch wheel,
 *   37 mod wheel, 38..39 reserved. Its value 0..127 is in `velocity`.
 * Locks with cond bit 0 set REVERT: at the first later step without a lock
 * for that slot the control goes back to its base value (out.control with
 * value -1). With bit 0 clear they HOLD (recorded movements).
 * Lists are sorted by step; inside a step: locks before notes.
 * Locks run on muted tracks too. A REVERT lock follows the swing of its step;
 * no lock follows a note nudged early. Notes nudged ahead of step 0 sound on
 * the downbeat when playback or a pattern has just started. */
struct seq_event {
    uint16_t next;
    uint8_t step;           /* bits 0..6 step, bit 7 FRESH: just recorded, skip until it has been passed once */
    uint8_t note;
    uint8_t velocity;       /* notes 1..127; locks: value 0..127 */
    uint8_t gate;           /* coded length, seq_gate_ticks() */
    uint8_t timing;         /* bits 0..5: nudge + 32 (ticks -24..+23), bits 6..7: ratchet - 1 (1..4 hits).
                             * For locks the whole byte is the tick offset 0..95 (below the rate) */
    uint8_t cond;           /* notes: SEQ_COND_*, locks: bit 0 REVERT */
};
/* Gate code: 0..96 = ticks (0 is played as 1), 97..255 = 96 + (code - 96) * 12 ticks (up to 2004, over 5 bars). */
unsigned seq_gate_ticks(unsigned code);
unsigned seq_gate_code(unsigned ticks);     /* nearest code, 1..255 */

/* Trig condition of a note. 0..100: chance in percent (100 = always).
 * Then named conditions in this order (used by the UI as one list): */
enum { SEQ_COND_ALWAYS = 100, SEQ_COND_FILL = 101, SEQ_COND_NOT_FILL, SEQ_COND_FIRST, SEQ_COND_NOT_FIRST,
       SEQ_COND_PRE, SEQ_COND_NOT_PRE,          /* result of the last conditional note played on this track */
       SEQ_COND_1_2, SEQ_COND_2_2, SEQ_COND_1_3, SEQ_COND_2_3, SEQ_COND_3_3,
       SEQ_COND_1_4, SEQ_COND_2_4, SEQ_COND_3_4, SEQ_COND_4_4, SEQ_COND_1_8, SEQ_COND_8_8, SEQ_COND_LAST = SEQ_COND_8_8 };

struct seq_pattern { uint16_t head, count; uint8_t length, rate; };    /* length 1..128; rate = ticks per step */

struct seq_track {
    uint8_t channel;        /* 0..15 */
    uint8_t ports;          /* SEQ_PORT_* */
    uint8_t flags;          /* SEQ_FLAG_* */
    uint8_t colour;         /* 0..15 */
    uint8_t pad_base;       /* drum: note of lane 0 */
    uint8_t arp;            /* used by the UI only, saved with the track */
    uint16_t lane_mutes;    /* drum: bit n mutes note pad_base + n */
    char name[SEQ_NAME + 1];
};
enum { SEQ_FLAG_MUTED = 1, SEQ_FLAG_DRUM = 2, SEQ_FLAG_NO_TRANSPOSE = 4 };

/* ---- Outputs ---- */
struct seq_out {
    void (*midi)(unsigned ports, const uint8_t *bytes, unsigned n);     /* one complete message */
    /* A control lock is due: value 0..127, or -1 = back to the base value. */
    void (*control)(unsigned track, unsigned slot, int value);
};
void seq_set_out(const struct seq_out *out);    /* kept by reference; must be set before anything else */
/* The callbacks must not call back into the engine's transport or editing functions. */
void seq_seed(uint32_t seed);           /* random source of the chance conditions (0 = default seed) */

/* ---- Transport and time ---- */
void seq_init(void);                    /* empty project with the default 16-track setup */
void seq_start(void);                   /* releases, 0xFA; the next seq_tick is tick 0 */
void seq_stop(void);                    /* releases every engine note, 0xFC, back to step 0; queued mutes and changes apply now */
void seq_tick(void);                    /* order: queued mutes / sequence changes due, note-offs, 0xF8 every 4th tick, locks, note-ons */
int seq_running(void);
uint32_t seq_ticks(void);               /* ticks since start; 0 when stopped */
unsigned seq_position(unsigned tr);     /* step under the playhead */
unsigned seq_position_tick(unsigned tr);/* tick inside that step */
unsigned seq_loops(unsigned tr);        /* completed passes of the current pattern since it started */
unsigned seq_sounding(void);
unsigned seq_track_sounding(unsigned tr);
void seq_release_track(unsigned tr);
uint32_t seq_revision(void);            /* changes with every edit of saved data, including every change of a
                                         * pattern's events (not the FRESH marks); playback changing the
                                         * current sequence does not count */

/* ---- Which sequence plays ----
 * LINKED: one sequence for all tracks. FREE: each track has its own. */
enum { SEQ_CHANGE_NOW, SEQ_CHANGE_BAR, SEQ_CHANGE_END, SEQ_CHANGE_MODES };
void seq_set_free(int free);  int seq_free(void);
void seq_set_change(unsigned mode);  unsigned seq_change(void);
/* Select a sequence: at once when stopped, else at the next boundary
 * (NOW: next 1/16 step, new pattern continues at the same place in the bar;
 * BAR: next bar line; END: when the longest playing pattern of the sequence
 * (LINKED) or this track's pattern (FREE) ends). BAR and END restart the
 * pattern at step 0. LINKED ignores tr. Cancels a chain. Asking for the
 * current one cancels a queued change. seq_select and seq_chain switch song
 * mode off, playing or stopped. */
void seq_select(unsigned tr, unsigned sq);
unsigned seq_current(unsigned tr);
int seq_queued(unsigned tr);            /* queued sequence or -1 */
/* Chain: play first..last (either direction) in a loop, each one until its
 * end; seq_start begins at first. LINKED: one global chain; FREE: per track. */
void seq_chain(unsigned tr, unsigned first, unsigned last);
int seq_chained(unsigned tr, unsigned *first, unsigned *last);
/* Song: entries of (scene, repeats). LINKED: scene n = sequence n for every
 * track. FREE: scene n = the sequence choice stored by seq_scene_store. */
struct seq_song_entry { uint8_t scene, repeats; };      /* repeats 1..99 */
void seq_scene_store(unsigned scene);   /* FREE: remember what every track plays now */
unsigned seq_scene_get(unsigned scene, unsigned tr);
void seq_scene_set(unsigned scene, unsigned tr, unsigned sq);
unsigned seq_song_length(void);
const struct seq_song_entry *seq_song_entry(unsigned i);
int seq_song_insert(unsigned i, unsigned scene, unsigned repeats);  /* -1 when full */
void seq_song_remove(unsigned i);
void seq_song_change(unsigned i, unsigned scene, unsigned repeats);
void seq_song_mode(int on);  int seq_song_on(void);     /* on: start plays the song from song_position; stops at its end unless looped */
void seq_song_loop(int on);  int seq_song_looped(void);
unsigned seq_song_position(void);  void seq_song_seek(unsigned i);
/* An entry lasts `repeats` passes of the longest pattern of its scene (patterns without events do not count; an empty scene lasts one bar). */

/* ---- Tracks ---- */
const struct seq_track *seq_track(unsigned tr);
void seq_set_channel(unsigned tr, unsigned channel);    /* sounding notes end on the old channel */
void seq_set_ports(unsigned tr, unsigned ports);        /* releases first */
void seq_set_drum(unsigned tr, int drum);
void seq_set_transposed(unsigned tr, int follows);
void seq_set_name(unsigned tr, const char *name);
void seq_set_colour(unsigned tr, unsigned colour);
void seq_set_pad_base(unsigned tr, unsigned note);
void seq_set_arp(unsigned tr, unsigned value);
enum { SEQ_MUTE_INSTANT, SEQ_MUTE_STEP, SEQ_MUTE_BEAT, SEQ_MUTE_BAR, SEQ_MUTE_MODES };
void seq_mute(unsigned tr, int muted);  int seq_muted(unsigned tr);  int seq_mute_pending(unsigned tr);
void seq_set_mute_quantise(unsigned mode);  unsigned seq_mute_quantise(void);
void seq_lane_mute(unsigned tr, unsigned lane, int muted);  int seq_lane_muted(unsigned tr, unsigned lane);  /* at once */
void seq_transpose(int semitones);  int seq_transposition(void);    /* -36..36, note-ons from now on; out of range notes move by octaves */
void seq_fill(int on);  int seq_filling(void);
/* Beat repeat: while on, every track loops the last `sixteenths` (1..16) x 24
 * ticks before the moment it was switched on; the real positions run on, so
 * switching it off lands where the music would have been. 0 = off. */
void seq_beat_repeat(unsigned sixteenths);  unsigned seq_beat_repeating(void);

/* ---- Groove and clock ---- */
enum { SEQ_SWINGS = 6 };                /* 50 54 58 62 66 75 % : 0 2 4 6 8 12 ticks on odd 1/16 (1/8 tracks: twice that; other rates none) */
void seq_set_swing(unsigned setting);  unsigned seq_swing(void);  unsigned seq_swing_percent(unsigned setting);
void seq_set_clock_ports(unsigned ports);  unsigned seq_clock_ports(void);

/* ---- Patterns and editing ---- */
const struct seq_pattern *seq_pattern(unsigned tr, unsigned sq);
void seq_set_length(unsigned tr, unsigned sq, unsigned length);
int seq_set_rate(unsigned tr, unsigned sq, unsigned ticks);     /* 96 64 48 32 24 16 12 8; else -1 */
const struct seq_event *seq_event(unsigned id);                 /* NULL for SEQ_NIL */
unsigned seq_first(unsigned tr, unsigned sq);                   /* first event of the pattern */
unsigned seq_step_first(unsigned tr, unsigned sq, unsigned step);   /* first event (lock or note) at a step */
unsigned seq_step_next(unsigned id);                            /* next event of the same step, or SEQ_NIL */
unsigned seq_step_notes(unsigned tr, unsigned sq, unsigned step);   /* number of notes */
unsigned seq_step_locks(unsigned tr, unsigned sq, unsigned step);
unsigned seq_find(unsigned tr, unsigned sq, unsigned step, unsigned note);
unsigned seq_free_events(void);
/* Add or replace a note (same step and note; a replaced note gets nudge 0,
 * one hit, ALWAYS). At most 16 notes per step;
 * returns its id or SEQ_NIL when full or invalid. */
unsigned seq_note_add(unsigned tr, unsigned sq, unsigned step, unsigned note, unsigned velocity, unsigned gate_ticks);
void seq_note_change(unsigned tr, unsigned sq, unsigned id, int velocity, int gate_ticks, int nudge, int ratchet, int cond);
                                        /* -1000 leaves a value as it is; others are clamped */
int seq_event_nudge(unsigned id);  unsigned seq_event_ratchet(unsigned id);
unsigned seq_lock_set(unsigned tr, unsigned sq, unsigned step, unsigned slot, unsigned value, unsigned offset, int revert);
                                        /* one lock per (step, slot, offset); a REVERT lock replaces all others of that slot in the step;
                                         * at most SEQ_STEP_LOCKS per step. seq_event_nudge of a lock is its offset. */
int seq_lock_get(unsigned tr, unsigned sq, unsigned step, unsigned slot);   /* value of the first one, or -1 */
void seq_remove(unsigned tr, unsigned sq, unsigned id);
void seq_step_clear(unsigned tr, unsigned sq, unsigned step);
void seq_lane_clear(unsigned tr, unsigned sq, unsigned note);
void seq_lock_clear(unsigned tr, unsigned sq, unsigned slot);   /* all steps */
void seq_pattern_clear(unsigned tr, unsigned sq);               /* events only; length and rate stay */
int seq_pattern_copy(unsigned tr, unsigned sq, unsigned to_tr, unsigned to_sq);     /* -1 when the pool is full (target unchanged) */
int seq_sequence_copy(unsigned sq, unsigned to_sq);             /* all tracks, all or nothing */
void seq_sequence_clear(unsigned sq);
int seq_pattern_double(unsigned tr, unsigned sq);               /* length x2 with the content repeated; -1 when over 128 or full */
/* Which steps hold something: bit mask by step; note = -1 any note (locks do not count), 0..127 that note. */
void seq_used(unsigned tr, unsigned sq, int note, uint32_t mask[4]);

/* Undo: one level, one gesture. seq_undo_begin announces that the next edits
 * form a new gesture; the stored one stays until the first of them changes
 * something. Every change of a pattern's events (editing, recording, erasing)
 * first copies that pattern, once per gesture, any number of patterns.
 * seq_undo swaps the whole group with the stored copies, so calling it again is
 * redo; it closes notes being recorded first, and the next edit after it starts
 * a new group. Length and rate are restored only when seq_pattern_copy,
 * seq_sequence_copy or seq_pattern_double changed them in the gesture
 * (seq_set_length and seq_set_rate do not take part). The copies use pool
 * events (one per event and one per pattern). When a copy does not fit, or an
 * edit needs the room, the group is dropped and the gesture has no undo. */
void seq_undo_begin(void);
/* The gesture also changes this pattern's length and rate (a pattern sent by
 * the editor): undo restores them too. Counts as the gesture's first change. */
void seq_undo_shape(unsigned tr, unsigned sq);
void seq_undo_forget(void);             /* empties the undo store */
int seq_undo(void);                     /* 0 done, -1 nothing stored */
int seq_can_undo(void);
unsigned seq_undo_events(void);         /* pool events held by the stored copies */

/* ---- Recording ---- (only while running)
 * A note played live on a track is stored in its current pattern, as given: pass it
 * without the transposition, which playback adds. Times beyond the nudge range
 * (rates 64 and 96) move to the nearest one a step can hold.
 * grid in ticks (0 = as played, else 8 12 16 24 32 48), strength 0..100 % pulls it to the
 * swung grid; the rest is kept as nudge. A note moved ahead of the playhead gets FRESH so it
 * is not heard twice (before the first tick: step 0). While its key is down the
 * recorded note is not played. Release sets the length, at most the pattern
 * length - 1 tick. */
void seq_set_record_grid(unsigned ticks, unsigned strength);
unsigned seq_record_grid(void);  unsigned seq_record_strength(void);
unsigned seq_record_on(unsigned tr, unsigned note, unsigned velocity);  /* event id or SEQ_NIL */
void seq_record_off(unsigned tr, unsigned note);
/* Controls: at most one HOLD lock per 6 ticks and slot; repeated equal values are dropped. During a
 * continuous movement older locks of the slot that the playhead passes are removed (seq_record_control_end
 * ends the movement; it also ends by itself after 1 beat without a new value). */
void seq_record_control(unsigned tr, unsigned slot, unsigned value);
void seq_record_control_end(unsigned tr, unsigned slot);
/* Erase while playing: while set, notes (note = -1: every note) of the track's
 * current pattern are removed as the playhead reaches them. */
void seq_erase(unsigned tr, int note, int on);

/* ---- Whole project ---- used by storage and the editor protocol.
 * Byte stream, little endian, versioned, no padding, independent of the
 * pool layout. Sequential: seq_save_begin then seq_save_read until it returns 0;
 * the engine must not be edited in between (revision is checked: -1).
 * Loading replaces everything (stop first); it validates every field, and on
 * any error the project is left as seq_init makes it and -1 is returned. */
uint32_t seq_save_size(void);
void seq_save_begin(void);
int seq_save_read(uint8_t *data, unsigned room);
void seq_load_begin(void);
int seq_load_write(const uint8_t *data, unsigned bytes);        /* 0 or -1 */
int seq_load_end(void);                 /* 0, or -1 (incomplete or invalid) */
#endif
