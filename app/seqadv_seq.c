/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SeqAdv sequencer engine. See seqadv_seq.h. No allocation, no I/O. */
#include "seqadv_seq.h"
#include <string.h>

/* Build.ps1 compiles new units at -O2; ask the firmware compiler for size
 * here. seq_tick does at most a few thousand simple operations per tick. */
#if defined(__clang__) && !defined(FM1_OPEN_WEB)
#define SEQ_SMALL __attribute__((minsize))
#else
#define SEQ_SMALL
#endif

struct seq_voice { uint8_t note, channel, ports, remaining; };  /* remaining 0: free */

static struct seq_track tracks[SEQ_TRACKS];
static struct seq_voice voice[SEQ_TRACKS][SEQ_VOICES];
/* One bit per (channel, note) an engine voice is sounding on. */
static uint8_t sounding[16][16];
static uint8_t position[SEQ_TRACKS], step_tick[SEQ_TRACKS], fired[SEQ_TRACKS], pending[SEQ_TRACKS];
static uint8_t running, quantise, swing, clock_ports = SEQ_PORTS_ALL;
static uint32_t tick;

static const uint8_t swing_ticks[SEQ_SWINGS] = {0, 2, 4, 6, 8, 12};
static const uint8_t swing_percent[SEQ_SWINGS] = {50, 54, 58, 62, 66, 75};
static const uint16_t quantise_ticks[SEQ_MUTE_MODES] = {1, SEQ_STEP_TICKS, SEQ_PPQN, SEQ_BAR_TICKS};

static unsigned clamp(unsigned value, unsigned low, unsigned high)
{ return value < low ? low : value > high ? high : value; }

static SEQ_SMALL void note_message(seq_emit_fn emit, unsigned status, const struct seq_voice *v, unsigned velocity)
{
    uint8_t m[3] = {(uint8_t)(status | v->channel), v->note, (uint8_t)velocity};
    if (v->ports) emit(v->ports, m, 3);
}
static SEQ_SMALL void voice_off(seq_emit_fn emit, struct seq_voice *v)
{
    note_message(emit, 0x80, v, 0);
    sounding[v->channel][v->note >> 3] &= (uint8_t)~(1U << (v->note & 7U));
    v->remaining = 0;
}
static SEQ_SMALL void release_track(seq_emit_fn emit, unsigned t)
{
    for (unsigned i = 0; i < SEQ_VOICES; ++i)
        if (voice[t][i].remaining) voice_off(emit, &voice[t][i]);
}
static SEQ_SMALL void release_all(seq_emit_fn emit)
{
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) release_track(emit, t);
}
static SEQ_SMALL void voice_on(seq_emit_fn emit, unsigned t, unsigned note, unsigned velocity, unsigned gate)
{
    const struct seq_track *track = &tracks[t];
    unsigned channel = track->channel;
    /* A note still sounding on this channel (from any track) ends before it
     * starts again. The bitmap makes the common case a single test. */
    if (sounding[channel][note >> 3] & (1U << (note & 7U)))
        for (unsigned k = 0; k < SEQ_TRACKS; ++k)
            for (unsigned i = 0; i < SEQ_VOICES; ++i) {
                struct seq_voice *v = &voice[k][i];
                if (v->remaining && v->note == note && v->channel == channel) voice_off(emit, v);
            }
    struct seq_voice *slot = NULL;
    for (unsigned i = 0; i < SEQ_VOICES && !slot; ++i)
        if (!voice[t][i].remaining) slot = &voice[t][i];
    if (!slot) {
        /* Table full: release the note nearest to its own note-off. */
        slot = &voice[t][0];
        for (unsigned i = 1; i < SEQ_VOICES; ++i)
            if (voice[t][i].remaining < slot->remaining) slot = &voice[t][i];
        voice_off(emit, slot);
    }
    slot->note = (uint8_t)note; slot->channel = (uint8_t)channel; slot->ports = track->ports;
    slot->remaining = (uint8_t)gate;
    sounding[channel][note >> 3] |= (uint8_t)(1U << (note & 7U));
    note_message(emit, 0x90, slot, velocity);
}
static SEQ_SMALL void apply_mute(seq_emit_fn emit, unsigned t, int muted)
{
    pending[t] = 0;
    if (muted) { tracks[t].flags |= SEQ_FLAG_MUTED; release_track(emit, t); }
    else tracks[t].flags &= (uint8_t)~SEQ_FLAG_MUTED;
}
static void realtime(seq_emit_fn emit, uint8_t byte)
{
    if (clock_ports) emit(clock_ports, &byte, 1);
}

