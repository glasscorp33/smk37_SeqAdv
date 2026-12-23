/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SeqAdv panel: controls, live playing, recording, saving (M3).
 * Design and control tables: docs/seqadv/M3-final-design.md. One rule: TAP a
 * button to go there or switch it; HOLD it and pads, keys and knobs are its
 * options (sq.hold; the screen shows them, seqadv_screens.inc).
 *
 * Timing (proven in M0/M1.5, unchanged): the scan interrupt checks the 24 MHz
 * tick deadline (seqadv_clock.h) and wakes the control task; sq_service()
 * runs first in groove_screen_control and again before every screen band.
 * All MIDI leaves through fm1_midi_send_port from the control task.
 *
 * Included at the end of screen.c (font, band renderer). Control task only.
 * No allocation, no blocking draws; Flash is written only while stopped. */
#ifdef FM1_OPEN_WEB
/* The browser simulator has no hardware counter: derive it from milliseconds. */
static uint32_t sq_ticks(void) { return fm1_millis() * 24000U; }
static uint32_t sq_lock(void) { return 0; }
static void sq_unlock(uint32_t state) { (void)state; }
#else
#include "fm1_device.h"
static uint32_t sq_ticks(void) { return fm1_device_ticks(); }
static uint32_t sq_lock(void) { return fm1_device_irq_save(); }
static void sq_unlock(uint32_t state) { fm1_device_irq_restore(state); }
void smk37_led(unsigned id, unsigned on);
void smk37_pad_sense(unsigned level);
#endif
#include "seqadv_clock.h"
#include "seqadv_seq.h"
#include "seqadv_play.h"
#include "seqadv_store.h"
struct seqadv_clock seqadv_clock;
volatile uint8_t seqadv_phase;

/* Physical control IDs, verified on the Elite (2026-11-28). The button LED
 * slots (smk37_led) have the same numbers; 18 is SEQ PLAY's second light. */
enum { B_KNOB_BANK, B_FADER_BANK, B_LEFT, B_RIGHT, B_OCT_DOWN, B_OCT_UP, B_ARP, B_REPEAT, B_SCALE, B_CHORD,
       B_GLOBE, B_BT, B_PATCH, B_PARA, B_FX, B_SEQ, B_PLAY, B_REC, B_COUNT };
/* Printed key functions, keys 0..36 from the lowest C. */
enum { KEY_ARP_MODE = 0 /* 0..6 */, KEY_ARP_OCT = 7, KEY_ARP_LATCH = 8, KEY_GATE_UP = 9, KEY_GATE_DOWN = 10, KEY_TAP = 11,
       KEY_SWING_UP = 12, KEY_SWING_DOWN = 13, KEY_TEMPO_UP = 14, KEY_TEMPO_DOWN = 15, KEY_RATE = 24, KEY_RESET = 36 };
enum { SQ_KEYS = 37, SQ_PADS = 16, SQ_NONE = 255, SQ_KEY_BASE = 48 /* key 0 = C3 at octave 0 */, SQ_TAP_MS = 250,
       SQ_FADER_PITCH = 4, SQ_FADER_MOD = 5, SQ_SLOT_FADER = 32, SQ_SLOT_PITCH = 36, SQ_SLOT_MOD = 37 };
enum { PADS_TRACK, PADS_STEP, PADS_PLAY };              /* what the pads do */
enum { VIEW_MAIN, VIEW_MENU, VIEW_SONG, VIEW_DIAG };    /* on top of the pad mode's own screen */
enum { VEL_SOFT, VEL_LINEAR, VEL_HARD, VEL_FIXED, VEL_CURVES };

/* Controls per track: 4 knob banks x 8, then 4 faders. cc 255: not mapped. */
enum { SQ_KNOB_BANKS = 4, SQ_KNOBS = 8, SQ_FADERS = 4, SQ_CONTROLS = SQ_KNOB_BANKS * SQ_KNOBS + SQ_FADERS,
       SQ_LABEL = 8, SQ_CC_NONE = 255 };
struct sq_control { char label[SQ_LABEL]; uint8_t cc, value; };
/* Built-in templates. CC numbers of the S-1 and the P-6 granular part come
 * from Roland's published charts (S-1 manual v1.02 "MIDI implementation";
 * P-6 manual "Control change message"); see M2-design.md. The T-8 (v1.02
 * chart: no control change), the P-6 sample pads and the FM-1 get the
 * generic map; an empty label shows as "CC nn". */
struct sq_template { char bank[SQ_KNOB_BANKS][12]; struct { char label[SQ_LABEL + 1]; uint8_t cc; } control[SQ_CONTROLS]; };
enum { SQ_TEMPLATE_GENERIC, SQ_TEMPLATE_S1, SQ_TEMPLATE_P6_GRAN, SQ_TEMPLATE_NONE /* notes only: T-8 */, SQ_TEMPLATES };
static const struct sq_template sq_templates[SQ_TEMPLATES] = {
    {{"GENERIC 1", "GENERIC 2", "GENERIC 3", "GENERIC 4"},
     {{"", 74}, {"", 71}, {"", 73}, {"", 72}, {"", 75}, {"", 76}, {"", 77}, {"", 78},
      {"", 1}, {"", 11}, {"", 5}, {"", 84}, {"", 92}, {"", 94}, {"", 95}, {"", 70},
      {"", 16}, {"", 17}, {"", 18}, {"", 19}, {"", 20}, {"", 21}, {"", 22}, {"", 23},
      {"", 102}, {"", 103}, {"", 104}, {"", 105}, {"", 106}, {"", 107}, {"", 108}, {"", 109},
      {"", 7}, {"", 10}, {"", 91}, {"", 93}}},
    {{"FILTER/ENV", "OSC", "LFO/FX", "MORE"},
     {{"CUTOFF", 74}, {"RESO", 71}, {"FLT ENV", 24}, {"FLT LFO", 25}, {"ATTACK", 73}, {"DECAY", 75}, {"SUSTAIN", 30}, {"RELEASE", 72},
      {"RANGE", 14}, {"OSC LFO", 13}, {"PW", 15}, {"OSC LV1", 19}, {"OSC LV2", 20}, {"SUB", 21}, {"NOISE", 23}, {"FINE", 76},
      {"LFO RATE", 3}, {"LFO WAVE", 12}, {"LFO DPTH", 17}, {"PORTA", 5}, {"REV LVL", 91}, {"DLY LVL", 92}, {"REV TIME", 89}, {"DLY TIME", 90},
      {"MOD", 1}, {"PAN", 10}, {"EXPR", 11}, {"CHORUS", 93}, {"NOISEMOD", 78}, {"FLT KYBD", 26}, {"SUB OCT", 22}, {"BEND", 18},
      {"EXPR", 11}, {"PAN", 10}, {"REV LVL", 91}, {"DLY LVL", 92}}},
    {{"FILTER/ENV", "GRAIN", "TONE/FX", "MORE"},
     {{"CUTOFF", 74}, {"RESO", 71}, {"FLT ENV", 24}, {"LEVEL", 7}, {"ATTACK", 73}, {"DECAY", 75}, {"SUSTAIN", 30}, {"RELEASE", 72},
      {"HEAD POS", 19}, {"HEAD SPD", 20}, {"GRAINS", 21}, {"SIZE", 23}, {"SPREAD", 25}, {"SHAPE", 15}, {"DETUNE", 13}, {"TIME JIT", 68},
      {"COARSE", 76}, {"FINE", 18}, {"LO-FI", 17}, {"PAN", 10}, {"AUTO PAN", 9}, {"SND DLY", 85}, {"SND REV", 86}, {"REVERSE", 3},
      {"FLT TYPE", 12}, {"LVL JIT", 14}, {"TIME KF", 16}, {"CUT KF", 26}, {"VEL SENS", 78}, {"SAMPLE", 88}, {"REV TIME", 89}, {"DLY TIME", 90},
      {"LEVEL", 7}, {"PAN", 10}, {"REV LVL", 91}, {"DLY LVL", 92}}},
    {{"NOTES ONLY", "NOTES ONLY", "NOTES ONLY", "NOTES ONLY"}, {{"", 0}}}};
/* One colour per track (0xRRGGBB): screen and pads. */
static const uint32_t sq_colours[16] = {
    0xff5a5a, 0xffb02e, 0xffe14d, 0x7cf08a, 0x4fd6c8, 0x5fa8ff, 0xb58cff, 0xff7fd0,
    0xff8d6a, 0xd8c65a, 0x9be37a, 0x5ee0e0, 0x6f8cff, 0xc79bff, 0xff9fb8, 0xcfcfcf};
static const uint8_t sq_rates[8] = {96, 64, 48, 32, 24, 16, 12, 8};     /* RATE keys 1/4 .. 1/32T */
static const uint8_t sq_grids[6] = {0, 48, 32, 24, 16, 12};             /* timing correct */
static const uint8_t sq_swing_ticks[SEQ_SWINGS] = {0, 2, 4, 6, 8, 12};

/* Everything a project holds besides the engine's stream. Bytes only: the
 * struct is the storage format (version in [0]). */
struct sq_project {
    uint8_t version, bpm_low, bpm_high, count_in, click;    /* click: 0 off, else track + 1 */
    uint8_t key_curve, key_fixed, pad_curve, pad_fixed, pad_sense, key_lock, pressure;
    uint8_t fader_jump, transpose_latch, clock_in, pad_layout, gate, slot;
    uint8_t arp_mode, arp_rate, arp_octaves, arp_gate, arp_latch, repeat_rate, scale, root, chord;
    uint8_t chain_first, chain_last, transpose;             /* sequence + 1, 0 none; semitones + 64, 0 none */
    uint8_t reserved[10];
    uint8_t template_id[SEQ_TRACKS];
    struct sq_control map[SEQ_TRACKS][SQ_CONTROLS];
};
_Static_assert(sizeof(struct sq_project) == 56 + SEQ_TRACKS * SQ_CONTROLS * 10, "no padding in the stored block");
enum { SQ_PROJECT_VERSION = 1, SQ_WORK_SLOT = STORE_SLOTS - 1, SQ_PROJECTS = STORE_SLOTS - 1, SQ_AUTOSAVE_MS = 3000 };
static struct sq_project pr;

static struct {
    uint8_t active, track, bank, pads, view, second;    /* second: the second view of STEP / PLAY */
    uint8_t shift, shift_used, hold, hold_used, repeat_was;
    uint8_t knob_bank, step_page /* 0 STEP, 1..4 banks */, page, step, lane;
    uint8_t follow;                         /* external clock: 1 waiting for a pulse, 2 following */
    uint8_t rec, counting, arp_on, repeat_on, chord_on, scale_on;
    int8_t octave;
    uint16_t pads_down;                     /* STEP mode: pads held */
    uint8_t pads_edited, step_keyed, seq_first, erase_fresh;
    uint32_t edit_context, edit_at;
    uint8_t audition[4], auditions;         /* controls heard at their lock value while stopped */
    struct { uint8_t track, note, velocity, released; } early[4]; uint8_t earlies;    /* played just before the count-in ends */
    uint8_t last[4], last_count, last_velocity, keys_down;
    uint8_t performing;                     /* pad that loops the last steps */
    uint8_t sustain, bend_track, bend_active, mod_track, mod_active;
    uint8_t fader_seen, fader_live, fader_at[SQ_FADERS];
    uint8_t menu, song, repeat_key, tap_count, first_draw;
    uint32_t hold_since, shift_since, pad_since, repeat_at, taps[4], leds, free_tick;
    int32_t count_ticks;
    /* saving */
    uint32_t touched, dirty_since, retry_at, confirm_at;
    uint32_t work_revision, work_check;     /* what the work slot holds */
    uint32_t kept_revision, kept_check;     /* what the project slot holds */
    uint32_t run_revision, run_check;       /* what the running save writes */
    uint8_t store_full /* the work cannot be stored */, delete_slot /* PROJECTS, K2: slot + 1 */, shift_first;
    uint32_t open_revision;
    uint8_t store_ok, store_held /* the editor is reading or writing */, want_slot, open_slot, confirm_slot, save_slot, saving, dirty;
    /* big message: last control touched, or a notice */
    char toast_name[14], toast_value[14]; uint32_t toast_until; int16_t toast_bar;
    /* Lateness = send time - due time, in 24 MHz ticks (DIAG). */
    uint32_t late_min, late_max, late_sum, late_count, late_peak, late_over, overruns, errors;
    uint32_t shown_late_min, shown_late_max, shown_late_avg, window_start;
    uint32_t over_phase[3], phase_max[3];
    uint8_t kind, id; int16_t value; uint32_t events;
    uint8_t diag_page;
} sq;

