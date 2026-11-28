/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SeqAdv sequencer engine: 16 tracks of 1..128 steps at 96 PPQN.
 * Pure C without hardware or SDK headers, so it also runs in host tests.
 * The caller supplies the time base (one seq_tick per 96 PPQN tick) and the
 * output (emit). Control task only on the device. */
#ifndef SEQADV_SEQ_H
#define SEQADV_SEQ_H
#include <stdint.h>

enum { SEQ_STEPS = 128, SEQ_NOTES = 4, SEQ_TRACKS = 16, SEQ_NAME = 12 };
enum { SEQ_PPQN = 96, SEQ_STEP_TICKS = 24, SEQ_GATE_MAX = 96, SEQ_BAR_TICKS = 4 * SEQ_PPQN };
/* Sounding notes, per track. A gate longer than a step can overlap up to 16
 * notes; when a track's table is full the note closest to its end is
 * released early, so every note-on still gets exactly one note-off. At most
 * one engine note sounds per (channel, note) across all tracks: a note that
 * starts again on the same channel, from any track, ends the old one first. */
enum { SEQ_VOICES = SEQ_NOTES * 2 };
enum { SEQ_PORT_DIN = 1, SEQ_PORT_USB = 2, SEQ_PORTS_ALL = 3 };
enum { SEQ_DEFAULT_GATE = 12, SEQ_DEFAULT_VELOCITY = 100, SEQ_DEFAULT_LENGTH = 16 };
enum { SEQ_FLAG_MUTED = 1, SEQ_FLAG_DRUM = 2 };
/* Mute quantise: when a requested mute or unmute takes effect while playing. */
enum { SEQ_MUTE_INSTANT, SEQ_MUTE_STEP, SEQ_MUTE_BEAT, SEQ_MUTE_BAR, SEQ_MUTE_MODES };
/* Swing settings 0..5 = 50, 54, 58, 62, 66, 75 %. */
enum { SEQ_SWINGS = 6 };

struct seq_step  { uint8_t note[SEQ_NOTES]; uint8_t count; uint8_t velocity; uint8_t gate; };
                   /* count 0 = empty step; gate in ticks 1..96 (24 = one 1/16) */
struct seq_track {
    struct seq_step step[SEQ_STEPS];
    uint8_t length;         /* 1..128 */
    uint8_t channel;        /* 0..15 */
    uint8_t ports;          /* bit 0 DIN, bit 1 USB */
    uint8_t rate;           /* ticks per step: 96 64 48 32 24 16 12 8 */
    uint8_t flags;          /* SEQ_FLAG_* */
    uint8_t colour;         /* 0..15, index into the UI's colour table */
    uint8_t pad_base;       /* first note of the pads when playing a drum track */
    char name[SEQ_NAME + 1];
};

/* Output: one complete MIDI message for the given port mask. */
typedef void (*seq_emit_fn)(unsigned ports, const uint8_t *bytes, unsigned n);

void seq_init(void);                    /* the default 16-track setup (design doc) */
void seq_start(seq_emit_fn emit);       /* 0xFA; the next tick is tick 0, every track at step 0 */
void seq_stop(seq_emit_fn emit);        /* releases every sounding note, 0xFC, back to step 0 */
void seq_tick(seq_emit_fn emit);        /* mutes due, offs, clock (every 4th tick), step ons */
int seq_running(void);
uint32_t seq_ticks(void);               /* ticks since start (0 when stopped) */
unsigned seq_position(unsigned track);  /* step under the track's playhead */
unsigned seq_sounding(void);            /* notes currently held by the engine */
unsigned seq_track_sounding(unsigned track);

const struct seq_track *seq_track(unsigned track);
const struct seq_step *seq_step(unsigned track, unsigned step);
/* Step editing. Notes are 0..127, duplicates are dropped, at most SEQ_NOTES.
 * count 0 clears the step. Returns 0 on success, -1 for invalid input. */
int seq_step_set(unsigned track, unsigned step, const uint8_t *notes, unsigned count, unsigned velocity, unsigned gate);
int seq_step_add_note(unsigned track, unsigned step, unsigned note); /* -1 when full or invalid */
void seq_step_clear(unsigned track, unsigned step);
void seq_step_velocity(unsigned track, unsigned step, unsigned velocity); /* clamped 1..127 */
void seq_step_gate(unsigned track, unsigned step, unsigned gate);         /* clamped 1..96 */
void seq_set_length(unsigned track, unsigned length);                     /* clamped 1..128 */
void seq_set_channel(unsigned track, unsigned channel);                   /* 0..15; sounding notes end on the old one */
void seq_set_ports(unsigned track, unsigned ports);
int seq_set_rate(unsigned track, unsigned ticks);   /* one of the rates above; -1 otherwise */
void seq_set_drum(unsigned track, int drum);
void seq_set_name(unsigned track, const char *name);

/* Mute or unmute a track. Applied at once (note-offs for its sounding notes
 * right away) when stopped or with SEQ_MUTE_INSTANT; otherwise queued to the
 * next step / beat / bar of the global grid. Asking for the current state
 * cancels a queued change. */
void seq_mute(seq_emit_fn emit, unsigned track, int muted);
int seq_muted(unsigned track);
int seq_mute_pending(unsigned track);   /* a queued change is waiting */
void seq_set_mute_quantise(unsigned mode);
unsigned seq_mute_quantise(void);

/* Swing: odd steps of 1/16 tracks start late by 0/2/4/6/8/12 ticks (1/8
 * tracks: twice that). Triplet, 1/4 and 1/32 tracks are not swung. */
void seq_set_swing(unsigned setting);   /* clamped 0..SEQ_SWINGS-1 */
unsigned seq_swing(void);
unsigned seq_swing_percent(unsigned setting);
unsigned seq_swing_offset(unsigned track, unsigned step);   /* ticks */

/* Ports that get MIDI clock, Start and Stop (default both). */
void seq_set_clock_ports(unsigned ports);
unsigned seq_clock_ports(void);
#endif