SEQ_SMALL void seq_init(void)
{
    static const char names[8][SEQ_NAME + 1] = {
        "S-1 #1", "S-1 #2", "T-8 DRUMS", "T-8 BASS", "P-6 PADS", "P-6 GRAN", "FM-1", "SPARE"};
    /* MIDI channels (1-based): T-8 rhythm 10 and P-6 sample pads 11 are the
     * units' defaults; the others are free to set on the units. */
    static const uint8_t channels[SEQ_TRACKS] = {1, 2, 10, 3, 11, 4, 5, 6, 7, 8, 9, 12, 13, 14, 15, 16};
    memset(tracks, 0, sizeof tracks);
    memset(voice, 0, sizeof voice);
    memset(sounding, 0, sizeof sounding);
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        struct seq_track *track = &tracks[t];
        track->length = SEQ_DEFAULT_LENGTH; track->channel = (uint8_t)(channels[t] - 1U);
        track->ports = SEQ_PORTS_ALL; track->rate = SEQ_STEP_TICKS; track->colour = (uint8_t)t;
        track->pad_base = 36;
        for (unsigned i = 0; i < SEQ_STEPS; ++i) {
            track->step[i].velocity = SEQ_DEFAULT_VELOCITY; track->step[i].gate = SEQ_DEFAULT_GATE;
        }
        if (t < 8) memcpy(track->name, names[t], sizeof track->name);
        else { memcpy(track->name, "TRACK ", 6); track->name[6] = (char)('0' + (t + 1) / 10); track->name[7] = (char)('0' + (t + 1) % 10); }
    }
    tracks[2].flags = tracks[4].flags = SEQ_FLAG_DRUM;
    tracks[4].pad_base = 48;            /* P-6: notes 48.. select the sample pads */
    running = 0; tick = 0; quantise = SEQ_MUTE_INSTANT; swing = 0; clock_ports = SEQ_PORTS_ALL;
    memset(position, 0, sizeof position); memset(step_tick, 0, sizeof step_tick);
    memset(fired, 0, sizeof fired); memset(pending, 0, sizeof pending);
}

static void rewind(void)
{
    tick = 0;
    memset(position, 0, sizeof position); memset(step_tick, 0, sizeof step_tick); memset(fired, 0, sizeof fired);
}
SEQ_SMALL void seq_start(seq_emit_fn emit)
{
    release_all(emit);
    rewind(); running = 1;
    realtime(emit, 0xfa);
}

SEQ_SMALL void seq_stop(seq_emit_fn emit)
{
    int was = running;
    running = 0;
    release_all(emit);
    /* Queued mutes take effect now: there is no grid any more. */
    for (unsigned t = 0; t < SEQ_TRACKS; ++t)
        if (pending[t]) apply_mute(emit, t, !(tracks[t].flags & SEQ_FLAG_MUTED));
    if (was) realtime(emit, 0xfc);
    rewind();
}

SEQ_SMALL unsigned seq_swing_offset(unsigned t, unsigned step)
{
    if (t >= SEQ_TRACKS || !(step & 1U)) return 0;
    unsigned rate = tracks[t].rate;
    return rate == SEQ_STEP_TICKS ? swing_ticks[swing] : rate == 2 * SEQ_STEP_TICKS ? 2U * swing_ticks[swing] : 0;
}