int seqadv_active(void) { return sq.active; }
unsigned seqadv_fader_bank(void) { return sq.bank; }
unsigned seqadv_shift(void) { return sq.shift; }
static int sq_clamp(int value, int low, int high) { return value < low ? low : value > high ? high : value; }
static unsigned sq_seq(void) { return seq_current(sq.track); }  /* the sequence shown and edited */
static int sq_is_drum(void) { return (seq_track(sq.track)->flags & SEQ_FLAG_DRUM) != 0; }
/* The options of the held button are showing: at once when used, else after the tap time. */
static unsigned sq_layer(void)
{
    if (sq.hold == SQ_NONE) return SQ_NONE;
    return sq.hold_used || fm1_millis() - sq.hold_since >= SQ_TAP_MS ? sq.hold : SQ_NONE;
}

/* ---- Output ---- */
/* A full queue is counted, never retried late. USB and BLE may be absent. */
static void sq_emit(unsigned ports, const uint8_t *bytes, unsigned n)
{
    if (n == 1 && pr.clock_in) ports &= ~(1U << pr.clock_in);   /* never send the clock back where it comes from */
    for (unsigned port = 0; port < 3; ++port)
        if (ports & (1U << port)) {
            int r = fm1_midi_send_port(port, bytes, n);
            if (r == -2 || (r && port == FM1_MIDI_DIN)) ++sq.errors;
        }
}
static void sq_send(unsigned track, unsigned status, unsigned a, unsigned b)
{
    const struct seq_track *t = seq_track(track);
    uint8_t m[3] = {(uint8_t)(status | t->channel), (uint8_t)(a & 127U), (uint8_t)(b & 127U)};
    if (t->ports) sq_emit(t->ports, m, status == 0xd0 ? 2 : 3);
}
static void sq_bend(unsigned track, unsigned value)     /* 0..127, centre 64 -> 14 bit */
{
    unsigned bend = value >= 127U ? 16383U : value << 7;
    if (pr.template_id[track] != SQ_TEMPLATE_NONE) sq_send(track, 0xe0, bend & 127U, bend >> 7);
}
/* A control slot's value goes out: knob/fader CC, pitch bend or CC 1. */
static void sq_slot_send(unsigned track, unsigned slot, unsigned value)
{
    if (slot < SQ_CONTROLS) { if (pr.map[track][slot].cc < 128) sq_send(track, 0xb0, pr.map[track][slot].cc, value); }
    else if (slot == SQ_SLOT_PITCH) sq_bend(track, value);
    else if (slot == SQ_SLOT_MOD && pr.template_id[track] != SQ_TEMPLATE_NONE) sq_send(track, 0xb0, 1, value);
}
/* Engine: a lock is due, or (-1) over: back to the control's own value. */
static void sq_engine_control(unsigned track, unsigned slot, int value)
{
    if (value < 0) value = slot < SQ_CONTROLS ? pr.map[track][slot].value : slot == SQ_SLOT_PITCH ? 64 : 0;
    sq_slot_send(track, slot, (unsigned)value);
}
static const struct seq_out sq_out = {sq_emit, sq_engine_control};
/* What the engine will add to a stored note of this track. */
static int sq_shift(unsigned track)
{ return seq_track(track)->flags & (SEQ_FLAG_NO_TRANSPOSE | SEQ_FLAG_DRUM) ? 0 : seq_transposition(); }
enum { SQ_EARLY_TICKS = 12 };
/* Notes made by the keys and pads (after scale, chord, arp, repeat). */
static void sq_play_out(unsigned track, unsigned note, unsigned velocity)
{
    if (sq.counting && sq.rec && velocity && sq.count_ticks <= SQ_EARLY_TICKS && sq.earlies < 4) {
        sq.early[sq.earlies].track = (uint8_t)track; sq.early[sq.earlies].note = (uint8_t)note;
        sq.early[sq.earlies].velocity = (uint8_t)velocity; sq.early[sq.earlies++].released = 0;
    } else if (sq.counting && !velocity)
        for (unsigned i = 0; i < sq.earlies; ++i) if (sq.early[i].track == track && sq.early[i].note == note) sq.early[i].released = 1;
    /* The keys sound as played. The engine transposes on playback, so the
     * recorded note is the one that will come out as this one. */
    static int8_t shift[128];
    sq_send(track, velocity ? 0x90 : 0x80, note, velocity);
    if (velocity) shift[note] = (int8_t)sq_shift(track);
    int stored = (int)note - shift[note];
    if (stored < 0 || stored > 127) return;
    if (!velocity) seq_record_off(track, (unsigned)stored);     /* ignored unless it was recorded */
    else if (sq.rec && seq_running() && sq.hold != B_FX) (void)seq_record_on(track, (unsigned)stored, velocity);
}

/* ---- Clock ---- */
static void sq_tempo(int bpm)
{
    bpm = sq_clamp(bpm, 30, 300);
    /* 96 PPQN: 24 MHz * 60 / (bpm * 96) = 15,000,000 / bpm counter ticks. */
    uint32_t state = sq_lock();
    seqadv_clock.bpm = (uint32_t)bpm; seqadv_clock.period = 15000000U / (uint32_t)bpm;
    seqadv_clock.rem = 15000000U % (uint32_t)bpm; seqadv_clock.acc = 0;
    sq_unlock(state);
    pr.bpm_low = (uint8_t)bpm; pr.bpm_high = (uint8_t)(bpm >> 8);
}
static void sq_clock_start(void)
{
    uint32_t state = sq_lock();
    seqadv_clock.produced = seqadv_clock.consumed = seqadv_clock.acc = seqadv_clock.retries = 0;
    seqadv_clock.next = sq_ticks() + seqadv_clock.period;
    seqadv_clock.running = 1;
    sq_unlock(state);
}
static void sq_late_reset(void)
{
    sq.late_min = ~0U; sq.late_max = sq.late_sum = sq.late_count = 0;
    sq.late_peak = sq.late_over = sq.overruns = sq.errors = 0;
    memset(sq.over_phase, 0, sizeof sq.over_phase); memset(sq.phase_max, 0, sizeof sq.phase_max);
}
static int sq_playing(void) { return seq_running() || sq.counting; }
static void sq_toast(const char *name, const char *value, int bar);
/* Playback starts while a save runs: drop it (the previous version in Flash
 * stays valid) and do it again after the stop. */
static void sq_save_interrupt(void)
{
    sq.open_slot = SQ_NONE;                 /* playing goes on with what is there */
    if (!sq.saving) return;
    store_save_cancel(); sq.saving = 0;
    if (sq.save_slot != STORE_SLOTS - 1 && sq.want_slot == SQ_NONE) sq.want_slot = sq.save_slot;
}
static void sq_play(void)
{
    if (sq_playing()) return;
    sq_save_interrupt();
    if (pr.clock_in) { sq.follow = 1; sq_toast("WAITING", "FOR CLOCK", -1); return; }  /* starts on the next pulse */
    if (sq.rec) seq_undo_begin();           /* one take = one undo */
    sq.earlies = 0;
    sq_late_reset();
    if (sq.rec && pr.count_in) { sq.counting = 1; sq.count_ticks = pr.count_in * SEQ_BAR_TICKS; }
    else { seq_start(); play_transport(1); }    /* 0xFA; the first tick carries 0xF8 and step 0 */
    sq_clock_start();
}
static void sq_stop(void)
{
    sq.counting = 0; sq.follow = 0;
    if (seq_running()) { seq_stop(); play_transport(0); }   /* releases every sequenced note, 0xFC */
    if (!play_busy()) seqadv_clock.running = 0;
}
/* Enter an activity phase; records how long the previous one lasted. */
static uint32_t sq_phase(unsigned phase, uint32_t started)
{
    uint32_t now = sq_ticks(), previous = seqadv_phase;
    if (previous && seqadv_clock.running && now - started > sq.phase_max[previous]) sq.phase_max[previous] = now - started;
    seqadv_phase = (uint8_t)phase;
    return now;
}
static void sq_click(uint32_t tick)
{
    if (!pr.click || !sq.rec || tick % SEQ_PPQN) return;
    unsigned track = pr.click - 1U;
    sq_send(track, 0x90, 42, tick % SEQ_BAR_TICKS ? 70 : 120); sq_send(track, 0x80, 42, 0);
}
/* ---- Following an external clock ---- (24 pulses per beat, menu CLOCK IN)
 * The MIDI routing task only stores the arrival time. The control task keeps
 * the same tick clock running as with the internal tempo and steers its
 * period and phase, so the jitter of USB or Bluetooth is not passed on. */
