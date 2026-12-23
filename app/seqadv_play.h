/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SeqAdv live playing: scale, chord, arpeggiator and note repeat between the
 * keys/pads and the MIDI output. Pure C, no hardware; control task only.
 * Every resulting note goes to `out`, which sends it and records it.
 * One instance per source: the keyboard and the pads (enum play_source). */
#ifndef SEQADV_PLAY_H
#define SEQADV_PLAY_H
#include <stdint.h>
enum play_source { PLAY_KEYS, PLAY_PADS, PLAY_SOURCES };
enum { PLAY_HELD = 24, PLAY_CHORD = 4 };
/* velocity 0 = note off. Every on gets exactly one off, on the same track. */
typedef void (*play_out_fn)(unsigned track, unsigned note, unsigned velocity);
void play_init(play_out_fn out);
/* Pads play their note as it is. Keys go through scale and chord, except on drum
 * tracks (bit n of the mask: track n), where they play raw and follow note repeat.
 * Held entries: at most PLAY_HELD per source (latched ones included). */
void play_set_drum_tracks(unsigned mask);
/* A key or pad goes down (velocity 1..127) or up (0). id identifies the
 * physical control (0..63 per source): the up event ends whatever its down event
 * started, even if track, scale, chord or arp changed meanwhile. */
void play_event(enum play_source source, unsigned id, unsigned track, unsigned note, unsigned velocity);
void play_pressure(enum play_source source, unsigned id, unsigned pressure);    /* 1..127: velocity of coming repeats */
/* Call for every 96 PPQN tick, also while the sequencer is stopped (tick = free running
 * counter; while playing the song position, so arp and repeat lock to the grid). */
void play_tick(uint32_t tick, unsigned swing_ticks);
/* Call when the sequencer starts (1) or stops (0), before the next play_tick.
 * Running: arp and repeat steps fall on tick % rate == 0. Stopped (the state
 * after play_init): the first key starts its own grid and sounds at once. */
void play_transport(int running);
void play_release_all(void);            /* ends every note, forgets held keys and latch */
int play_busy(void);                    /* something is held, latched or sounding */

/* Scale: keys snap down to the nearest note of the scale. 0 = off (chromatic). */
enum { PLAY_SCALE_OFF, PLAY_SCALE_MAJOR, PLAY_SCALE_MINOR, PLAY_SCALE_DORIAN, PLAY_SCALE_PHRYGIAN, PLAY_SCALE_LYDIAN,
       PLAY_SCALE_MIXO, PLAY_SCALE_HARM_MIN, PLAY_SCALE_MELO_MIN, PLAY_SCALE_PENTA_MAJ, PLAY_SCALE_PENTA_MIN, PLAY_SCALE_BLUES,
       PLAY_SCALE_WHOLE, PLAY_SCALE_DIM, PLAY_SCALE_HIRAJOSHI, PLAY_SCALE_SPANISH, PLAY_SCALES };
void play_set_scale(unsigned scale, unsigned root);  unsigned play_scale(void);  unsigned play_root(void);
const char *play_scale_name(unsigned scale);    /* at most 5 characters, for a pad label */
unsigned play_snap(unsigned note);              /* the note the scale makes of it */
/* Chord: one key plays a chord. 0 = off. With a scale on, DIATONIC types are built from scale steps. */
enum { PLAY_CHORD_OFF, PLAY_CHORD_TRIAD /* diatonic if a scale is set, else major */, PLAY_CHORD_SEVENTH /* same, 4 notes */,
       PLAY_CHORD_MAJ, PLAY_CHORD_MIN, PLAY_CHORD_SUS2, PLAY_CHORD_SUS4, PLAY_CHORD_POWER, PLAY_CHORD_MAJ7, PLAY_CHORD_MIN7,
       PLAY_CHORD_DOM7, PLAY_CHORD_MIN9, PLAY_CHORD_DIM, PLAY_CHORD_AUG, PLAY_CHORD_OCT, PLAY_CHORD_MEMORY, PLAY_CHORDS };
void play_set_chord(unsigned chord);  unsigned play_chord(void);  const char *play_chord_name(unsigned chord);
void play_chord_memory(const uint8_t *notes, unsigned count);   /* intervals are taken from the lowest */
unsigned play_chord_notes(unsigned note, uint8_t out[PLAY_CHORD]);

/* Arpeggiator (keys only). Modes follow the Elite's printed key labels.
 * Grace window (running only): when the arp had no held or latched key and the
 * first one arrives up to rate/4 ticks (at most 6) after a step, swing included,
 * that step sounds at the next play_tick (not if one already sounded there);
 * the following steps stay on the grid and its gate ends before the next one.
 * Taps: a key released before the arp's first step still sounds in that one
 * step (one step however many keys were tapped), running or stopped, unless
 * play_release_all or switching the arp off comes first (switching latch off
 * drops latched keys, heard or not). Keys tapped while the arp is already
 * stepping are not queued. */
enum { PLAY_ARP_UP, PLAY_ARP_DOWN, PLAY_ARP_INCL /* up-down, ends twice */, PLAY_ARP_EXCL /* up-down, ends once */,
       PLAY_ARP_RANDOM, PLAY_ARP_ORDER /* as played */, PLAY_ARP_REPEAT /* whole chord */, PLAY_ARP_MODES };
struct play_arp { uint8_t on, mode, rate /* ticks per note */, octaves /* 1..4 */, gate /* percent 5..100 */, latch; };
void play_set_arp(const struct play_arp *arp);  const struct play_arp *play_arp(void);
const char *play_arp_name(unsigned mode);
/* Note repeat (pads, and keys on drum tracks; on those it wins over the arp): held notes repeat at rate ticks. 0 = off. */
void play_set_repeat(unsigned rate_ticks, unsigned gate_percent);  unsigned play_repeat(void);
#endif