SEQ_SMALL void seq_tick(seq_emit_fn emit)
{
    if (!running) return;
    /* 1. Queued mutes due on this grid line (their note-offs are offs too).
     * INSTANT has a grid of one tick: a change queued before switching to
     * INSTANT goes out on the next tick. */
    if (tick % quantise_ticks[quantise] == 0)
        for (unsigned t = 0; t < SEQ_TRACKS; ++t)
            if (pending[t]) apply_mute(emit, t, !(tracks[t].flags & SEQ_FLAG_MUTED));
    /* 2. Note-offs that are due. */
    for (unsigned t = 0; t < SEQ_TRACKS; ++t)
        for (unsigned i = 0; i < SEQ_VOICES; ++i) {
            struct seq_voice *v = &voice[t][i];
            if (v->remaining && !--v->remaining) voice_off(emit, v);
        }
    /* 3. MIDI clock, 24 PPQN. */
    if (tick % 4U == 0) realtime(emit, 0xf8);
    /* 4. Note-ons: each step fires once, at its (swung) start. */
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        struct seq_track *track = &tracks[t];
        if (!fired[t] && step_tick[t] >= seq_swing_offset(t, position[t])) {
            fired[t] = 1;
            const struct seq_step *s = &track->step[position[t]];
            if (!(track->flags & SEQ_FLAG_MUTED))
                for (unsigned n = 0; n < s->count; ++n) voice_on(emit, t, s->note[n], s->velocity, s->gate);
        }
        if (++step_tick[t] >= track->rate) {
            step_tick[t] = 0; fired[t] = 0;
            position[t] = (uint8_t)(position[t] + 1U >= track->length ? 0 : position[t] + 1U);
        }
    }
    ++tick;
}

int seq_running(void) { return running; }
uint32_t seq_ticks(void) { return tick; }
unsigned seq_position(unsigned t) { return t < SEQ_TRACKS ? position[t] : 0; }
unsigned seq_track_sounding(unsigned t)
{
    unsigned count = 0;
    for (unsigned i = 0; t < SEQ_TRACKS && i < SEQ_VOICES; ++i) count += voice[t][i].remaining != 0;
    return count;
}
unsigned seq_sounding(void)
{
    unsigned count = 0;
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) count += seq_track_sounding(t);
    return count;
}
const struct seq_track *seq_track(unsigned t) { return t < SEQ_TRACKS ? &tracks[t] : NULL; }
const struct seq_step *seq_step(unsigned t, unsigned step)
{ return t < SEQ_TRACKS && step < SEQ_STEPS ? &tracks[t].step[step] : NULL; }