enum { PULSES = 32, PULSE_WINDOW = 24 };
static struct { uint32_t at[PULSES]; uint8_t status[PULSES]; volatile uint32_t in, out; } sq_pulse;
void seqadv_clock_in(unsigned source, unsigned status)
{
    uint32_t in = sq_pulse.in;
    if (!sq.active || !pr.clock_in || source != pr.clock_in || in - sq_pulse.out >= PULSES) return;
    sq_pulse.at[in % PULSES] = sq_ticks(); sq_pulse.status[in % PULSES] = (uint8_t)status;
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    sq_pulse.in = in + 1U;
    fm1_control_request();
}
static void sq_stop(void);
static void sq_follow(void)
{
    /* Tempo: mean over the last beat of pulses, so that jitter and bunched
     * packets average out. A real tempo change shows in the last third of
     * the window; then only that part counts. Phase: small steps. */
    static uint32_t seen[PULSE_WINDOW + 1], count, last;
    static unsigned have;
    while (sq_pulse.out != sq_pulse.in) {
        uint32_t at = sq_pulse.at[sq_pulse.out % PULSES], status = sq_pulse.status[sq_pulse.out % PULSES];
        ++sq_pulse.out;
        if (status == 0xfa || status == 0xfb) { sq_stop(); sq.follow = 1; continue; }
        if (status == 0xfc) { sq_stop(); sq.follow = 0; continue; }
        if (have && at - last > 12000000U) have = 0;            /* a new clock */
        last = at;
        if (have == PULSE_WINDOW + 1) { memmove(seen, seen + 1, PULSE_WINDOW * sizeof seen[0]); --have; }
        seen[have++] = at;
        /* One pulse says nothing about the tempo yet: assume the slowest, so
         * nothing runs ahead, and take the phase as it is on the next two. */
        uint32_t pulse = have > 1 ? (at - seen[0]) / (have - 1U) : 2000000U;
        if (have > 16) {
            uint32_t recent = (at - seen[have - 9U]) / 8U, difference = recent > pulse ? recent - pulse : pulse - recent;
            if (difference > pulse / 12U) { memmove(seen, seen + have - 9U, 9U * sizeof seen[0]); have = 9; pulse = recent; }
        }
        if (pulse < 200000U) pulse = 200000U;                   /* 300 BPM */
        if (pulse > 2000000U) pulse = 2000000U;                 /* 30 BPM */
        uint32_t period = pulse / 4U, bpm = have > 1 ? (60000000U + pulse / 2U) / pulse : seqadv_clock.bpm;
        if (sq.follow == 1) {               /* this pulse is tick 0 */
            sq_save_interrupt();
            if (sq.rec) seq_undo_begin();
            sq.follow = 2; count = 0;
            sq_late_reset(); seq_start(); play_transport(1);
            uint32_t state = sq_lock();
            seqadv_clock.produced = seqadv_clock.consumed = seqadv_clock.acc = seqadv_clock.retries = seqadv_clock.rem = 0;
            seqadv_clock.bpm = bpm; seqadv_clock.period = period; seqadv_clock.next = at; seqadv_clock.running = 1;
            sq_unlock(state);
        } else if (sq.follow == 2) {        /* pulse n is tick 4n */
            ++count;
            uint32_t state = sq_lock();
            int32_t error = (int32_t)(at - (seqadv_clock.next + (count * 4U - seqadv_clock.produced) * period));
            int32_t far = (int32_t)(pulse * 6U), step = error / (pr.clock_in == FM1_MIDI_BLE ? 12 : 6), most = (int32_t)period / 2;
            if (error > far || error < -far) step = error > 0 ? most * 2 : -most;       /* lost pulses: catch up without a jump */
            seqadv_clock.next += (uint32_t)(count <= 2 ? error : step > most * 2 ? most * 2 : step < -most ? -most : step);
            seqadv_clock.period = period; seqadv_clock.rem = seqadv_clock.acc = 0; seqadv_clock.bpm = bpm;
            sq_unlock(state);
        } else seqadv_clock.bpm = bpm;
    }
    /* The clock went away without a Stop: do not run on alone. */
    if (sq.follow == 2 && (int32_t)(sq_ticks() - last) > 12000000) { sq_stop(); sq.follow = 0; }
}
/* Control task, first thing on every wake and before every screen band: send what is due. */
static void sq_service(void)
{
#ifdef FM1_OPEN_WEB
    while (seqadv_clock_poll(sq_ticks())) {}    /* no scan interrupt in the simulator */
#endif
    if (pr.clock_in) sq_follow();
    while (seqadv_clock.running && seqadv_clock.consumed != seqadv_clock.produced) {
        uint32_t behind = seqadv_clock.produced - seqadv_clock.consumed;
        if (behind > 8U) { sq.overruns += behind - 8U; seqadv_clock.consumed += behind - 8U; }
        uint32_t tick = seqadv_clock.consumed++;
        uint32_t late = sq_ticks() - seqadv_clock.due[tick & 7U];
        if (sq.counting) {
            uint32_t passed = pr.count_in * SEQ_BAR_TICKS - (uint32_t)sq.count_ticks;
            if (!sq.count_ticks) {
                sq.counting = 0; seq_start(); play_transport(1);
                for (unsigned i = 0; i < sq.earlies; ++i) {     /* a little early is on the one */
                    int note = sq.early[i].note - sq_shift(sq.early[i].track);
                    if (note < 0 || note > 127) continue;
                    (void)seq_record_on(sq.early[i].track, (unsigned)note, sq.early[i].velocity);
                    if (sq.early[i].released) seq_record_off(sq.early[i].track, (unsigned)note);
                }
                sq.earlies = 0;
            }
            else { sq_click(passed); --sq.count_ticks; }
        }
        if (seq_running()) {
            uint32_t position = seq_ticks();
            seq_tick();
            sq_click(position);
            play_tick(position, sq_swing_ticks[seq_swing()]);
        } else if (!sq.counting) play_tick(sq.free_tick++, sq_swing_ticks[seq_swing()]);
        if (late < sq.late_min) sq.late_min = late;
        if (late > sq.late_max) sq.late_max = late;
        if (late > sq.late_peak) sq.late_peak = late;
        if (late > 24000U) { ++sq.late_over; ++sq.over_phase[seqadv_clock.phase[tick & 7U] % 3U]; }
        sq.late_sum += late; ++sq.late_count;
    }
}
/* Arp and repeat need ticks while the sequencer is stopped. */
static void sq_clock_follow(void)
{
    if (!seqadv_clock.running && play_busy() && (sq.arp_on || sq.repeat_on)) sq_clock_start();
    else if (seqadv_clock.running && !sq_playing() && !play_busy()) seqadv_clock.running = 0;
}

/* ---- Text helpers ---- */
static char *sq_put(char *out, const char *s) { while (*s) *out++ = *s++; *out = 0; return out; }
static char *sq_number(char *out, long value, unsigned width)
{
    char digits[12]; unsigned n = 0;
    unsigned long v = value < 0 ? (unsigned long)-value : (unsigned long)value;
    if (value < 0) *out++ = '-';
    do { digits[n++] = (char)('0' + v % 10U); v /= 10U; } while (v);
    while (n < width) digits[n++] = '0';
    while (n) *out++ = digits[--n];
    *out = 0; return out;
}
static char *sq_hex(char *out, uint32_t value)
{
    for (int shift = 28; shift >= 0; shift -= 4) *out++ = "0123456789ABCDEF"[value >> shift & 15U];
    *out = 0; return out;
}
static char *sq_note_name(char *out, unsigned note)
{
    static const char names[] = "C C#D D#E F F#G G#A A#B ";
    *out++ = names[note % 12U * 2U];
    if (names[note % 12U * 2U + 1U] == '#') *out++ = '#';
    return sq_number(out, (long)(note / 12U) - 1, 1);
}
static char *sq_drum_name(char *out, unsigned note)
{
    const struct seq_track *t = seq_track(sq.track);
    /* P-6: notes 48..95 are its samples A1..H6. */
    if (!memcmp(t->name, "P-6", 3) && note >= 48 && note < 96) { *out++ = (char)('A' + (note - 48U) / 6U); return sq_number(out, (note - 48U) % 6U + 1L, 1); }
    if (t->pad_base >= 48) return sq_number(out, note, 1);
    /* GM names of the T-8's sounds; other notes as numbers. */
    static const struct { uint8_t note; char name[3]; } drums[] = {
        {35, "BD"}, {36, "BD"}, {38, "SD"}, {40, "SD"}, {39, "CP"}, {48, "CP"}, {50, "CP"},
        {42, "CH"}, {44, "CH"}, {46, "OH"}, {45, "LT"}, {47, "MT"}, {49, "CY"}, {51, "RD"}};
    for (unsigned i = 0; i < sizeof drums / sizeof drums[0]; ++i)
        if (drums[i].note == note) return sq_put(out, drums[i].name);
    return sq_number(out, note, 1);
}
static char *sq_step_note(char *out, unsigned note)
{
    return sq_is_drum() ? sq_drum_name(out, note) : sq_note_name(out, note);
}
static char *sq_rate_name(char *out, unsigned rate)
{
    for (unsigned i = 0; i < 8; ++i)
        if (sq_rates[i] == rate) {
            static const char names[8][6] = {"1/4", "1/4T", "1/8", "1/8T", "1/16", "1/16T", "1/32", "1/32T"};
            return sq_put(out, names[i]);
        }
    return sq_put(out, "?");
}

/* ---- Messages ---- one large card at the bottom of the screen */
static void sq_toast(const char *name, const char *value, int bar /* 0..127 or -1 */)
{
    unsigned i = 0;
    for (; i < sizeof sq.toast_name - 1 && name[i]; ++i) sq.toast_name[i] = name[i];
    sq.toast_name[i] = 0;
    for (i = 0; i < sizeof sq.toast_value - 1 && value[i]; ++i) sq.toast_value[i] = value[i];
    sq.toast_value[i] = 0;
    sq.toast_bar = (int16_t)bar; sq.toast_until = fm1_millis() + 1200U;
    if (!sq.toast_until) sq.toast_until = 1;
}
static void sq_toast_number(const char *name, int value, int bar)
{ char s[14]; sq_number(s, value, 1); sq_toast(name, s, bar); }

/* ---- Saving ---- the project = sq_project, then the engine's stream */
static uint32_t sq_stream_at, sq_load_at;
static int sq_stream_read(uint8_t *data, unsigned room)
{
    if (sq_stream_at < sizeof pr) {
        unsigned n = sizeof pr - sq_stream_at < room ? (unsigned)(sizeof pr - sq_stream_at) : room;
        memcpy(data, (const uint8_t *)&pr + sq_stream_at, n);
        sq_stream_at += n;
        return (int)n;
    }
    return seq_save_read(data, room);
}
static int sq_stream_write(const uint8_t *data, unsigned bytes)
{
    if (sq_load_at < sizeof pr) {
        unsigned n = sizeof pr - sq_load_at < bytes ? (unsigned)(sizeof pr - sq_load_at) : bytes;
        memcpy((uint8_t *)&pr + sq_load_at, data, n);
        sq_load_at += n; data += n; bytes -= n;
    }
    return bytes ? seq_load_write(data, bytes) : 0;
}
/* Live state that a project keeps goes into its block first. */
static uint32_t sq_project_check(void)
{
    unsigned first = 0, last = 0;
    unsigned chained = !seq_free() && seq_chained(0, &first, &last);
    pr.chain_first = (uint8_t)(chained ? first + 1U : 0); pr.chain_last = (uint8_t)(chained ? last + 1U : 0);
    pr.transpose = (uint8_t)(seq_transposition() ? seq_transposition() + 64 : 0);
    return signature(5381U, &pr, sizeof pr);
}
static int sq_flash_read(uint32_t at, void *data, uint32_t bytes) { return fm1_flash_read(at, data, bytes); }
static int sq_flash_write(uint32_t at, const void *data, uint32_t bytes) { return fm1_flash_write(at, data, bytes); }
static const struct store_flash sq_flash = {sq_flash_read, sq_flash_write, fm1_flash_erase};
static void sq_all_off(void);
static int sq_load(unsigned slot);
static void sq_save(unsigned slot)
{
    if (!sq.store_ok) { sq_toast("SAVE", sq.store_held ? "EDITOR BUSY" : "NO STORAGE", -1); return; }
    sq.want_slot = (uint8_t)slot;
    if (sq_playing() || sq.follow) sq_toast("SAVE", "AFTER STOP", -1);
    else play_release_all();                /* a latched arp would keep the clock, and Flash, waiting */
}
/* Open a project. What is not in a project yet needs a second press. */
static void sq_open(unsigned slot)
{
    uint32_t now = fm1_millis();
    unsigned kept = seq_revision() == sq.kept_revision && sq_project_check() == sq.kept_check;
    if (!kept && sq.want_slot == SQ_NONE && seq_free_events() != SEQ_EVENTS && (sq.confirm_slot != slot || now - sq.confirm_at > 4000U)) {
        sq.confirm_slot = (uint8_t)slot; sq.confirm_at = now;
        sq_toast("NOT SAVED!", "PRESS AGAIN", -1);
        return;
    }
    sq.confirm_slot = SQ_NONE;
    sq_stop(); play_release_all();
    sq.open_revision = seq_revision();
    sq.open_slot = (uint8_t)slot;           /* sq_save_poll: after a save that is still waiting */
}
/* Every frame: autosave of the work, one slice of a running save, opening. */
static void sq_save_poll(uint32_t now)
{
    static uint32_t looked;
    if (!sq.store_ok || sq_playing() || sq.follow || seqadv_clock.running) { sq.dirty_since = now; return; }
    /* Erasing a sector takes tens of milliseconds: saving waits until the
     * hands have been off the panel for a moment. */
    unsigned held = sq.keys_down || sq.pads_down, idle = !held && now - sq.touched >= 1500U;
    if (held || now - sq.touched < 300U) return;
    if (now - looked >= 500U) {             /* what is on the panel differs from the work slot? */
        looked = now;
        unsigned dirty = seq_revision() != sq.work_revision || sq_project_check() != sq.work_check;
        if (dirty && !sq.dirty) sq.dirty_since = now;
        sq.dirty = (uint8_t)dirty;
    }
    if (sq.saving) {
        int r = store_save_step();
        if (r == 1) return;
        sq.saving = 0;
        if (sq.save_slot == SQ_WORK_SLOT) {
            if (!r) { sq.work_revision = sq.run_revision; sq.work_check = sq.run_check; sq.dirty = sq.store_full = 0; looked = now; }
        } else if (!r) {
            sq.kept_revision = sq.run_revision; sq.kept_check = sq.run_check;
            sq_toast("SAVED", store_name(sq.save_slot), -1);
        } else if (seq_revision() != sq.run_revision) { if (sq.want_slot == SQ_NONE) sq.want_slot = sq.save_slot; }   /* edited meanwhile: again */
        else { sq_toast("SAVE", "FAILED", -1); sq.open_slot = SQ_NONE; }     /* do not open over what could not be saved */
        return;
    }
    unsigned wanted = sq.want_slot != SQ_NONE;
    if (!wanted && sq.open_slot != SQ_NONE) {
        unsigned slot = sq.open_slot;
        sq.open_slot = SQ_NONE;
        if (seq_revision() != sq.open_revision) { sq_toast("NOT OPENED", "EDITED", -1); return; }
        int r = sq_load(slot);
        sq_toast(r ? "DAMAGED" : "OPENED", store_name(slot), -1);
        return;
    }
    if (!wanted && !(sq.dirty && idle && now - sq.dirty_since >= SQ_AUTOSAVE_MS && (int32_t)(now - sq.retry_at) >= 0)) return;
    unsigned slot = wanted ? sq.want_slot : SQ_WORK_SLOT;
    char name[STORE_NAME + 1], *p = sq_put(name, "PROJECT ");
    if (slot == SQ_WORK_SLOT) sq_put(name, "WORK"); else sq_number(p, slot + 1L, 2);
    sq.want_slot = SQ_NONE;
    sq.run_check = sq_project_check(); sq.run_revision = seq_revision();
    sq_stream_at = 0; seq_save_begin();
    struct store_stream stream = {(uint32_t)sizeof pr + seq_save_size(), sq_stream_read};
    int r = store_save_begin(slot, name, &stream);
    if (r) { sq_toast("SAVE", r == -2 ? "STORAGE FULL" : "FAILED", -1); sq.retry_at = now + 60000U; sq.open_slot = SQ_NONE; sq.store_full = r == -2; }
    else { sq.saving = 1; sq.save_slot = (uint8_t)slot; }
}

static void sq_apply_sense(void)
{
#ifndef FM1_OPEN_WEB
    smk37_pad_sense(pr.pad_sense);
#endif
}
/* Project settings -> modules, after a load or a change of them. */
static void sq_apply(void)
{
    struct play_arp arp = {sq.arp_on, pr.arp_mode, pr.arp_rate, pr.arp_octaves, pr.arp_gate, pr.arp_latch};
    play_set_arp(&arp);
    play_set_scale(sq.scale_on ? pr.scale : PLAY_SCALE_OFF, pr.root);
    play_set_chord(sq.chord_on ? pr.chord : PLAY_CHORD_OFF);
    unsigned drums = 0;
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) drums |= (seq_track(t)->flags & SEQ_FLAG_DRUM ? 1U : 0U) << t;
    play_set_drum_tracks(drums);
    play_set_repeat(sq.repeat_on ? pr.repeat_rate : 0, 50);
}
static void sq_template(unsigned track, unsigned id)
{
    pr.template_id[track] = (uint8_t)id;
    for (unsigned c = 0; c < SQ_CONTROLS; ++c) {
        struct sq_control *m = &pr.map[track][c];
        const char *label = sq_templates[id].control[c].label;
        m->cc = id == SQ_TEMPLATE_NONE ? SQ_CC_NONE : sq_templates[id].control[c].cc;
        if (c < SQ_SLOT_FADER) m->value = 64;
        memset(m->label, 0, sizeof m->label);
        if (id == SQ_TEMPLATE_NONE) m->label[0] = '-';
        else if (*label) for (unsigned i = 0; i < SQ_LABEL && label[i]; ++i) m->label[i] = label[i];
        else { char s[12], *p = sq_put(s, "CC "); sq_number(p, m->cc, 1); memcpy(m->label, s, strlen(s)); }
    }
}
static void sq_project_defaults(void)
{
    memset(&pr, 0, sizeof pr);
    pr.version = SQ_PROJECT_VERSION; pr.count_in = 1; pr.key_curve = pr.pad_curve = VEL_LINEAR;
    pr.key_fixed = pr.pad_fixed = 100; pr.pad_sense = 2; pr.transpose_latch = 1; pr.gate = 12;
    pr.arp_rate = 24; pr.arp_octaves = 1; pr.arp_gate = 50; pr.repeat_rate = 24;
    pr.scale = PLAY_SCALE_MINOR; pr.chord = PLAY_CHORD_TRIAD;
    static const uint8_t ids[8] = {SQ_TEMPLATE_S1, SQ_TEMPLATE_S1, SQ_TEMPLATE_NONE, SQ_TEMPLATE_NONE,
                                   SQ_TEMPLATE_GENERIC, SQ_TEMPLATE_P6_GRAN, SQ_TEMPLATE_GENERIC, SQ_TEMPLATE_GENERIC};
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) sq_template(t, t < 8 ? ids[t] : SQ_TEMPLATE_GENERIC);
    sq_tempo(120);
}
/* A stored block is data from outside: bring every field into range. */
static int sq_project_valid(void)
{
    if (pr.version != SQ_PROJECT_VERSION) return 0;
#define LIMIT(field, low, high) pr.field = (uint8_t)sq_clamp(pr.field, low, high)
    LIMIT(count_in, 0, 2); LIMIT(click, 0, SEQ_TRACKS); LIMIT(key_curve, 0, VEL_CURVES - 1); LIMIT(pad_curve, 0, VEL_CURVES - 1);
    LIMIT(key_fixed, 1, 127); LIMIT(pad_fixed, 1, 127); LIMIT(pad_sense, 1, 4); LIMIT(key_lock, 0, SEQ_TRACKS);
    LIMIT(pressure, 0, 1); LIMIT(fader_jump, 0, 1); LIMIT(transpose_latch, 0, 1); LIMIT(clock_in, 0, 2); LIMIT(pad_layout, 0, 1);
    LIMIT(gate, 1, 255); LIMIT(slot, 0, SQ_PROJECTS - 1); LIMIT(arp_mode, 0, PLAY_ARP_MODES - 1);
    LIMIT(arp_octaves, 1, 4); LIMIT(arp_gate, 5, 100); LIMIT(arp_latch, 0, 1); LIMIT(scale, 1, PLAY_SCALES - 1);
    LIMIT(root, 0, 11); LIMIT(chord, 1, PLAY_CHORDS - 1);
#undef LIMIT
    unsigned arp = 0, repeat = 0;
    for (unsigned i = 0; i < 8; ++i) { arp |= sq_rates[i] == pr.arp_rate; repeat |= sq_rates[i] == pr.repeat_rate; }
    if (!arp) pr.arp_rate = 24;
    if (!repeat) pr.repeat_rate = 24;
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        if (pr.template_id[t] >= SQ_TEMPLATES) pr.template_id[t] = SQ_TEMPLATE_GENERIC;
        for (unsigned c = 0; c < SQ_CONTROLS; ++c) {
            struct sq_control *m = &pr.map[t][c];
            if (m->cc > 127) m->cc = SQ_CC_NONE;
            m->value &= 127U;
            for (unsigned i = 0; i < SQ_LABEL; ++i) if (m->label[i] && (m->label[i] < ' ' || m->label[i] > '~')) m->label[i] = '_';
        }
    }
    return 1;
}
static void sq_all_off(void)
{
    play_release_all();
    if (sq.bend_active) { sq_bend(sq.bend_track, 64); sq.bend_active = 0; }
    if (sq.mod_active) { sq_slot_send(sq.mod_track, SQ_SLOT_MOD, 0); sq.mod_active = 0; }
    if (sq.sustain) { sq_send((unsigned)sq.sustain - 1U, 0xb0, 64, 0); sq.sustain = 0; }
}
static void sq_track_reset(void)
{
    sq.pads_down = 0; sq.page = 0; sq.step = 0; sq.lane = 0; sq.fader_live = 0; sq.song = 0;
}
/* store_load checks every sector before it hands out the first byte; only
 * then is the current work given up. */
static int sq_load_sink(const uint8_t *data, unsigned bytes)
{
    if (!sq_load_at) { sq_stop(); sq_all_off(); seqadv_clock.running = 0; seq_load_begin(); }
    return sq_stream_write(data, bytes);
}
static int sq_load(unsigned slot)
{
    if (sq.saving) { store_save_cancel(); sq.saving = 0; }
    sq_load_at = 0;
    int r = store_load(slot, sq_load_sink);
    if (r && !sq_load_at) return r;         /* empty or damaged: nothing was touched */
    int ended = seq_load_end();
    if (!r && (ended || sq_load_at != sizeof pr || !sq_project_valid())) r = -3;
    if (r) {
        if (slot != SQ_WORK_SLOT && store_used(SQ_WORK_SLOT) && !sq_load(SQ_WORK_SLOT)) return r;    /* back to the work */
        seq_init(); sq_project_defaults();
    }
    sq_tempo(pr.bpm_low | pr.bpm_high << 8);
    sq_apply(); sq_apply_sense(); sq_track_reset();
    if (pr.chain_first && pr.chain_first <= SEQ_SEQUENCES && pr.chain_last && pr.chain_last <= SEQ_SEQUENCES && !seq_free())
        seq_chain(0, pr.chain_first - 1U, pr.chain_last - 1U);
    if (pr.transpose) seq_transpose(sq_clamp(pr.transpose - 64, -36, 36));
    if (slot != SQ_WORK_SLOT) pr.slot = (uint8_t)slot;
    uint32_t check = sq_project_check(), revision = seq_revision();
    sq.dirty = 0;
    if (slot == SQ_WORK_SLOT) { sq.work_revision = revision; sq.work_check = check; sq.kept_revision = ~revision; }
    else { sq.kept_revision = revision; sq.kept_check = check; sq.work_revision = ~revision; }
    return r;
}
/* Once at start-up, from groove_screen_init. */
static void sq_boot(void)
{
    memset(&sq, 0, sizeof sq);
    seq_set_out(&sq_out);
    seq_init();
    play_init(sq_play_out);
    sq_project_defaults();
    sq.hold = SQ_NONE; sq.repeat_key = SQ_NONE; sq.performing = SQ_NONE; sq.leds = ~0U; sq.window_start = fm1_millis();
    sq.last[0] = 60; sq.last_count = 1; sq.last_velocity = 100;
    sq.store_ok = fm1_flash_size() >= STORE_BYTES && store_open(&sq_flash) == 0;
    sq.want_slot = sq.open_slot = sq.confirm_slot = SQ_NONE;
    sq_apply(); sq_apply_sense();
    sq.work_revision = seq_revision(); sq.work_check = sq_project_check(); sq.kept_revision = ~sq.work_revision;
    if (sq.store_ok && store_used(SQ_WORK_SLOT) && sq_load(SQ_WORK_SLOT)) sq_toast("LAST WORK", "DAMAGED", -1);
    sq.active = 1;
}
/* The scanner lost events: releases may be among them. */
void seqadv_panic(void)
{
    sq_all_off();
    sq.shift = 0; sq.hold = SQ_NONE; sq.pads_down = 0; sq.keys_down = 0; sq.repeat_key = SQ_NONE;
    seq_erase(sq.track, -1, 0); seq_beat_repeat(0); seq_fill(0); sq.performing = SQ_NONE;
}

/* ---- Actions ---- */
/* What follows is one undo entry. The engine keeps the old content of a
 * pattern at its first real change. During a take everything belongs to it. */