SEQ_SMALL int seq_step_add_note(unsigned t, unsigned step, unsigned note)
{
    if (t >= SEQ_TRACKS || step >= SEQ_STEPS || note > 127) return -1;
    struct seq_step *s = &tracks[t].step[step];
    for (unsigned n = 0; n < s->count; ++n) if (s->note[n] == note) return 0;
    if (s->count >= SEQ_NOTES) return -1;
    s->note[s->count++] = (uint8_t)note;
    return 0;
}
SEQ_SMALL int seq_step_set(unsigned t, unsigned step, const uint8_t *notes, unsigned count, unsigned velocity, unsigned gate)
{
    if (t >= SEQ_TRACKS || step >= SEQ_STEPS || count > SEQ_NOTES || (count && !notes)) return -1;
    for (unsigned n = 0; n < count; ++n) if (notes[n] > 127) return -1;
    struct seq_step *s = &tracks[t].step[step];
    s->count = 0;
    for (unsigned n = 0; n < count; ++n) (void)seq_step_add_note(t, step, notes[n]);
    s->velocity = (uint8_t)clamp(velocity, 1, 127);
    s->gate = (uint8_t)clamp(gate, 1, SEQ_GATE_MAX);
    return 0;
}
void seq_step_clear(unsigned t, unsigned step) { if (t < SEQ_TRACKS && step < SEQ_STEPS) tracks[t].step[step].count = 0; }
void seq_step_velocity(unsigned t, unsigned step, unsigned velocity)
{ if (t < SEQ_TRACKS && step < SEQ_STEPS) tracks[t].step[step].velocity = (uint8_t)clamp(velocity, 1, 127); }
void seq_step_gate(unsigned t, unsigned step, unsigned gate)
{ if (t < SEQ_TRACKS && step < SEQ_STEPS) tracks[t].step[step].gate = (uint8_t)clamp(gate, 1, SEQ_GATE_MAX); }
void seq_set_length(unsigned t, unsigned length) { if (t < SEQ_TRACKS) tracks[t].length = (uint8_t)clamp(length, 1, SEQ_STEPS); }
void seq_set_channel(unsigned t, unsigned channel) { if (t < SEQ_TRACKS) tracks[t].channel = (uint8_t)(channel & 15U); }
void seq_set_ports(unsigned t, unsigned ports) { if (t < SEQ_TRACKS) tracks[t].ports = (uint8_t)(ports & SEQ_PORTS_ALL); }
SEQ_SMALL int seq_set_rate(unsigned t, unsigned ticks)
{
    if (t >= SEQ_TRACKS || !(ticks == 96 || ticks == 64 || ticks == 48 || ticks == 32 ||
                             ticks == 24 || ticks == 16 || ticks == 12 || ticks == 8)) return -1;
    tracks[t].rate = (uint8_t)ticks;
    /* A shorter step that is already past its end moves on at the next tick. */
    return 0;
}
void seq_set_drum(unsigned t, int drum)
{
    if (t >= SEQ_TRACKS) return;
    if (drum) tracks[t].flags |= SEQ_FLAG_DRUM; else tracks[t].flags &= (uint8_t)~SEQ_FLAG_DRUM;
}
SEQ_SMALL void seq_set_name(unsigned t, const char *name)
{
    if (t >= SEQ_TRACKS || !name) return;
    unsigned n = 0;
    for (; n < SEQ_NAME && name[n]; ++n) tracks[t].name[n] = name[n] >= ' ' && name[n] <= '~' ? name[n] : '_';
    memset(tracks[t].name + n, 0, sizeof tracks[t].name - n);
}

SEQ_SMALL void seq_mute(seq_emit_fn emit, unsigned t, int muted)
{
    if (t >= SEQ_TRACKS) return;
    int now = (tracks[t].flags & SEQ_FLAG_MUTED) != 0;
    muted = muted != 0;
    if (!running || quantise == SEQ_MUTE_INSTANT) apply_mute(emit, t, muted);
    else pending[t] = (uint8_t)(muted != now);
}
int seq_muted(unsigned t) { return t < SEQ_TRACKS && (tracks[t].flags & SEQ_FLAG_MUTED); }
int seq_mute_pending(unsigned t) { return t < SEQ_TRACKS && pending[t]; }
void seq_set_mute_quantise(unsigned mode) { quantise = (uint8_t)(mode < SEQ_MUTE_MODES ? mode : SEQ_MUTE_INSTANT); }
unsigned seq_mute_quantise(void) { return quantise; }
void seq_set_swing(unsigned setting) { swing = (uint8_t)clamp(setting, 0, SEQ_SWINGS - 1); }
unsigned seq_swing(void) { return swing; }
unsigned seq_swing_percent(unsigned setting) { return swing_percent[clamp(setting, 0, SEQ_SWINGS - 1)]; }
void seq_set_clock_ports(unsigned ports) { clock_ports = (uint8_t)(ports & SEQ_PORTS_ALL); }
unsigned seq_clock_ports(void) { return clock_ports; }