static void sq_gesture(void) { if (!(sq.rec && seq_running())) seq_undo_begin(); }
static void sq_audition_end(void)           /* controls heard at a lock value go back */
{
    for (unsigned i = 0; i < sq.auditions; ++i) sq_engine_control(sq.track, sq.audition[i], -1);
    sq.auditions = 0;
}
static void sq_pads_release(void) { sq_audition_end(); sq.pads_down = 0; sq.pads_edited = 0; sq.step_keyed = 0; }
/* The page and the step always lie inside the sequence shown. */
static void sq_view_clamp(void)
{
    unsigned length = seq_pattern(sq.track, sq_seq())->length;
    if (sq.page * 16U >= length) { sq_pads_release(); sq.page = (uint8_t)((length - 1U) / 16U); }
    if (sq.step >= length) sq.step = (uint8_t)(length - 1U);
    if (sq.pads_down && length - sq.page * 16U < 16U && sq.pads_down >> (length - sq.page * 16U)) sq_pads_release();
}
static void sq_undo(void)
{
    if (sq.rec && seq_running()) { sq.rec = 0; }    /* ends the take first, so the undo is that take */
    sq_toast("UNDO", seq_undo() ? "NOTHING" : "DONE", -1);
}
static void sq_select(unsigned track)
{
    if (track >= SEQ_TRACKS || track == sq.track) return;
    if (sq.sustain) { sq_send((unsigned)sq.sustain - 1U, 0xb0, 64, 0); sq.sustain = 0; }
    seq_erase(sq.track, -1, 0); sq_pads_release();
    sq.track = (uint8_t)track; sq.bank = (uint8_t)(track / 8U);
    sq.fader_live = 0; sq.lane = 0;
    sq_view_clamp();
}
static void sq_mute_toggle(unsigned track) { seq_mute(track, seq_mute_pending(track) ? seq_muted(track) : !seq_muted(track)); }
static void sq_page(int page)
{
    int last = (seq_pattern(sq.track, sq_seq())->length - 1) / 16;
    sq_pads_release();
    sq.page = (uint8_t)sq_clamp(page, 0, last);
    sq.step = (uint8_t)(sq.page * 16U + sq.step % 16U); sq_view_clamp();
    char s[14], *p = sq_number(s, sq.page + 1L, 1); p = sq_put(p, " OF "); sq_number(p, last + 1L, 1);
    sq_toast("PAGE", s, -1);
}
static void sq_record(void)
{
    sq.rec = !sq.rec;
    if (sq.rec) seq_undo_begin();           /* one take = one undo */
    else if (sq.counting) sq_stop();
}
static void sq_panic_all(void)
{
    sq_stop(); sq_all_off(); seqadv_clock.running = 0;
    uint16_t done = 0;
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        unsigned bit = 1U << seq_track(t)->channel;
        if (done & bit) continue;
        done |= (uint16_t)bit;
        sq_send(t, 0xb0, 64, 0); sq_send(t, 0xb0, 1, 0); sq_send(t, 0xb0, 123, 0); sq_bend(t, 64);
    }
    sq_toast("PANIC", "ALL OFF", -1);
}
static void sq_tap(uint32_t now)
{
    if (sq.tap_count && now - sq.taps[(sq.tap_count - 1U) & 3U] > 2000U) sq.tap_count = 0;
    if (sq.tap_count >= 4) { memmove(sq.taps, sq.taps + 1, 3 * sizeof sq.taps[0]); sq.tap_count = 3; }
    sq.taps[sq.tap_count++] = now;
    if (sq.tap_count < 2) return;
    uint32_t interval = (now - sq.taps[0]) / (sq.tap_count - 1U);
    if (interval) sq_tempo((int)((60000U + interval / 2U) / interval));
}
static unsigned sq_index(const uint8_t *list, unsigned n, unsigned value)
{ unsigned i = 0; while (i + 1 < n && list[i] != value) ++i; return i; }
static unsigned sq_next(const uint8_t *list, unsigned n, unsigned value, int delta)
{ return list[sq_clamp((int)sq_index(list, n, value) + delta, 0, (int)n - 1)]; }

/* ---- Velocity ---- */
static unsigned sq_curve(unsigned v, unsigned curve, unsigned fixed)
{
    v = v > 127U ? 127U : v ? v : 1U;
    if (curve == VEL_FIXED) return fixed;
    if (curve == VEL_SOFT) { unsigned x = v * 127U, r = 0; while ((r + 1U) * (r + 1U) <= x) ++r; return r; }
    if (curve == VEL_HARD) { v = v * v / 127U; return v ? v : 1U; }
    return v;
}

/* ---- Menu ---- */
enum { M_SYSTEM, M_CHANGE, M_MUTE, M_COUNT_IN, M_CLICK, M_KEY_VEL, M_KEY_FIX, M_PAD_VEL, M_PAD_FIX, M_PAD_SENSE, M_PRESSURE,
       M_KEY_LOCK, M_FADERS, M_TRANSPOSE, M_LAYOUT, M_CLOCK_IN, M_CLOCK_DIN, M_CLOCK_USB, M_CLOCK_BLE,
       M_INSTRUMENT, M_TYPE, M_PORTS, M_FOLLOW, M_PAD_BASE, M_COLOUR, M_COUNT };
static void sq_menu_change(int delta)
{
    unsigned t = sq.track;
#define STEP(value, low, high) sq_clamp((int)(value) + delta, low, high)
    switch (sq.menu) {
    case M_SYSTEM: seq_set_free(delta > 0); break;
    case M_CHANGE: seq_set_change((unsigned)STEP(seq_change(), 0, SEQ_CHANGE_MODES - 1)); break;
    case M_MUTE: seq_set_mute_quantise((unsigned)STEP(seq_mute_quantise(), 0, SEQ_MUTE_MODES - 1)); break;
    case M_COUNT_IN: pr.count_in = (uint8_t)STEP(pr.count_in, 0, 2); break;
    case M_CLICK: pr.click = (uint8_t)STEP(pr.click, 0, SEQ_TRACKS); break;
    case M_KEY_VEL: pr.key_curve = (uint8_t)STEP(pr.key_curve, 0, VEL_CURVES - 1); break;
    case M_KEY_FIX: pr.key_fixed = (uint8_t)STEP(pr.key_fixed, 1, 127); break;
    case M_PAD_VEL: pr.pad_curve = (uint8_t)STEP(pr.pad_curve, 0, VEL_CURVES - 1); break;
    case M_PAD_FIX: pr.pad_fixed = (uint8_t)STEP(pr.pad_fixed, 1, 127); break;
    case M_PAD_SENSE: pr.pad_sense = (uint8_t)STEP(pr.pad_sense, 1, 4); sq_apply_sense(); break;
    case M_PRESSURE: pr.pressure = delta > 0; break;
    case M_KEY_LOCK: pr.key_lock = (uint8_t)STEP(pr.key_lock, 0, SEQ_TRACKS); break;
    case M_FADERS: pr.fader_jump = delta > 0; break;
    case M_TRANSPOSE: pr.transpose_latch = delta > 0; break;
    case M_LAYOUT: pr.pad_layout = delta > 0; break;
    case M_CLOCK_IN: {
        unsigned next = (unsigned)STEP(pr.clock_in, 0, 2);
        if (next == pr.clock_in) break;
        sq_stop(); pr.clock_in = (uint8_t)next; if (!next) sq_tempo((int)seqadv_clock.bpm);
        break; }
    case M_CLOCK_DIN: case M_CLOCK_USB: case M_CLOCK_BLE: {
        unsigned bit = 1U << (sq.menu - M_CLOCK_DIN), ports = seq_clock_ports(), next = delta > 0 ? ports | bit : ports & ~bit;
        /* A receiver that loses its clock while playing gets its Stop now. */
        if (next != ports && !(next & bit) && seq_running()) { const uint8_t stop = 0xfc; sq_emit(bit, &stop, 1); }
        seq_set_clock_ports(next);
        break; }
    case M_INSTRUMENT: sq_all_off(); sq_template(t, (unsigned)STEP(pr.template_id[t], 0, SQ_TEMPLATES - 1)); sq.fader_live = 0; break;
    case M_TYPE: sq_all_off(); seq_set_drum(t, delta > 0); sq_apply(); break;
    case M_PORTS: sq_all_off(); seq_set_ports(t, (unsigned)STEP(seq_track(t)->ports, 0, SEQ_PORTS_ALL)); break;
    case M_FOLLOW: seq_set_transposed(t, delta > 0); break;
    case M_PAD_BASE: seq_set_pad_base(t, (unsigned)STEP(seq_track(t)->pad_base, 0, 112)); break;
    case M_COLOUR: seq_set_colour(t, (seq_track(t)->colour + 16U + (delta > 0 ? 1U : 15U)) & 15U); break;
    default: break;
    }
#undef STEP
}

/* ---- Notes ---- */
static unsigned sq_key_track(void) { return pr.key_lock ? pr.key_lock - 1U : sq.track; }
static unsigned sq_lane_note(unsigned lane) { unsigned n = seq_track(sq.track)->pad_base + lane; return n > 127U ? 127U : n; }
/* Pad -> sound 0..15: the bottom row is 1-8, as on drum machines. */
static unsigned sq_pad_sound(unsigned pad) { return pad >= 8 ? pad - 8 : pad + 8; }
static unsigned sq_pad_note(unsigned pad)
{
    if (sq_is_drum()) return sq_lane_note(sq_pad_sound(pad));
    int note = SQ_KEY_BASE + 12 * sq.octave + (int)sq_pad_sound(pad);
    return (unsigned)sq_clamp(note, 0, 127);
}
/* Keys on a drum track start at its first sound: the T-8's bass drum is the lowest key. */
static int sq_key_note(unsigned key)
{
    unsigned t = sq_key_track();
    return seq_track(t)->flags & SEQ_FLAG_DRUM ? seq_track(t)->pad_base + (int)key : SQ_KEY_BASE + 12 * sq.octave + (int)key;
}
static void sq_erase_begin(void)            /* everything touched while FX is held is one undo */
{
    sq.hold_used = 1;
    if (sq.erase_fresh) { sq_gesture(); sq.erase_fresh = 0; }
}
static void sq_erase_note(int note)
{
    sq_erase_begin();
    if (seq_running()) { seq_erase(sq.track, note, 1); return; }
    if (note < 0) seq_pattern_clear(sq.track, sq_seq()); else seq_lane_clear(sq.track, sq_seq(), (unsigned)note);
}
/* Steps being edited: the held pads, else the one touched last. */
static unsigned sq_edit_first(void)
{ for (unsigned i = 0; i < 16; ++i) if (sq.pads_down & (1U << i)) return sq.page * 16U + i; return sq.step; }
static void sq_edit_begin(void)
{
    /* Held pads: one gesture until they are released. Without: until another
     * step, track or sequence, or a second without a change. */
    uint32_t now = fm1_millis(), context = sq.track | sq_seq() << 4 | (uint32_t)sq.step << 8;
    if (sq.pads_down ? !sq.pads_edited : context != sq.edit_context || now - sq.edit_at > 1000U) sq_gesture();
    sq.pads_edited = sq.pads_down != 0; sq.edit_context = context; sq.edit_at = now;
}
/* A note goes into the step(s) being edited. */
static void sq_step_note_in(int note, unsigned velocity)
{
    note -= sq_shift(sq.track);             /* it will sound as heard now */
    if (note < 0 || note > 127) return;
    sq_edit_begin();
    unsigned t = sq.track, s = sq_seq();
    for (unsigned i = 0; i < 16; ++i) {
        unsigned step = sq.page * 16U + i;
        if (!(sq.pads_down & (1U << i)) && (sq.pads_down || step != sq.step)) continue;
        if (!sq.step_keyed && !sq_is_drum())            /* the first key replaces, the others add */
            for (unsigned id = seq_step_first(t, s, step), next; id != SEQ_NIL; id = next) {
                next = seq_step_next(id);
                if (seq_event(id)->note < 128) seq_remove(t, s, id);
            }
        if (seq_note_add(t, s, step, (unsigned)note, velocity, seq_gate_ticks(pr.gate)) == SEQ_NIL) sq_toast("STEP", "FULL", -1);
    }
    sq.step_keyed = 1;
}
static int sq_step_recording(void) { return sq.pads == PADS_STEP && sq.rec && !sq_playing(); }
static void sq_key(unsigned id, unsigned velocity)
{
    const unsigned modes = PLAY_ARP_MODES;
    unsigned layer = sq.hold == B_REPEAT ? SQ_NONE : sq.hold;
    if (!velocity) {
        if (sq.repeat_key == id) sq.repeat_key = SQ_NONE;
        if (sq.keys_down) --sq.keys_down;
        if (sq.hold == B_FX && seq_running()) seq_erase(sq.track, sq_key_note(id), 0);
        play_event(PLAY_KEYS, id, sq_key_track(), 0, 0);
        if (!sq.keys_down && sq.step_keyed && !sq.pads_down && sq_step_recording()) {
            /* Step recording: the chord is in, go to the next step. */
            sq.step = (uint8_t)((sq.step + 1U) % seq_pattern(sq.track, sq_seq())->length);
            sq.page = (uint8_t)(sq.step / 16U);
        }
        if (!sq.keys_down && !sq.pads_down) sq.step_keyed = 0;     /* a held step keeps collecting */
        return;
    }
    ++sq.keys_down;
    int note = sq_key_note(id);
    if (note < 0 || note > 127) return;
    if (sq.shift || layer == B_ARP || (sq.hold == B_REPEAT && id >= KEY_RATE && id < KEY_RATE + 8U)) {
        uint32_t now = fm1_millis();
        unsigned arp = layer == B_ARP;
        if (id < modes) { pr.arp_mode = (uint8_t)id; sq_toast("ARP", play_arp_name(id), -1); }
        else if (id == KEY_ARP_OCT) { pr.arp_octaves = (uint8_t)(pr.arp_octaves % 4U + 1U); sq_toast_number("ARP OCTAVES", pr.arp_octaves, -1); }
        else if (id == KEY_ARP_LATCH) { pr.arp_latch ^= 1U; sq_toast("ARP LATCH", pr.arp_latch ? "ON" : "OFF", -1); }
        else if (id == KEY_GATE_UP || id == KEY_GATE_DOWN) {
            int d = id == KEY_GATE_UP ? 1 : -1;
            if (arp) { pr.arp_gate = (uint8_t)sq_clamp(pr.arp_gate + 5 * d, 5, 100); sq_toast_number("ARP GATE %", pr.arp_gate, pr.arp_gate); }
            else { pr.gate = (uint8_t)sq_clamp(pr.gate + 3 * d, 3, 255); sq_toast_number("NOTE LENGTH", (int)seq_gate_ticks(pr.gate), -1); }
        } else if (id == KEY_TAP) { sq_tap(now); sq_toast_number("TEMPO", (int)seqadv_clock.bpm, -1); }
        else if (id == KEY_TEMPO_UP || id == KEY_TEMPO_DOWN) {
            sq_tempo((int)seqadv_clock.bpm + (id == KEY_TEMPO_UP ? 1 : -1));
            sq_toast_number("TEMPO", (int)seqadv_clock.bpm, -1);
            sq.repeat_key = (uint8_t)id; sq.repeat_at = now + 400U;
        } else if (id == KEY_SWING_UP || id == KEY_SWING_DOWN) {
            seq_set_swing((unsigned)sq_clamp((int)seq_swing() + (id == KEY_SWING_UP ? 1 : -1), 0, SEQ_SWINGS - 1));
            sq_toast_number("SWING %", (int)seq_swing_percent(seq_swing()), -1);
        } else if (id >= KEY_RATE && id < KEY_RATE + 8U) {
            unsigned rate = sq_rates[id - KEY_RATE]; char s[8]; sq_rate_name(s, rate);
            if (arp) pr.arp_rate = (uint8_t)rate; else if (sq.hold == B_REPEAT) pr.repeat_rate = (uint8_t)rate;
            else (void)seq_set_rate(sq.track, sq_seq(), rate);
            sq_toast(arp ? "ARP RATE" : sq.hold == B_REPEAT ? "REPEAT RATE" : "STEP RATE", s, -1);
        } else if (id == KEY_RESET) sq_panic_all();
        sq_apply();
        return;
    }
    if (layer == B_SCALE) {                 /* transpose: C4 (key 13) = 0 */
        int semitones = (int)id - 12; char s[8], *p = s;
        if (semitones > 0) *p++ = '+';
        sq_number(p, semitones, 1);
        seq_transpose(semitones); sq_toast("TRANSPOSE", s, -1);
        return;
    }
    if (layer == B_PARA) {
        if (id < 16) { sq_all_off(); seq_set_channel(sq.track, id); sq_toast_number("CHANNEL", (int)id + 1, -1); }
        return;
    }
    if (layer == B_FX) { sq_erase_note(note); return; }
    velocity = sq_curve(velocity, pr.key_curve, pr.key_fixed);
    if (sq.keys_down == 1) sq.last_count = 0;
    uint8_t chord[PLAY_CHORD];
    unsigned track = sq_key_track(), n = 1;
    chord[0] = (uint8_t)note;               /* drums: always the key itself */
    if (!(seq_track(track)->flags & SEQ_FLAG_DRUM)) n = play_chord_notes(play_snap((unsigned)note), chord);
    for (unsigned i = 0; i < n; ++i) {
        unsigned known = 0;
        for (unsigned k = 0; k < sq.last_count; ++k) known |= sq.last[k] == chord[i];
        if (!known && sq.last_count < 4) sq.last[sq.last_count++] = chord[i];
        if (track == sq.track && sq.pads == PADS_STEP && (sq.pads_down || sq_step_recording()))
            sq_step_note_in(chord[i], velocity);
    }
    sq.last_velocity = (uint8_t)velocity;
    if (track == sq.track && sq_is_drum()) {
        int lane = note - seq_track(track)->pad_base;
        if (lane >= 0 && lane < 16) sq.lane = (uint8_t)lane;
    }
    play_event(PLAY_KEYS, id, track, (unsigned)note, velocity);
}

/* ---- Pads ---- */
static void sq_step_toggle(unsigned step)
{
    unsigned t = sq.track, s = sq_seq();
    int shift = sq_shift(t);
    if (step >= seq_pattern(t, s)->length) return;
    sq_gesture();
    if (sq_is_drum()) {
        unsigned note = sq_lane_note(sq.lane), id = seq_find(t, s, step, note);
        if (id != SEQ_NIL) seq_remove(t, s, id);
        else (void)seq_note_add(t, s, step, note, sq.last_velocity, seq_gate_ticks(pr.gate));
    } else if (seq_step_notes(t, s, step)) seq_step_clear(t, s, step);
    else for (unsigned i = 0; i < sq.last_count; ++i) {
        int note = sq.last[i] - shift;
        if (note >= 0 && note < 128) (void)seq_note_add(t, s, step, (unsigned)note, sq.last_velocity, seq_gate_ticks(pr.gate));
    }
    sq.step = (uint8_t)step;
}
enum { SQ_PAD_FILL = 15 };
static const uint8_t sq_loops[8] = {1, 2, 3, 4, 6, 8, 12, 16};     /* beat repeat, in 1/16 */
/* 16 levels: the pads are velocities 8, 16 .. 127 of one sound. */
static unsigned sq_level_velocity(unsigned pad) { unsigned v = (sq_pad_sound(pad) + 1U) * 8U; return v > 127U ? 127U : v; }
static void sq_pad(unsigned id, unsigned velocity)
{
    unsigned bit = 1U << id;
    if (!velocity) {
        play_event(PLAY_PADS, id, sq.track, 0, 0);
        if (sq.performing == id) { seq_beat_repeat(0); sq.performing = SQ_NONE; }
        if (id == SQ_PAD_FILL) seq_fill(0);
        if (sq.hold == B_FX && seq_running()) seq_erase(sq.track, sq.pads == PADS_PLAY ? (int)sq_pad_note(id) : -1, 0);
        if (sq.pads_down & bit) {
            if (!sq.pads_edited && fm1_millis() - sq.pad_since < 350U) sq_step_toggle(sq.page * 16U + id);
            sq.pads_down &= (uint16_t)~bit;
            if (!sq.pads_down) sq_pads_release();
            sq.step_keyed = 0;
        }
        if (sq.hold == B_SEQ && sq.seq_first == id) sq.seq_first = SQ_NONE;
        return;
    }
    if (sq.view == VIEW_SONG && sq.hold == SQ_NONE) {   /* write the song: each tap adds a sequence after the cursor */
        if (sq.shift && seq_free()) { seq_scene_store(id); sq_toast_number("SCENE SAVED", (int)id + 1, -1); return; }
        unsigned at = seq_song_length() ? sq.song + 1U : 0;
        if (seq_song_insert(at, id, 1)) sq_toast("SONG", "FULL", -1); else sq.song = (uint8_t)at;
        return;
    }
    switch (sq.hold) {
    case B_REPEAT:                          /* on the track pads: loop the last steps, or fill */
        if (sq.pads != PADS_TRACK) break;
        if (id < 8) { sq.performing = (uint8_t)id; seq_beat_repeat(sq_loops[id]); } else if (id == SQ_PAD_FILL) seq_fill(1);
        return;
    case B_PARA: sq_select(id); return;
    case B_SEQ:
        if (sq.shift) {
            unsigned from = sq_seq();
            if (id == from) return;
            sq_gesture();
            int r = seq_free() ? seq_pattern_copy(sq.track, from, sq.track, id) : seq_sequence_copy(from, id);
            sq_toast_number(r ? "NO ROOM" : "COPIED TO", (int)id + 1, -1);
        } else if (sq.seq_first != SQ_NONE && sq.seq_first != id) { seq_chain(sq.track, sq.seq_first, id); sq_toast("CHAIN", "ON", -1); }
        else { sq.seq_first = (uint8_t)id; seq_select(sq.track, id); }
        return;
    case B_PATCH:
        if (sq_is_drum()) { unsigned lane = sq_pad_sound(id); seq_lane_mute(sq.track, lane, !seq_lane_muted(sq.track, lane)); }
        return;
    case B_ARP: if (id < PLAY_ARP_MODES) { pr.arp_mode = (uint8_t)id; sq_apply(); } return;
    case B_SCALE: if (id && id < PLAY_SCALES) { pr.scale = (uint8_t)id; sq.scale_on = 1; } else if (!id) sq.scale_on = 0; sq_apply(); return;
    case B_CHORD:
        if (id == PLAY_CHORD_MEMORY) play_chord_memory(sq.last, sq.last_count);
        if (id && id < PLAY_CHORDS) { pr.chord = (uint8_t)id; sq.chord_on = 1; } else if (!id) sq.chord_on = 0;
        sq_apply(); return;
    case B_GLOBE:
        if (id >= SQ_PROJECTS) return;
        if (sq.delete_slot) {
            if (sq.delete_slot != id + 1U) return;
            sq.delete_slot = 0;
            if (sq_playing() || seqadv_clock.running || sq.saving) { sq_toast("DELETE", "STOP FIRST", -1); return; }
            sq_toast(store_delete(id) ? "NOT DELETED" : "DELETED", "", -1);
            sq.kept_revision = ~seq_revision(); sq.retry_at = fm1_millis(); sq.store_full = 0;
            return;
        }
        if (sq.shift || !store_used(id)) { pr.slot = (uint8_t)id; sq_save(id); }
        else sq_open(id);
        return;
    case B_FX:
        if (sq.pads == PADS_STEP) {
            unsigned step = sq.page * 16U + id;
            if (step < seq_pattern(sq.track, sq_seq())->length) { sq_erase_begin(); seq_step_clear(sq.track, sq_seq(), step); }
        } else if (sq.pads == PADS_PLAY) sq_erase_note((int)sq_pad_note(id));
        else if (id < 8) { sq_select(sq.bank * 8U + id); sq_erase_note(-1); }
        return;
    default: break;
    }
    if (sq.pads == PADS_STEP) {
        unsigned step = sq.page * 16U + id;
        if (step >= seq_pattern(sq.track, sq_seq())->length) return;
        if (!sq.pads_down) { sq.pads_edited = 0; sq.pad_since = fm1_millis(); }
        sq.pads_down |= (uint16_t)bit; sq.step = (uint8_t)step; sq.step_keyed = 0;
    } else if (sq.pads == PADS_PLAY) {
        if (sq.second) { play_event(PLAY_PADS, id, sq.track, sq_is_drum() ? sq_lane_note(sq.lane) : sq.last[0], sq_level_velocity(id)); return; }
        if (sq_is_drum()) sq.lane = (uint8_t)sq_pad_sound(id);
        velocity = sq_curve(velocity, pr.pad_curve, pr.pad_fixed);
        sq.last_velocity = (uint8_t)velocity;
        if (!sq_is_drum()) { sq.last[0] = (uint8_t)sq_pad_note(id); sq.last_count = 1; }
        play_event(PLAY_PADS, id, sq.track, sq_pad_note(id), velocity);
    } else if (pr.pad_layout) { if (sq.shift) sq_mute_toggle(id); else sq_select(id); }
    else if (id < 8) sq_select(sq.bank * 8U + id);
    else sq_mute_toggle(sq.bank * 8U + id - 8U);
}

/* ---- Buttons ---- */
static void sq_mode(unsigned pads)
{
    if (sq.view == VIEW_MAIN && sq.pads == pads) sq.second ^= 1U;     /* again: the second view */
    else { sq.pads = (uint8_t)pads; sq.second = 0; }
    sq.view = VIEW_MAIN; sq_pads_release(); sq.step_page = 0;
}
static void sq_button_tap(unsigned id)
{
    switch (id) {
    case B_PARA: sq_mode(PADS_TRACK); return;
    case B_SEQ: sq_mode(PADS_STEP); return;
    case B_PATCH: sq_mode(PADS_PLAY); return;
    case B_ARP: sq.arp_on ^= 1U; sq_toast("ARP", sq.arp_on ? "ON" : "OFF", -1); break;
    case B_SCALE: sq.scale_on ^= 1U; sq_toast("SCALE", sq.scale_on ? play_scale_name(pr.scale) : "OFF", -1); break;
    case B_CHORD: sq.chord_on ^= 1U; sq_toast("CHORD", sq.chord_on ? play_chord_name(pr.chord) : "OFF", -1); break;
    case B_REPEAT: sq.repeat_on = !sq.repeat_was; sq_toast("NOTE REPEAT", sq.repeat_on ? "ON" : "OFF", -1); break;
    case B_FX: sq_undo(); return;
    case B_GLOBE:
        if (sq.shift_first) { sq.view = sq.view == VIEW_DIAG ? VIEW_MAIN : VIEW_DIAG; return; }
        sq.view = sq.view == VIEW_MAIN ? VIEW_MENU : VIEW_MAIN; return;
    default: return;
    }
    sq_apply();
}
static void sq_button(unsigned id, int down)
{
    switch (id) {
    case B_PARA: case B_SEQ: case B_PATCH: case B_ARP: case B_REPEAT: case B_SCALE: case B_CHORD: case B_FX: case B_GLOBE:
        if (down) {
            if (sq.hold != SQ_NONE) return;
            sq.shift_first = sq.shift; sq.delete_slot = 0;
            sq.hold = (uint8_t)id; sq.hold_used = 0; sq.hold_since = fm1_millis(); sq.seq_first = SQ_NONE; sq.erase_fresh = 1;
            if (id == B_REPEAT) { sq.repeat_was = sq.repeat_on; sq.repeat_on = 1; sq_apply(); }
        } else if (sq.hold == id) {
            unsigned tapped = !sq.hold_used && fm1_millis() - sq.hold_since < SQ_TAP_MS;
            sq.hold = SQ_NONE;
            if (id == B_FX) seq_erase(sq.track, -1, 0);
            if (id == B_SCALE && !tapped && !pr.transpose_latch) seq_transpose(0);
            if (id == B_REPEAT && !tapped) { sq.repeat_on = sq.repeat_was; sq_apply(); }
            if (tapped) sq_button_tap(id);
        }
        return;
    default: break;
    }
    if (!down) return;
    int delta = id == B_RIGHT || id == B_OCT_UP ? 1 : -1;
    switch (id) {
    case B_PLAY: if (sq.shift) sq_panic_all(); else if (sq_playing() || sq.follow) sq_stop(); else sq_play(); break;
    case B_REC: if (sq.shift) sq_save(pr.slot); else sq_record(); break;
    case B_FADER_BANK: sq_select((sq.bank ^ 1U) * 8U + sq.track % 8U); break;
    case B_LEFT: case B_RIGHT:
        if (sq.view == VIEW_MENU) sq.menu = (uint8_t)sq_clamp(sq.menu + delta, 0, M_COUNT);
        else if (sq.view == VIEW_SONG) sq.song = (uint8_t)sq_clamp(sq.song + delta, 0, sq_clamp((int)seq_song_length() - 1, 0, SEQ_SONG - 1));
        else if (sq.pads == PADS_STEP) sq_page(sq.page + delta);
        else sq_select((sq.track + SEQ_TRACKS + (unsigned)delta) % SEQ_TRACKS);
        break;
    case B_OCT_DOWN: case B_OCT_UP:
        if (sq_is_drum() && sq.pads != PADS_TRACK) {    /* next 16 sounds: the P-6 has 48 */
            int base = seq_track(sq.track)->pad_base + 16 * delta;
            if (base < 0 || base > 112) break;
            for (unsigned lane = 0; lane < 16; ++lane) seq_lane_mute(sq.track, lane, 0);
            seq_set_pad_base(sq.track, (unsigned)base); sq_toast_number("SOUNDS FROM", base, -1);
            break;
        }
        sq.octave = (int8_t)sq_clamp(sq.octave + delta, -3, 3); sq_toast_number("OCTAVE", sq.octave, -1);
        break;
    default: break;                         /* BT: M-VAVE's library */
    }
}

static const char *const sq_global_names[8];
static void sq_global_text(unsigned id, char *s);
static void sq_editor_yield(void);          /* seqadv_remote.inc */
/* Pad LED frame mode (app/board/panel.c, DIAG LED view). */
static unsigned sq_led_mode_now;
static void sq_led_mode(int delta)
{
    sq_led_mode_now = (sq_led_mode_now + SMK37_RGB_MODES + (delta > 0 ? 1U : SMK37_RGB_MODES - 1U)) % SMK37_RGB_MODES;
#ifndef FM1_OPEN_WEB
    smk37_rgb_mode(sq_led_mode_now);
#endif
}

/* ---- Knobs, faders, wheels ---- */
/* The eight SHIFT knobs, on every screen. */
static void sq_global_knob(unsigned id, int delta)
{
    unsigned t = sq.track, s = sq_seq();
    char v[14];
    switch (id) {
    case 0: sq_tempo((int)seqadv_clock.bpm + delta); break;
    case 1: seq_set_swing((unsigned)sq_clamp((int)seq_swing() + delta, 0, SEQ_SWINGS - 1)); break;
    case 2: seq_set_length(t, s, (unsigned)sq_clamp(seq_pattern(t, s)->length + delta, 1, SEQ_STEPS));
            sq_view_clamp();
            break;
    case 3: (void)seq_set_rate(t, s, sq_next(sq_rates, 8, seq_pattern(t, s)->rate, delta)); break;
    case 4: pr.gate = (uint8_t)seq_gate_code((unsigned)sq_clamp((int)seq_gate_ticks(pr.gate) + 3 * delta, 3, 384)); break;
    case 5: seq_set_record_grid(sq_next(sq_grids, 6, seq_record_grid(), delta), seq_record_strength()); break;
    case 6: seq_set_record_grid(seq_record_grid(), (unsigned)sq_clamp((int)seq_record_strength() + 5 * delta, 0, 100)); break;
    default: seq_transpose(sq_clamp(seq_transposition() + delta, -36, 36)); break;
    }
    sq_global_text(id, v); sq_toast(sq_global_names[id], v, -1);
}
/* STEP page: properties of the notes in the edited step(s). */
static void sq_step_knob(unsigned id, int delta)
{
    unsigned t = sq.track, s = sq_seq();
    if (id == 0 && sq_is_drum()) { sq.lane = (uint8_t)sq_clamp(sq.lane + delta, 0, 15); return; }
    unsigned reset = sq.hold == B_FX;       /* FX + knob: that property back to normal */
    if (reset) { if (!id) return; sq_erase_begin(); delta = -1; } else sq_edit_begin();
    for (unsigned i = 0; i < 16; ++i) {
        unsigned step = sq.page * 16U + i;
        if (!(sq.pads_down & (1U << i)) && (sq.pads_down || step != sq.step)) continue;
        if (id == 7) {                      /* K8 left: remove the step's control locks */
            for (unsigned e = seq_step_first(t, s, step), next; delta < 0 && e != SEQ_NIL; e = next) {
                next = seq_step_next(e);
                if (seq_event(e)->note >= 128) seq_remove(t, s, e);
            }
            continue;
        }
        if (id == 0) {                      /* K1: move the chord */
            uint8_t note[16], velocity[16], gate[16], timing[16], cond[16]; unsigned n = 0;
            for (unsigned e = seq_step_first(t, s, step), next; e != SEQ_NIL && n < 16; e = next) {
                const struct seq_event *ev = seq_event(e);
                next = seq_step_next(e);
                if (ev->note >= 128) continue;
                note[n] = ev->note; velocity[n] = ev->velocity; gate[n] = ev->gate; timing[n] = ev->timing; cond[n++] = ev->cond;
            }
            int fits = 1;
            for (unsigned k = 0; k < n; ++k) fits &= note[k] + delta >= 0 && note[k] + delta <= 127;
            if (!fits) continue;
            for (unsigned k = 0; k < n; ++k) seq_remove(t, s, seq_find(t, s, step, note[k]));
            for (unsigned k = 0; k < n; ++k) {
                unsigned e = seq_note_add(t, s, step, (unsigned)(note[k] + delta), velocity[k], seq_gate_ticks(gate[k]));
                if (e != SEQ_NIL) seq_note_change(t, s, e, -1000, -1000, (int)(timing[k] & 63U) - 32, (int)(timing[k] >> 6) + 1, cond[k]);
            }
            continue;
        }
        for (unsigned e = seq_step_first(t, s, step), next; e != SEQ_NIL; e = next) {
            const struct seq_event *ev = seq_event(e);
            next = seq_step_next(e);
            if (ev->note >= 128 || (sq_is_drum() && ev->note != sq_lane_note(sq.lane))) continue;
            int velocity = -1000, gate = -1000, nudge = -1000, ratchet = -1000, cond = -1000;
            if (id == 1) velocity = ev->velocity + delta;
            else if (id == 2) gate = sq_clamp((int)seq_gate_ticks(ev->gate) + 3 * delta, 1, 2004);
            else if (id == 3) nudge = sq_clamp(seq_event_nudge(e) + delta, -24, 23);
            else if (id == 4) cond = sq_clamp((ev->cond > 100 ? 100 : ev->cond) + 5 * delta, 5, 100);
            else if (id == 5) { cond = ev->cond < 100 ? 100 : ev->cond; cond = sq_clamp(cond + delta, SEQ_COND_ALWAYS, SEQ_COND_LAST); }
            else ratchet = sq_clamp((int)seq_event_ratchet(e) + delta, 1, 4);
            if (reset) { velocity = id == 1 ? 100 : -1000; gate = id == 2 ? (int)seq_gate_ticks(pr.gate) : -1000; nudge = id == 3 ? 0 : -1000;
                         cond = id == 4 || id == 5 ? SEQ_COND_ALWAYS : -1000; ratchet = id == 6 ? 1 : -1000; }
            seq_note_change(t, s, e, velocity, gate, nudge, ratchet, cond);
        }
    }
}
/* A knob or fader of the track moved to a new value. */
static void sq_control(unsigned slot, int value)
{
    struct sq_control *m = &pr.map[sq.track][slot];
    char label[SQ_LABEL + 1];
    memcpy(label, m->label, SQ_LABEL); label[SQ_LABEL] = 0;
    value = sq_clamp(value, 0, 127);
    if (sq.hold == B_FX) { sq_erase_begin(); seq_lock_clear(sq.track, sq_seq(), slot); sq_toast(label, "ERASED", -1); return; }
    if (m->cc == SQ_CC_NONE) { sq_toast("NOT MAPPED", "", -1); return; }
    if (sq.pads == PADS_STEP && sq.pads_down) {     /* hold step + control: lock */
        sq_edit_begin();
        for (unsigned i = 0; i < 16; ++i)
            if ((sq.pads_down & (1U << i)) && seq_lock_set(sq.track, sq_seq(), sq.page * 16U + i, slot, (unsigned)value, 0, 1) == SEQ_NIL) sq_toast("STEP", "FULL", -1);
        if (!seq_running()) {               /* hear it; back to normal when the pads are released */
            unsigned known = 0;
            for (unsigned i = 0; i < sq.auditions; ++i) known |= sq.audition[i] == slot;
            if (!known && sq.auditions < sizeof sq.audition) { sq.audition[sq.auditions++] = (uint8_t)slot; known = 1; }
            if (known) sq_slot_send(sq.track, slot, (unsigned)value);
        }
        sq_toast_number(label, value, value);
        return;
    }
    if (value != m->value) {
        m->value = (uint8_t)value;
        sq_slot_send(sq.track, slot, (unsigned)value);
        if (sq.rec && seq_running()) seq_record_control(sq.track, slot, (unsigned)value);
    }
    sq_toast_number(label, value, value);
}
static void sq_encoder(unsigned id, int delta)
{
    if (id >= SQ_KNOBS) return;
    if (sq.shift) { sq_global_knob(id, delta); return; }
    if (sq.hold == B_ARP || (sq.hold == B_REPEAT && !id)) {
        if (sq.hold == B_REPEAT) pr.repeat_rate = (uint8_t)sq_next(sq_rates, 8, pr.repeat_rate, delta);
        else if (id == 0) pr.arp_mode = (uint8_t)sq_clamp(pr.arp_mode + delta, 0, PLAY_ARP_MODES - 1);
        else if (id == 1) pr.arp_rate = (uint8_t)sq_next(sq_rates, 8, pr.arp_rate, delta);
        else if (id == 2) pr.arp_octaves = (uint8_t)sq_clamp(pr.arp_octaves + delta, 1, 4);
        else if (id == 3) pr.arp_gate = (uint8_t)sq_clamp(pr.arp_gate + 5 * delta, 5, 100);
        else if (id == 4) pr.arp_latch = delta > 0;
        sq.hold_used = 1; sq_apply();
        return;
    }
    if (sq.hold == B_SCALE) { if (!id) pr.root = (uint8_t)sq_clamp(pr.root + delta, 0, 11); sq.hold_used = 1; sq_apply(); return; }
    if (sq.hold == B_GLOBE) {               /* K2: choose a project to delete, then tap its pad */
        sq.hold_used = 1;
        if (id != 1) return;
        int n = sq.delete_slot;
        do n += delta > 0 ? 1 : -1; while (n > 0 && n <= SQ_PROJECTS && !store_used((unsigned)n - 1U));
        if (n >= 0 && n <= SQ_PROJECTS) sq.delete_slot = (uint8_t)n;
        if (sq.delete_slot) { char s[14]; sq_number(sq_put(s, "TAP PAD "), sq.delete_slot, 1); sq_toast("DELETE?", s, -1); }
        return;
    }
    if (sq.hold == B_SEQ) {
        sq.hold_used = 1;
        if (id == 0) seq_set_free(delta > 0);
        else if (id == 1) seq_set_change((unsigned)sq_clamp((int)seq_change() + delta, 0, SEQ_CHANGE_MODES - 1));
        else if (id == 2) { seq_song_mode(delta > 0); }
        return;
    }
    if (sq.view == VIEW_DIAG) { if (!id) sq.diag_page = (uint8_t)(delta > 0); else if (id == 1 && sq.diag_page) sq_led_mode(delta); return; }
    if (sq.view == VIEW_MENU) {
        if (id == 0) sq.menu = (uint8_t)sq_clamp(sq.menu + delta, 0, M_COUNT);
        else if (id == 1) { if (sq.menu == M_COUNT) sq.view = VIEW_SONG; else sq_menu_change(delta); }
        return;
    }
    if (sq.view == VIEW_SONG) {
        unsigned n = seq_song_length();
        const struct seq_song_entry *e = seq_song_entry(sq.song);
        if (id == 0) { sq.song = (uint8_t)sq_clamp(sq.song + delta, 0, n ? (int)n - 1 : 0); if (!seq_running()) seq_song_seek(sq.song); }
        else if (id == 1 && e) seq_song_change(sq.song, (unsigned)sq_clamp(e->scene + delta, 0, SEQ_SEQUENCES - 1), e->repeats);
        else if (id == 2 && e) seq_song_change(sq.song, e->scene, (unsigned)sq_clamp(e->repeats + delta, 1, 99));
        else if (id == 3 && e && delta < 0) { seq_song_remove(sq.song); if (sq.song && sq.song >= n - 1U) --sq.song; }
        else if (id == 4) seq_song_loop(delta > 0);
        else if (id == 5) seq_song_mode(delta > 0);
        return;
    }
    if (sq.pads == PADS_STEP && !sq.step_page) { sq_step_knob(id, delta); return; }
    unsigned slot = (sq.pads == PADS_STEP ? sq.step_page - 1U : sq.knob_bank) * SQ_KNOBS + id;
    int now = -1;
    if (sq.pads == PADS_STEP && sq.pads_down) now = seq_lock_get(sq.track, sq_seq(), sq_edit_first(), slot);
    if (now < 0) now = pr.map[sq.track][slot].value;
    sq_control(slot, now + delta);
}
/* Faders share an analog switch with the pads, so a hard pad hit can move
 * their reading a little: a resting fader needs a change of 3 to wake up,
 * and stays awake while it moves. Then PICKUP: nothing is sent until the
 * fader reaches the control's value, unless FADERS is set to JUMP. */
static void sq_fader(unsigned id, int value)
{
    static uint32_t moved[SQ_FADERS];
    unsigned bit = 1U << id, slot = SQ_SLOT_FADER + id;
    uint32_t now = fm1_millis();
    if (!(sq.fader_seen & bit)) {           /* start-up report: that is where it stands */
        sq.fader_seen |= (uint8_t)bit; sq.fader_at[id] = (uint8_t)value; moved[id] = now - 1000U;
        return;
    }
    int from = sq.fader_at[id], change = value - from;
    if (now - moved[id] > 300U && change < 3 && change > -3) return;
    moved[id] = now; sq.fader_at[id] = (uint8_t)value;
    if (sq.pads == PADS_STEP && sq.pads_down) { sq_control(slot, value); return; }
    int target = pr.map[sq.track][slot].value;
    if (!pr.fader_jump && !(sq.fader_live & bit) && sq.hold != B_FX) {
        if ((from < target && value < target) || (from > target && value > target)) {
            char s[14], *p = sq_number(s, value, 1); p = sq_put(p, ">"); sq_number(p, target, 1);
            sq_toast("PICK UP", s, value);
            return;
        }
    }
    sq.fader_live |= (uint8_t)bit;
    sq_control(slot, value);
}
/* Wheels go to the track they were moved on until they are back at rest. */
static void sq_wheel(unsigned id, int value)
{
    static uint8_t seen, last[2] = {64, 0};
    unsigned i = id - SQ_FADER_PITCH;
    if (!(seen & (1U << i))) { seen |= (uint8_t)(1U << i); last[i] = (uint8_t)value; if (value == (i ? 0 : 64)) return; }
    int change = value - last[i], rest = i ? 0 : 64;
    if (!change || (value != rest && change == 1 && i && last[i]) || (value != rest && change == -1 && i)) return;   /* mod wheel noise */
    last[i] = (uint8_t)value;
    unsigned slot = i ? SQ_SLOT_MOD : SQ_SLOT_PITCH;
    if (sq.hold == B_FX) { sq_erase_begin(); seq_lock_clear(sq.track, sq_seq(), slot); sq_toast(i ? "MOD WHEEL" : "PITCH", "ERASED", -1); return; }
    unsigned track = sq.track;
    if (i) { if (value == rest || sq.mod_active) track = sq.mod_track; else { sq.mod_track = sq.track; } sq.mod_active = value != rest; }
    else { if (value == rest || sq.bend_active) track = sq.bend_track; else { sq.bend_track = sq.track; } sq.bend_active = value != rest; }
    sq_slot_send(track, slot, (unsigned)value);
    if (sq.rec && seq_running()) { seq_record_control(track, slot, (unsigned)value); if (value == rest) seq_record_control_end(track, slot); }
    if (i) sq_toast_number("MOD WHEEL", value, value); else sq_toast_number("PITCH", value - 64, value);
}
static void sq_pressure(unsigned pad, unsigned value)
{
    static uint8_t sent;
    if (value > 127U) value = 127;
    play_pressure(PLAY_PADS, pad, value);
    if (!pr.pressure || sq.pads != PADS_PLAY) return;
    if (value == sent || (value && (value > sent ? value - sent : sent - value) < 4U)) return;
    sent = (uint8_t)value; sq_send(sq.track, 0xd0, value, 0);
}

/* Every panel event, from smk37_control_event (app/smk37_controls.c). */
void seqadv_event(unsigned kind, unsigned id, int value)
{
    if (!sq.active) return;
    sq.touched = fm1_millis();
    if (kind != SMK37_PRESSURE) { sq.kind = (uint8_t)kind; sq.id = (uint8_t)id; sq.value = (int16_t)value; ++sq.events; }
    if (kind == SMK37_BUTTON && id == B_KNOB_BANK) {
        uint32_t now = fm1_millis();
        if (value) { sq.shift = 1; sq.shift_used = 0; sq.shift_since = now; }
        else {
            if (sq.shift && !sq.shift_used && now - sq.shift_since < SQ_TAP_MS) {
                if (sq.pads == PADS_STEP) sq.step_page = (uint8_t)((sq.step_page + 1U) % (SQ_KNOB_BANKS + 1U));
                else sq.knob_bank = (uint8_t)((sq.knob_bank + 1U) % SQ_KNOB_BANKS);
            }
            sq.shift = 0;
        }
        return;
    }
    /* A pattern arriving from the editor and an edit on the panel exclude each other. */
    if (value && kind != SMK37_PRESSURE && kind != SMK37_FADER && kind != SMK37_PEDAL &&
        (kind != SMK37_KEY || sq.pads == PADS_STEP || sq.hold != SQ_NONE)) sq_editor_yield();
    if (value && kind != SMK37_PRESSURE && kind != SMK37_FADER) {
        if (sq.shift) sq.shift_used = 1;
        if (sq.hold != SQ_NONE && !(kind == SMK37_BUTTON && id == sq.hold)) sq.hold_used = 1;
    }
    if (kind == SMK37_KEY && id < SQ_KEYS) sq_key(id, value > 0 ? (unsigned)value : 0);
    else if (kind == SMK37_PAD && id < SQ_PADS) sq_pad(id, value > 0 ? (unsigned)value : 0);
    else if (kind == SMK37_PRESSURE && id < SQ_PADS) sq_pressure(id, value > 0 ? (unsigned)value : 0);
    else if (kind == SMK37_BUTTON) sq_button(id, value);
    else if (kind == SMK37_ENCODER && value) sq_encoder(id, value);
    else if (kind == SMK37_FADER && id < SQ_FADERS) sq_fader(id, sq_clamp(value, 0, 127));
    else if (kind == SMK37_FADER && id <= SQ_FADER_MOD) sq_wheel(id, sq_clamp(value, 0, 127));
    else if (kind == SMK37_PEDAL) {
        unsigned down = value >= 64, track = sq.sustain ? sq.sustain - 1U : sq_key_track();
        if (down != (sq.sustain != 0)) { sq_send(track, 0xb0, 64, down ? 127 : 0); sq.sustain = (uint8_t)(down ? track + 1U : 0); }
    }
    sq_view_clamp();
    sq_clock_follow();
}
