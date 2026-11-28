/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SeqAdv: the step sequencer (M2: 16 tracks, pads, buttons, screens).
 * Since M1.5 this is the whole firmware UI: the unit boots into it
 * (groove_screen_init -> sq_boot) and there is no stock screen to leave to.
 * The instrument library receives no panel events and the stock MIDI router
 * sends nothing (app/midi_router.c), so this file alone owns MIDI out on DIN
 * and USB, through fm1_midi_send_port from the control task. The firmware
 * update path is in the library, untouched.
 *
 * Timing (proven in M0, unchanged): the scan interrupt checks the 24 MHz
 * tick deadline (seqadv_clock.h) and wakes the control task; sq_service()
 * runs first in groove_screen_control and again before every screen band.
 *
 * Screens use the two-pass band renderer of screen.c (paint_fill, text,
 * paint_changed, paint_flush): only bands whose widgets changed are drawn,
 * one 240 x 16 band per free LCD DMA, with fm1_screen_submit.
 * Design and control tables: docs/seqadv/M2-design.md.
 *
 * Included at the end of screen.c to reuse its font and band buffer.
 * Control task only. No allocation, no Flash writes, no blocking draws. */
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
#endif

#include "seqadv_clock.h"
#include "seqadv_seq.h"
struct seqadv_clock seqadv_clock;
volatile uint8_t seqadv_phase;

/* Physical control IDs from smk37_control_event, verified on the Elite
 * (DIAG page, 2026-11-28). Buttons by printed name: */
enum { SQ_BTN_KNOB_BANK = 0, SQ_BTN_FADER_BANK = 1, SQ_BTN_LEFT = 2, SQ_BTN_RIGHT = 3,
       SQ_BTN_OCT_DOWN = 4, SQ_BTN_OCT_UP = 5, SQ_BTN_ARP = 6, SQ_BTN_NOTE_REPEAT = 7,
       SQ_BTN_SCALE = 8, SQ_BTN_CHORD = 9, SQ_BTN_GLOBE = 10, SQ_BTN_BT = 11, SQ_BTN_PATCH = 12,
       SQ_BTN_PARA = 13, SQ_BTN_FX = 14, SQ_BTN_SEQ = 15, SQ_BTN_PLAY = 16, SQ_BTN_REC = 17 };
/* fm1_led_set indices of those buttons (app/board/panel.c maps them to the
 * scanner's LED slots, which are numbered like the raw button IDs). KNOB
 * BANK and FADER BANK have no fm1_led_set index: panel.c drives them from
 * smk37_shift_led / smk37_fader_bank. */
enum { SQ_LED_PARA = 6, SQ_LED_GLOBE = 7, SQ_LED_PATCH = 8, SQ_LED_SEQ = 11, SQ_LED_PLAY = 12, SQ_LED_REC = 13 };
/* SHIFT (KNOB BANK held) + key: the printed key functions. Keys 0..36 from
 * the lowest C. PARA held + keys 0..15 = CHN 1..16 (second printed line). */
enum { SQ_KEY_GATE_UP = 9, SQ_KEY_GATE_DOWN = 10, SQ_KEY_TAP = 11, SQ_KEY_SWING_UP = 12,
       SQ_KEY_SWING_DOWN = 13, SQ_KEY_TEMPO_UP = 14, SQ_KEY_TEMPO_DOWN = 15,
       SQ_KEY_RATE = 24 /* 24..31: 1/4 1/4T 1/8 1/8T 1/16 1/16T 1/32 1/32T */, SQ_KEY_RESET = 36 };
enum { SQ_KEYS = 37, SQ_PADS = 16, SQ_PAGES = SEQ_STEPS / 16, SQ_NONE = 255,
       SQ_KEY_BASE = 48 /* key 0 = C3 at octave 0 */, SQ_SHIFT_TAP_MS = 250 };
enum { SQ_PADS_TRACK, SQ_PADS_STEP, SQ_PADS_PLAY };              /* what the pads do */
enum { SQ_SCREEN_TRACK, SQ_SCREEN_STEPS, SQ_SCREEN_MENU, SQ_SCREEN_DIAG };
enum { SQ_LAYOUT_ROWS, SQ_LAYOUT_SIXTEEN };                      /* TRACK pad layout */
enum { SQ_MENU_QUANTISE, SQ_MENU_SWING, SQ_MENU_LAYOUT, SQ_MENU_CLOCK_DIN, SQ_MENU_CLOCK_USB,
       SQ_MENU_PORTS, SQ_MENU_TYPE, SQ_MENU_ITEMS };

/* Knob and fader CC map, per track, in RAM (M2): 4 knob banks x 8 knobs,
 * then 4 faders. Values are what was last sent (encoders are relative). */
enum { SQ_KNOB_BANKS = 4, SQ_KNOBS = 8, SQ_FADERS = 4, SQ_CONTROLS = SQ_KNOB_BANKS * SQ_KNOBS + SQ_FADERS,
       SQ_LABEL = 8 };
struct sq_control { char label[SQ_LABEL]; uint8_t cc, value; };
static struct sq_control sq_map[SEQ_TRACKS][SQ_CONTROLS];
static uint8_t sq_map_template[SEQ_TRACKS];
/* Built-in templates. CC numbers of the S-1 and the P-6 granular part come
 * from Roland's published charts (S-1 manual v1.02 "MIDI implementation";
 * P-6 manual "Control change message"); see M2-design.md. The T-8 (v1.02
 * chart: no control change), the P-6 sample pads and the FM-1 get the
 * generic map; an empty label shows as "CC nn". */
struct sq_template { char bank[SQ_KNOB_BANKS][12]; struct { char label[SQ_LABEL + 1]; uint8_t cc; } control[SQ_CONTROLS]; };
enum { SQ_TEMPLATE_GENERIC, SQ_TEMPLATE_S1, SQ_TEMPLATE_P6_GRAN, SQ_TEMPLATES };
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
      {"LEVEL", 7}, {"PAN", 10}, {"REV LVL", 91}, {"DLY LVL", 92}}}};

/* One colour per track (0xRRGGBB): screen and pads. */
static const uint32_t sq_colours[16] = {
    0xff5a5a, 0xffb02e, 0xffe14d, 0x7cf08a, 0x4fd6c8, 0x5fa8ff, 0xb58cff, 0xff7fd0,
    0xff8d6a, 0xd8c65a, 0x9be37a, 0x5ee0e0, 0x6f8cff, 0xc79bff, 0xff9fb8, 0xcfcfcf};
static const uint8_t sq_rates[8] = {96, 64, 48, 32, 24, 16, 12, 8};   /* key order RATE 1/4 .. 1/32T */
static const uint8_t sq_gates[9] = {3, 6, 12, 18, 24, 36, 48, 72, 96};

static struct {
    uint8_t active, shift, shift_used, para_held;
    uint8_t track, bank, knob_bank, pads, screen, menu_return, layout, menu_item, rec;
    int8_t octave;
    uint8_t page, selected, sticky, gate;
    uint8_t pad_held, pad_keyed;            /* pad held for note entry; keys added */
    uint8_t last[SEQ_NOTES], last_count;    /* last notes played on the keys */
    uint8_t live_note[SQ_KEYS], live_channel[SQ_KEYS], live_ports[SQ_KEYS], live_down;
    uint8_t pad_note[SQ_PADS], pad_channel[SQ_PADS], pad_ports[SQ_PADS];
    uint8_t faders_known, repeat_key, tap_count;
    uint32_t shift_since, repeat_at, taps[4], leds;
    /* Lateness = send time - due time, in 24 MHz ticks. */
    uint32_t late_min, late_max, late_sum, late_count, late_peak, late_over, overruns, errors;
    uint32_t shown_late_min, shown_late_max, shown_late_avg, window_start;
    uint32_t over_phase[3], phase_max[3];   /* late ticks by activity; longest read / draw */
    uint8_t kind, id; int16_t value; uint32_t events;
    uint8_t diag_page;                      /* DIAG: 0 timing, 1 pad LEDs (K1) */
} sq;

int seqadv_active(void) { return sq.active; }
unsigned seqadv_fader_bank(void) { return sq.bank; }
unsigned seqadv_shift(void) { return sq.shift; }

/* Engine output: one message to DIN and/or USB. A full queue is counted,
 * never retried late. USB may be unplugged, so only its full queue counts. */
static void sq_emit(unsigned ports, const uint8_t *bytes, unsigned n)
{
    for (unsigned port = 0; port < 2; ++port)
        if (ports & (1U << port)) {
            int r = fm1_midi_send_port(port, bytes, n);
            if (r == -2 || (r && port == FM1_MIDI_DIN)) ++sq.errors;
        }
}
static void sq_send3(unsigned ports, unsigned status, unsigned a, unsigned b)
{
    uint8_t m[3] = {(uint8_t)status, (uint8_t)(a & 127U), (uint8_t)(b & 127U)};
    sq_emit(ports, m, 3);
}
static void sq_tempo(unsigned bpm)
{
    if (bpm < 30) bpm = 30;
    if (bpm > 300) bpm = 300;
    /* 96 PPQN: 24 MHz * 60 / (bpm * 96) = 15,000,000 / bpm counter ticks. */
    uint32_t state = sq_lock();
    seqadv_clock.bpm = bpm; seqadv_clock.period = 15000000U / bpm; seqadv_clock.rem = 15000000U % bpm;
    seqadv_clock.acc = 0;
    sq_unlock(state);
}
static void sq_run(unsigned run)
{
    if (!seqadv_clock.bpm) sq_tempo(120);
    if (run && !seqadv_clock.running) {
        sq.late_min = ~0U; sq.late_max = sq.late_sum = sq.late_count = 0;
        sq.late_peak = sq.late_over = sq.overruns = sq.errors = 0;
        memset(sq.over_phase, 0, sizeof sq.over_phase); memset(sq.phase_max, 0, sizeof sq.phase_max);
        seq_start(sq_emit);                 /* 0xFA; the first tick carries 0xF8 and step 0 */
        uint32_t state = sq_lock();
        seqadv_clock.produced = 0; seqadv_clock.consumed = 0; seqadv_clock.acc = 0; seqadv_clock.retries = 0;
        seqadv_clock.next = sq_ticks() + seqadv_clock.period;
        seqadv_clock.running = 1;
        sq_unlock(state);
    } else if (!run && seqadv_clock.running) {
        seqadv_clock.running = 0;
        seq_stop(sq_emit);                  /* releases every sounding note, 0xFC */
    }
}
/* Enter an activity phase; returns the time, and records how long the
 * previous phase (1 panel read, 2 draw) lasted. */
static uint32_t sq_phase(unsigned phase, uint32_t started)
{
    uint32_t now = sq_ticks(), previous = seqadv_phase;
    if (previous && seqadv_clock.running && now - started > sq.phase_max[previous]) sq.phase_max[previous] = now - started;
    seqadv_phase = (uint8_t)phase;
    return now;
}
/* Control task, first thing on every wake and before every screen band:
 * send what is due. */
static void sq_service(void)
{
#ifdef FM1_OPEN_WEB
    /* No scan interrupt in the simulator: poll the clock from here. */
    while (seqadv_clock_poll(sq_ticks())) {}
#endif
    while (seqadv_clock.running && seqadv_clock.consumed != seqadv_clock.produced) {
        uint32_t behind = seqadv_clock.produced - seqadv_clock.consumed;
        if (behind > 8U) { sq.overruns += behind - 8U; seqadv_clock.consumed += behind - 8U; }
        uint32_t tick = seqadv_clock.consumed++;
        uint32_t late = sq_ticks() - seqadv_clock.due[tick & 7U];
        seq_tick(sq_emit);
        if (late < sq.late_min) sq.late_min = late;
        if (late > sq.late_max) sq.late_max = late;
        if (late > sq.late_peak) sq.late_peak = late;
        if (late > 24000U) { ++sq.late_over; ++sq.over_phase[seqadv_clock.phase[tick & 7U] % 3U]; }
        sq.late_sum += late; ++sq.late_count;
    }
}

/* Real-time recording (next milestone) hooks in here: every live note from
 * the keys or the PATCH pads, on the selected track, while REC is armed.
 * Nothing is recorded yet. */
static void sq_record(unsigned track, unsigned note, unsigned velocity)
{
    (void)track; (void)note; (void)velocity;
}

/* Live notes from the keys, on the track's channel and ports at press time:
 * a held note ends on the track it started on. */
static void sq_live(unsigned key, unsigned velocity)
{
    if (sq.live_note[key] != SQ_NONE) {
        sq_send3(sq.live_ports[key], 0x80U | sq.live_channel[key], sq.live_note[key], 0);
        sq.live_note[key] = SQ_NONE; --sq.live_down;
    }
    if (!velocity) return;
    if (velocity > 127U) velocity = 127;    /* a data byte must stay below 0x80 */
    int note = SQ_KEY_BASE + 12 * sq.octave + (int)key;
    if (note < 0 || note > 127) return;
    const struct seq_track *t = seq_track(sq.track);
    sq_send3(t->ports, 0x90U | t->channel, (unsigned)note, velocity);
    sq.live_note[key] = (uint8_t)note; sq.live_channel[key] = t->channel; sq.live_ports[key] = t->ports;
    ++sq.live_down;
    if (sq.rec && seq_running()) sq_record(sq.track, (unsigned)note, velocity);
}
/* PATCH pads: bottom row first (pad 9 = base note), like the usual drum pad
 * layout; drum tracks start at their pad base (36, P-6 pads 48). */
static unsigned sq_pad_play_note(unsigned pad)
{
    const struct seq_track *t = seq_track(sq.track);
    int base = (t->flags & SEQ_FLAG_DRUM) ? t->pad_base : SQ_KEY_BASE + 12 * sq.octave;
    int note = base + (int)(pad >= 8 ? pad - 8 : pad + 8);
    return note < 0 ? 0 : note > 127 ? 127 : (unsigned)note;
}
static void sq_pad_live(unsigned pad, unsigned velocity)
{
    if (sq.pad_note[pad] != SQ_NONE) {
        sq_send3(sq.pad_ports[pad], 0x80U | sq.pad_channel[pad], sq.pad_note[pad], 0);
        sq.pad_note[pad] = SQ_NONE;
    }
    if (!velocity) return;
    if (velocity > 127U) velocity = 127;
    const struct seq_track *t = seq_track(sq.track);
    unsigned note = sq_pad_play_note(pad);
    sq_send3(t->ports, 0x90U | t->channel, note, velocity);
    sq.pad_note[pad] = (uint8_t)note; sq.pad_channel[pad] = t->channel; sq.pad_ports[pad] = t->ports;
    if (sq.rec && seq_running()) sq_record(sq.track, note, velocity);
}
static void sq_live_all_off(void)
{
    for (unsigned key = 0; key < SQ_KEYS; ++key) sq_live(key, 0);
    for (unsigned pad = 0; pad < SQ_PADS; ++pad) sq_pad_live(pad, 0);
}

static void sq_map_init(void)
{
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        unsigned id = t < 2 ? SQ_TEMPLATE_S1 : t == 5 ? SQ_TEMPLATE_P6_GRAN : SQ_TEMPLATE_GENERIC;
        sq_map_template[t] = (uint8_t)id;
        for (unsigned c = 0; c < SQ_CONTROLS; ++c) {
            struct sq_control *m = &sq_map[t][c];
            const char *label = sq_templates[id].control[c].label;
            m->cc = sq_templates[id].control[c].cc;
            m->value = c < SQ_KNOB_BANKS * SQ_KNOBS ? 64 : 0;
            memset(m->label, 0, sizeof m->label);
            if (*label) for (unsigned i = 0; i < SQ_LABEL && label[i]; ++i) m->label[i] = label[i];
            else { m->label[0] = 'C'; m->label[1] = 'C'; m->label[2] = ' ';
                   unsigned i = 3, v = m->cc;
                   if (v >= 100) m->label[i++] = (char)('0' + v / 100);
                   if (v >= 10) m->label[i++] = (char)('0' + v / 10 % 10);
                   m->label[i] = (char)('0' + v % 10); }
        }
    }
}
/* A knob turned or a fader moved on the selected track: send its CC. */
static void sq_control_value(unsigned index, int value, int send)
{
    struct sq_control *m = &sq_map[sq.track][index];
    if (value < 0) value = 0;
    if (value > 127) value = 127;
    if (value == m->value) return;
    m->value = (uint8_t)value;
    const struct seq_track *t = seq_track(sq.track);
    if (send) sq_send3(t->ports, 0xb0U | t->channel, m->cc, m->value);
}

/* Once at start-up, from groove_screen_init. */
static void sq_boot(void)
{
    seq_init();
    sq_map_init();
    sq.gate = SEQ_DEFAULT_GATE; sq.last[0] = 60; sq.last_count = 1;   /* C4 */
    memset(sq.live_note, SQ_NONE, sizeof sq.live_note); sq.live_down = 0;
    memset(sq.pad_note, SQ_NONE, sizeof sq.pad_note);
    sq.pad_held = SQ_NONE; sq.repeat_key = SQ_NONE;
    sq.pads = SQ_PADS_TRACK; sq.screen = SQ_SCREEN_TRACK; sq.menu_return = SQ_SCREEN_TRACK;
    sq.leds = ~0U; sq.window_start = fm1_millis();
    sq_tempo(120);
    sq.active = 1;
}
/* The scanner lost events (queue overflow): key-up, pad-up or SHIFT
 * release may be among them. End live notes and held states. */
void seqadv_panic(void)
{
    sq_live_all_off();
    sq.shift = 0; sq.para_held = 0; sq.pad_held = SQ_NONE; sq.repeat_key = SQ_NONE;
}
static int sq_clamp(int value, int low, int high) { return value < low ? low : value > high ? high : value; }

static void sq_select(unsigned track)
{
    if (track >= SEQ_TRACKS) return;
    sq.track = (uint8_t)track; sq.bank = (uint8_t)(track / 8U);
    sq.sticky = 0; sq.pad_held = SQ_NONE;
}
static void sq_mute_toggle(unsigned track)
{
    /* A press while a change is queued cancels it. */
    seq_mute(sq_emit, track, seq_mute_pending(track) ? seq_muted(track) : !seq_muted(track));
}
static void sq_page(int page)
{
    page = sq_clamp(page, 0, SQ_PAGES - 1);
    sq.page = (uint8_t)page; sq.selected = (uint8_t)(page * 16); sq.sticky = 0; sq.pad_held = SQ_NONE;
}
static void sq_menu_change(int delta)
{
    unsigned t = sq.track;
    switch (sq.menu_item) {
    case SQ_MENU_QUANTISE: seq_set_mute_quantise((unsigned)sq_clamp((int)seq_mute_quantise() + delta, 0, SEQ_MUTE_MODES - 1)); break;
    case SQ_MENU_SWING: seq_set_swing((unsigned)sq_clamp((int)seq_swing() + delta, 0, SEQ_SWINGS - 1)); break;
    case SQ_MENU_LAYOUT: sq.layout = (uint8_t)sq_clamp((int)sq.layout + delta, 0, 1); break;
    case SQ_MENU_CLOCK_DIN: case SQ_MENU_CLOCK_USB: {
        unsigned bit = sq.menu_item == SQ_MENU_CLOCK_DIN ? SEQ_PORT_DIN : SEQ_PORT_USB;
        unsigned ports = seq_clock_ports(), next = delta > 0 ? ports | bit : ports & ~bit;
        /* A receiver that loses its clock while playing gets its Stop now. */
        if (next != ports && !(next & bit) && seq_running()) { const uint8_t stop = 0xfc; sq_emit(bit, &stop, 1); }
        seq_set_clock_ports(next);
        break; }
    case SQ_MENU_PORTS: {                   /* DIN+USB, DIN, USB, off */
        static const uint8_t order[4] = {SEQ_PORTS_ALL, SEQ_PORT_DIN, SEQ_PORT_USB, 0};
        int at = 0;
        while (at < 3 && order[at] != seq_track(t)->ports) ++at;
        seq_set_ports(t, order[sq_clamp(at + delta, 0, 3)]);
        break; }
    case SQ_MENU_TYPE: seq_set_drum(t, delta > 0); break;
    default: break;
    }
}
static void sq_gate_step(int delta)
{
    int at = 0;
    while (at < 8 && sq_gates[at] < sq.gate) ++at;
    sq.gate = sq_gates[sq_clamp(at + delta, 0, 8)];
}
static void sq_tap(uint32_t now)
{
    if (sq.tap_count && now - sq.taps[(sq.tap_count - 1U) & 3U] > 2000U) sq.tap_count = 0;
    if (sq.tap_count >= 4) { memmove(sq.taps, sq.taps + 1, 3 * sizeof sq.taps[0]); sq.tap_count = 3; }
    sq.taps[sq.tap_count++] = now;
    if (sq.tap_count < 2) return;
    uint32_t interval = (now - sq.taps[0]) / (sq.tap_count - 1U);
    if (interval) sq_tempo((60000U + interval / 2U) / interval);
}
static void sq_reset(void)
{
    sq_run(0);                              /* releases sequenced notes, 0xFC, all tracks to step 0 */
    seq_stop(sq_emit);                      /* stopped already: rewinds, sends nothing */
    sq_live_all_off();
    /* All Notes Off on every track's channel, both ports. */
    uint16_t channels = 0;
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) channels |= (uint16_t)(1U << seq_track(t)->channel);
    for (unsigned c = 0; c < 16; ++c) if (channels & (1U << c)) sq_send3(SEQ_PORTS_ALL, 0xb0U | c, 123, 0);
    sq_page(0);
}
/* SHIFT + key: the printed key function. */
static void sq_key_function(unsigned key)
{
    uint32_t now = fm1_millis();
    if (key == SQ_KEY_TAP) sq_tap(now);
    else if (key == SQ_KEY_TEMPO_UP || key == SQ_KEY_TEMPO_DOWN) {
        sq_tempo(seqadv_clock.bpm + (key == SQ_KEY_TEMPO_UP ? 1U : -1U));
        sq.repeat_key = (uint8_t)key; sq.repeat_at = now + 400U;
    } else if (key == SQ_KEY_SWING_UP || key == SQ_KEY_SWING_DOWN)
        seq_set_swing((unsigned)sq_clamp((int)seq_swing() + (key == SQ_KEY_SWING_UP ? 1 : -1), 0, SEQ_SWINGS - 1));
    else if (key == SQ_KEY_GATE_UP || key == SQ_KEY_GATE_DOWN) sq_gate_step(key == SQ_KEY_GATE_UP ? 1 : -1);
    else if (key >= SQ_KEY_RATE && key < SQ_KEY_RATE + 8U) (void)seq_set_rate(sq.track, sq_rates[key - SQ_KEY_RATE]);
    else if (key == SQ_KEY_RESET) sq_reset();
    /* UP .. LATCH (arp), PRE1-8 and the scale roots: no function yet. */
}

static void sq_key(unsigned id, int value)
{
    if (!value) {
        if (sq.repeat_key == id) sq.repeat_key = SQ_NONE;
        sq_live(id, 0);
        return;
    }
    if (sq.shift) { sq_key_function(id); return; }
    if (sq.para_held) {                     /* PARA + CHN 1..16 */
        if (id < 16) seq_set_channel(sq.track, id);
        return;
    }
    int note = SQ_KEY_BASE + 12 * sq.octave + (int)id;
    if (note >= 0 && note <= 127) {
        /* A new chord starts when no other key is held. */
        unsigned first = !sq.live_down, known = 0;
        if (first) sq.last_count = 0;
        for (unsigned i = 0; i < sq.last_count; ++i) known |= sq.last[i] == note;
        if (!known && sq.last_count < SEQ_NOTES) sq.last[sq.last_count++] = (uint8_t)note;
        if (sq.pads == SQ_PADS_STEP && (sq.pad_held != SQ_NONE || sq.sticky)) {
            /* Held pad: the first key replaces, further keys add while the
             * pad is held. Selected step (SHIFT + pad): each new chord
             * replaces, keys held together add. */
            unsigned step = sq.pad_held != SQ_NONE ? sq.page * 16U + sq.pad_held : sq.selected;
            unsigned replace = sq.pad_held != SQ_NONE ? !sq.pad_keyed : first;
            if (replace) {
                uint8_t n = (uint8_t)note;
                (void)seq_step_set(sq.track, step, &n, 1, (unsigned)value, seq_step(sq.track, step)->gate);
                sq.pad_keyed = 1;
            } else (void)seq_step_add_note(sq.track, step, (unsigned)note);
            sq.selected = (uint8_t)step;
        }
    }
    sq_live(id, (unsigned)value);
}

static void sq_pad(unsigned id, int value)
{
    if (!value) {
        if (sq.pad_held == id) sq.pad_held = SQ_NONE;
        sq_pad_live(id, 0);
        return;
    }
    unsigned row = id / 8U, column = id % 8U;
    if (sq.pads == SQ_PADS_STEP) {
        unsigned step = sq.page * 16U + id;
        if (step >= seq_track(sq.track)->length) return;
        if (sq.shift) { sq.selected = (uint8_t)step; sq.sticky = 1; sq.pad_held = SQ_NONE; return; }
        if (seq_step(sq.track, step)->count) seq_step_clear(sq.track, step);
        else (void)seq_step_set(sq.track, step, sq.last, sq.last_count, SEQ_DEFAULT_VELOCITY, sq.gate);
        sq.selected = (uint8_t)step; sq.sticky = 0; sq.pad_held = (uint8_t)id; sq.pad_keyed = 0;
    } else if (sq.pads == SQ_PADS_PLAY && !sq.shift) {
        sq_pad_live(id, (unsigned)value);
    } else if (sq.layout == SQ_LAYOUT_SIXTEEN && sq.pads == SQ_PADS_TRACK) {
        if (sq.shift) sq_mute_toggle(id); else sq_select(id);
    } else {                                /* rows: top selects, bottom mutes */
        unsigned track = sq.bank * 8U + column;
        if (row == 0) sq_select(track); else sq_mute_toggle(track);
    }
}

static void sq_button(unsigned id, int value)
{
    if (id == SQ_BTN_PARA) sq.para_held = value != 0;
    if (!value) return;
    switch (id) {
    case SQ_BTN_PLAY: sq_run(!seqadv_clock.running); break;
    case SQ_BTN_REC: sq.rec = !sq.rec; break;
    case SQ_BTN_SEQ:
        if (sq.pads == SQ_PADS_STEP && sq.screen == SQ_SCREEN_STEPS) { sq.pads = SQ_PADS_TRACK; sq.screen = SQ_SCREEN_TRACK; }
        else { sq.pads = SQ_PADS_STEP; sq.screen = SQ_SCREEN_STEPS; }
        sq.sticky = 0; sq.pad_held = SQ_NONE;
        break;
    /* One mode at a time (hardware test 2026-11-28): PARA is the home mode,
     * TRACK screen with the track pads; it also leaves SEQ and PATCH. */
    case SQ_BTN_PARA:
        sq.pads = SQ_PADS_TRACK; sq.screen = SQ_SCREEN_TRACK;
        sq.sticky = 0; sq.pad_held = SQ_NONE;
        break;
    case SQ_BTN_PATCH:
        sq.pads = sq.pads == SQ_PADS_PLAY ? SQ_PADS_TRACK : SQ_PADS_PLAY;
        sq.screen = SQ_SCREEN_TRACK;
        sq.sticky = 0; sq.pad_held = SQ_NONE;
        break;
    case SQ_BTN_GLOBE: {
        unsigned target = sq.shift ? SQ_SCREEN_DIAG : SQ_SCREEN_MENU;
        if (sq.screen == target) sq.screen = sq.menu_return;
        else {
            if (sq.screen != SQ_SCREEN_MENU && sq.screen != SQ_SCREEN_DIAG) sq.menu_return = sq.screen;
            sq.screen = (uint8_t)target;
        }
        break; }
    case SQ_BTN_FADER_BANK: sq_select((sq.bank ^ 1U) * 8U + sq.track % 8U); break;
    case SQ_BTN_LEFT: case SQ_BTN_RIGHT: {
        int delta = id == SQ_BTN_RIGHT ? 1 : -1;
        if (sq.shift) sq_select((sq.track + SEQ_TRACKS + (unsigned)delta) % SEQ_TRACKS);
        else if (sq.screen == SQ_SCREEN_MENU) sq.menu_item = (uint8_t)sq_clamp((int)sq.menu_item + delta, 0, SQ_MENU_ITEMS - 1);
        else sq_page((int)sq.page + delta);
        break; }
    case SQ_BTN_OCT_DOWN: case SQ_BTN_OCT_UP:
        sq.octave = (int8_t)sq_clamp(sq.octave + (id == SQ_BTN_OCT_UP ? 1 : -1), -3, 3);
        break;
    default: break;                         /* ARP, NOTE REPEAT, SCALE, CHORD, FX, BT: reserved */
    }
}

/* Pad LED frame mode (app/board/panel.c, DIAG LED view). */
static unsigned sq_led_mode_now;
static void sq_led_mode(int delta)
{
    sq_led_mode_now = (sq_led_mode_now + SMK37_RGB_MODES + (delta > 0 ? 1U : SMK37_RGB_MODES - 1U)) % SMK37_RGB_MODES;
#ifndef FM1_OPEN_WEB
    smk37_rgb_mode(sq_led_mode_now);
#endif
}
static void sq_encoder(unsigned id, int delta)
{
    if (sq.shift && id == 0) {              /* SHIFT + K1: swing */
        seq_set_swing((unsigned)sq_clamp((int)seq_swing() + delta, 0, SEQ_SWINGS - 1));
        return;
    }
    unsigned t = sq.track;
    if (sq.screen == SQ_SCREEN_DIAG) {      /* K1: timing / LED view. K2: LED mode */
        if (id == 0) sq.diag_page = (uint8_t)(delta > 0);
        else if (id == 1 && sq.diag_page) sq_led_mode(delta);
        return;
    }
    if (sq.screen == SQ_SCREEN_MENU) {
        if (id == 0) sq.menu_item = (uint8_t)sq_clamp((int)sq.menu_item + delta, 0, SQ_MENU_ITEMS - 1);
        else if (id == 1) sq_menu_change(delta);
    } else if (sq.screen == SQ_SCREEN_STEPS) {
        const struct seq_step *s = seq_step(t, sq.selected);
        if (id == 0) sq_tempo((unsigned)sq_clamp((int)seqadv_clock.bpm + delta, 30, 300));
        else if (id == 1) seq_set_length(t, (unsigned)sq_clamp((int)seq_track(t)->length + delta, 1, SEQ_STEPS));
        else if (id == 2) seq_step_gate(t, sq.selected, (unsigned)sq_clamp((int)s->gate + delta, 1, SEQ_GATE_MAX));
        else if (id == 3) seq_step_velocity(t, sq.selected, (unsigned)sq_clamp((int)s->velocity + delta, 1, 127));
    } else if (sq.screen == SQ_SCREEN_TRACK && id < SQ_KNOBS) {
        unsigned index = sq.knob_bank * SQ_KNOBS + id;
        sq_control_value(index, sq_map[t][index].value + delta, 1);
    }
}

/* Every panel event, from smk37_control_event (app/smk37_controls.c). */
void seqadv_event(unsigned kind, unsigned id, int value)
{
    if (!sq.active) return;
    sq.kind = (uint8_t)kind; sq.id = (uint8_t)id; sq.value = (int16_t)value; ++sq.events;
    if (kind == SMK37_BUTTON && id == SQ_BTN_KNOB_BANK) {
        /* Tap: next knob bank. Held longer, or used with another control: SHIFT. */
        uint32_t now = fm1_millis();
        if (value) { sq.shift = 1; sq.shift_used = 0; sq.shift_since = now; }
        else {
            if (sq.shift && !sq.shift_used && now - sq.shift_since < SQ_SHIFT_TAP_MS)
                sq.knob_bank = (uint8_t)((sq.knob_bank + 1U) % SQ_KNOB_BANKS);
            sq.shift = 0;
        }
        return;
    }
    if (sq.shift && value) sq.shift_used = 1;
    if (kind == SMK37_KEY && id < SQ_KEYS) sq_key(id, value);
    else if (kind == SMK37_PAD && id < SQ_PADS) sq_pad(id, value);
    else if (kind == SMK37_BUTTON) sq_button(id, value);
    else if (kind == SMK37_ENCODER && value) sq_encoder(id, value);
    else if (kind == SMK37_FADER && id < SQ_FADERS) {
        /* The scanner reports every fader once at start-up: take that as
         * the position, send nothing. Afterwards: absolute CC (no pickup). */
        unsigned known = sq.faders_known & (1U << id);
        sq.faders_known |= (uint8_t)(1U << id);
        sq_control_value(SQ_KNOB_BANKS * SQ_KNOBS + id, value, known != 0);
    }                                       /* pitch/mod wheels, pedal, pressure: ignored */
}

/* ---- Pads and button LEDs ---- */
static uint32_t sq_level(uint32_t rgb, unsigned level)     /* level 0..256 */
{
    return (((rgb >> 16 & 255U) * level >> 8) << 16) | (((rgb >> 8 & 255U) * level >> 8) << 8) | ((rgb & 255U) * level >> 8);
}
static unsigned sq_blink(void) { return fm1_millis() / 250U & 1U; }
static uint32_t sq_track_pad(unsigned track, int selector)
{
    uint32_t c = sq_colours[seq_track(track)->colour & 15U];
    if (selector) return sq_level(c, track == sq.track ? 96 : 14);
    if (seq_mute_pending(track)) return sq_level(c, sq_blink() ? 48 : 8);
    return sq_level(c, seq_muted(track) ? 8 : 48);
}
/* Pad colours (smk37_pad_color, app/board/panel.c; sent only on change). */
uint32_t seqadv_pad_color(unsigned pad)
{
    if (pad >= SQ_PADS) return 0;
    const struct seq_track *t = seq_track(sq.track);
    uint32_t c = sq_colours[t->colour & 15U];
    unsigned row = pad / 8U, column = pad % 8U;
    if (sq.pads == SQ_PADS_STEP) {
        unsigned step = sq.page * 16U + pad;
        if (step >= t->length) return 0;
        if (seq_running() && step == seq_position(sq.track)) return 0x303030;
        if (sq.sticky && step == sq.selected) return 0x300404;
        return t->step[step].count ? sq_level(c, 48) : 0x040404;
    }
    if (sq.pads == SQ_PADS_PLAY && !sq.shift)
        return sq.pad_note[pad] != SQ_NONE ? 0x303030 : sq_level(c, row ? 40 : 20);
    if (sq.layout == SQ_LAYOUT_SIXTEEN && sq.pads == SQ_PADS_TRACK)
        return sq.shift ? sq_track_pad(pad, 0) : sq_track_pad(pad, 1);
    return sq_track_pad(sq.bank * 8U + column, row == 0);
}
static void sq_leds(void)
{
    uint32_t want = 0;
    if (seqadv_clock.running) want |= 1U << SQ_LED_PLAY;
    if (sq.rec) want |= 1U << SQ_LED_REC;
    if (sq.pads == SQ_PADS_STEP) want |= 1U << SQ_LED_SEQ;
    if (sq.pads == SQ_PADS_PLAY) want |= 1U << SQ_LED_PATCH;
    if (sq.screen == SQ_SCREEN_TRACK && sq.pads == SQ_PADS_TRACK) want |= 1U << SQ_LED_PARA;
    if (sq.screen == SQ_SCREEN_MENU) want |= 1U << SQ_LED_GLOBE;
    uint32_t changed = sq.leds == ~0U ? 0x3fffU : want ^ sq.leds;     /* ~0: not written yet */
    for (unsigned i = 0; i < 14; ++i)
        if (changed & (1U << i)) fm1_led_set(i, (want >> i) & 1U);
    sq.leds = want;
}
/* Simulator pad labels (web/engine/Simulator.c): the browser panel shows
 * no pad colours, so it shows what each pad does. */
void seqadv_pad_label(unsigned pad, char out[8]);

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
    /* GM names of the T-8's sounds; other notes as numbers. */
    static const struct { uint8_t note; char name[3]; } drums[] = {
        {35, "BD"}, {36, "BD"}, {38, "SD"}, {40, "SD"}, {39, "CP"}, {48, "CP"}, {50, "CP"},
        {42, "CH"}, {44, "CH"}, {46, "OH"}, {45, "LT"}, {47, "MT"}, {49, "CY"}, {51, "RD"}};
    for (unsigned i = 0; i < sizeof drums / sizeof drums[0]; ++i)
        if (drums[i].note == note) return sq_put(out, drums[i].name);
    return sq_number(out, note, 1);
}
static char *sq_step_note(char *out, const struct seq_track *t, unsigned note)
{
    return (t->flags & SEQ_FLAG_DRUM) ? sq_drum_name(out, note) : sq_note_name(out, note);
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
static const char *sq_ports_name(unsigned ports)
{
    return ports == SEQ_PORTS_ALL ? "DIN+USB" : ports == SEQ_PORT_DIN ? "DIN" : ports == SEQ_PORT_USB ? "USB" : "OFF";
}

void seqadv_pad_label(unsigned pad, char out[8])
{
    memset(out, 0, 8);
    if (pad >= SQ_PADS) return;
    char text[16] = {0}, *p = text;
    const struct seq_track *t = seq_track(sq.track);
    unsigned row = pad / 8U, column = pad % 8U, track = sq.bank * 8U + column;
    if (sq.pads == SQ_PADS_STEP) {
        unsigned step = sq.page * 16U + pad;
        if (step < t->length) {
            p = sq_number(p, step + 1L, 1);
            p = sq_put(p, seq_running() && step == seq_position(sq.track) ? ">" : t->step[step].count ? "*" : "");
            if (sq.sticky && step == sq.selected) sq_put(p, "!");
        }
    } else if (sq.pads == SQ_PADS_PLAY && !sq.shift) sq_step_note(p, t, sq_pad_play_note(pad));
    else {
        int select = row == 0;
        if (sq.layout == SQ_LAYOUT_SIXTEEN && sq.pads == SQ_PADS_TRACK) { track = pad; select = !sq.shift; }
        p = sq_put(p, select ? "T" : "M"); p = sq_number(p, track + 1L, 1);
        if (select) sq_put(p, track == sq.track ? "*" : "");
        else sq_put(p, seq_mute_pending(track) ? " Q" : seq_muted(track) ? " OFF" : " ON");
    }
    memcpy(out, text, 7);
}

/* ---- Screens ---- */
#define SQ_RGB(c) ((uint16_t)((((c) >> 8) & 0xf800U) | (((c) >> 5) & 0x07e0U) | (((c) >> 3) & 0x001fU)))
enum {
    SQ_HEADER = SQ_RGB(0x15161a), SQ_WHITE = 0xffff, SQ_GREY = SQ_RGB(0x999999), SQ_LABEL_GREY = SQ_RGB(0x888888),
    SQ_LIGHT = SQ_RGB(0xcccccc), SQ_LINE = SQ_RGB(0x333333), SQ_DARK = SQ_RGB(0x222222), SQ_EMPTY = SQ_RGB(0x444444),
    SQ_FAINT = SQ_RGB(0x666666), SQ_FOOT = SQ_RGB(0x111111), SQ_YELLOW = SQ_RGB(0xffd84a), SQ_CYAN = SQ_RGB(0x5fd7ff),
    SQ_GREEN = SQ_RGB(0x59e36b), SQ_RED = SQ_RGB(0xff4040), SQ_AMBER = SQ_RGB(0xffb02e), SQ_STOPPED = SQ_RGB(0xbbbbbb),
    SQ_SELECT = SQ_RGB(0x2a3340)
};
static uint16_t sq_565(uint32_t rgb) { return SQ_RGB(rgb); }
static uint16_t sq_track_565(unsigned track, unsigned level) { return sq_565(sq_level(sq_colours[seq_track(track)->colour & 15U], level)); }
static void sq_box(unsigned x, unsigned y, unsigned w, unsigned h, uint16_t c)
{
    paint_fill(x, y, w, 1, c); paint_fill(x, y + h - 1, w, 1, c);
    paint_fill(x, y, 1, h, c); paint_fill(x + w - 1, y, 1, h, c);
}
static void sq_text(unsigned x, unsigned y, const char *s, unsigned scale, uint16_t c, uint16_t back)
{ text(x, y, s, scale, c, back); }

/* One signature slot per widget; see paint_changed in screen.c. */
enum { W_BACK, W_TRANSPORT, W_BPM, W_POSITION, W_SWING, W_BANK, W_CHIP, W_TRACK = W_CHIP + 8, W_FOOTER,
       W_KNOB_TITLE, W_KNOB, W_FADER_TITLE = W_KNOB + 8, W_FADER,
       W_STEP_TITLE = W_FADER + 4, W_TILE, W_OVERVIEW_TITLE = W_TILE + 16, W_OVERVIEW, W_STEP_INFO = W_OVERVIEW + 8, W_STEP_HINT,
       W_MENU_TITLE, W_MENU, W_MENU_HINT = W_MENU + SQ_MENU_ITEMS, W_DIAG, W_COUNT = W_DIAG + 12 };
static uint32_t sq_slot[W_COUNT];
static int sq_changed(unsigned widget, uint32_t sig) { return paint_changed(&sq_slot[widget], sig); }
static uint32_t sq_sig_text(const char *s) { return signature(5381U, s, (unsigned)strlen(s)); }

static void sq_draw_header(void)
{
    unsigned running = (unsigned)seq_running();
    if (sq_changed(W_TRANSPORT, running | (unsigned)sq.rec << 1)) {
        paint_fill(0, 0, 30, 22, SQ_HEADER);
        if (running)
            for (unsigned r = 0; r < 13; ++r) paint_fill(5, 4 + r, (r < 6 ? r : 12 - r) * 3 / 2 + 1, 1, SQ_GREEN);
        else paint_fill(5, 5, 10, 10, SQ_STOPPED);
        if (sq.rec) {
            static const uint8_t width[9] = {3, 7, 9, 9, 9, 9, 9, 7, 3};
            for (unsigned r = 0; r < 9; ++r) paint_fill(23U - width[r] / 2U, 6 + r, width[r], 1, SQ_RED);
        }
    }
    unsigned bpm = seqadv_clock.bpm;
    if (sq_changed(W_BPM, bpm)) {
        char s[8];
        paint_fill(30, 0, 60, 22, SQ_HEADER);
        sq_number(s, bpm, 1);
        sq_text(32, 4, s, 2, SQ_WHITE, SQ_HEADER);
        sq_text(70, 11, "BPM", 1, SQ_LABEL_GREY, SQ_HEADER);
    }
    uint32_t ticks = seq_ticks();
    unsigned bar = ticks / SEQ_BAR_TICKS % 99U + 1U, beat = ticks % SEQ_BAR_TICKS / SEQ_PPQN + 1U;
    if (sq_changed(W_POSITION, bar << 4 | beat)) {
        char s[8], *p = s;
        paint_fill(90, 0, 56, 22, SQ_HEADER);
        if (bar < 10) *p++ = ' ';
        p = sq_number(p, bar, 1); *p++ = '.'; sq_number(p, beat, 1);
        sq_text(92, 4, s, 2, SQ_CYAN, SQ_HEADER);
    }
    unsigned swing = seq_swing();
    if (sq_changed(W_SWING, swing | (unsigned)sq.octave << 8 | (unsigned)sq.shift << 16)) {
        char s[12], *p;
        paint_fill(146, 0, 76, 22, SQ_HEADER);
        if (swing) { p = sq_put(s, "SW"); p = sq_number(p, seq_swing_percent(swing), 1); sq_put(p, "%");
                     sq_text(148, 3, s, 1, SQ_AMBER, SQ_HEADER); }
        if (sq.octave) { p = sq_put(s, "OCT"); if (sq.octave > 0) *p++ = '+'; sq_number(p, sq.octave, 1);
                         sq_text(148, 12, s, 1, SQ_LIGHT, SQ_HEADER); }
        if (sq.shift) sq_text(190, 12, "SHIFT", 1, SQ_YELLOW, SQ_HEADER);
    }
    if (sq_changed(W_BANK, sq.bank)) {
        paint_fill(222, 0, 18, 22, SQ_HEADER);
        sq_text(224, 4, sq.bank ? "B" : "A", 2, SQ_WHITE, SQ_HEADER);
    }
    for (unsigned i = 0; i < 8; ++i) {
        unsigned t = sq.bank * 8U + i, x = 1 + i * 30U;
        unsigned muted = (unsigned)seq_muted(t), pending = (unsigned)seq_mute_pending(t);
        unsigned outline = pending ? !muted ^ sq_blink() : muted;   /* queued: blink */
        unsigned active = running && !muted && seq_track_sounding(t);
        if (!sq_changed(W_CHIP + i, t | outline << 5 | (t == sq.track) << 6 | active << 7 | (unsigned)seq_track(t)->colour << 8))
            continue;
        uint16_t c = sq_track_565(t, 256);
        char s[4]; sq_number(s, t + 1L, 1);
        unsigned tx = x + (t + 1 > 9 ? 8U : 11U);
        paint_fill(x, 24, 28, 18, BACK);
        if (outline) { sq_box(x, 24, 28, 14, c); sq_text(tx, 28, s, 1, SQ_FAINT, BACK); }
        else { uint16_t fill = sq_track_565(t, 90); paint_fill(x, 24, 28, 14, fill); sq_text(tx, 28, s, 1, SQ_WHITE, fill); }
        if (t == sq.track) paint_fill(x, 39, 28, 3, SQ_WHITE);
        if (active) paint_fill(x + 22, 27, 3, 3, SQ_WHITE);
    }
}
static void sq_draw_track_line(void)
{
    const struct seq_track *t = seq_track(sq.track);
    uint32_t sig = signature(sq.track, t->name, SEQ_NAME);
    sig = signature(sig, &t->length, 7);    /* length .. pad_base */
    if (!sq_changed(W_TRACK, sig)) return;
    uint16_t c = sq_track_565(sq.track, 256);
    char s[48], *p;
    paint_fill(0, 44, 240, 34, BACK);
    paint_fill(0, 44, 4, 30, c);
    p = sq_put(s, "T"); sq_number(p, sq.track + 1L, 1);
    sq_text(8, 46, s, 2, c, BACK);
    sq_text(40, 46, t->name, 2, SQ_WHITE, BACK);
    p = sq_put(s, "CH "); p = sq_number(p, t->channel + 1L, 2);
    p = sq_put(p, "  "); p = sq_put(p, sq_ports_name(t->ports));
    p = sq_put(p, "  "); p = sq_rate_name(p, t->rate);
    p = sq_put(p, "  LEN "); p = sq_number(p, t->length, 1);
    if (t->flags & SEQ_FLAG_DRUM) sq_put(p, "  DRUM");
    sq_text(8, 66, s, 1, SQ_GREY, BACK);
}
static void sq_draw_footer(void)
{
    static const char *const pads[3] = {"TRACK", "STEP", "PLAY"};
    char s[48], *p = sq_put(s, pads[sq.pads]);
    p = sq_put(p, " PADS  ");
    if (sq.screen == SQ_SCREEN_STEPS) sq_put(p, "< > PAGE  SH+PAD SELECT");
    else if (sq.screen == SQ_SCREEN_MENU) sq_put(p, "GLOBE BACK");
    else sq_put(p, sq.pads == SQ_PADS_STEP ? "SEQ STEPS  KB BANK" : "SEQ STEPS  PATCH PLAY");
    if (!sq_changed(W_FOOTER, sq_sig_text(s))) return;
    paint_fill(0, 229, 240, 11, SQ_FOOT);
    sq_text(3, 231, s, 1, SQ_YELLOW, SQ_FOOT);
}
static void sq_label(char out[SQ_LABEL + 1], const struct sq_control *m)
{
    memcpy(out, m->label, SQ_LABEL); out[SQ_LABEL] = 0;
}
static void sq_draw_track_screen(void)
{
    unsigned t = sq.track, template_id = sq_map_template[t];
    uint16_t c = sq_track_565(t, 256);
    if (sq_changed(W_KNOB_TITLE, sq.knob_bank | template_id << 4)) {
        char s[32], *p = sq_put(s, "KNOB BANK "); p = sq_number(p, sq.knob_bank + 1L, 1);
        *p++ = ' '; sq_put(p, sq_templates[template_id].bank[sq.knob_bank]);
        paint_fill(0, 80, 240, 12, BACK);
        sq_text(8, 82, s, 1, SQ_CYAN, BACK);
    }
    for (unsigned i = 0; i < SQ_KNOBS; ++i) {
        const struct sq_control *m = &sq_map[t][sq.knob_bank * SQ_KNOBS + i];
        unsigned x = 4 + (i % 4U) * 59U, y = 94 + (i / 4U) * 40U;
        if (!sq_changed(W_KNOB + i, signature(m->value | m->cc << 8 | (unsigned)sq_colours[t] << 16, m->label, SQ_LABEL))) continue;
        char label[SQ_LABEL + 1], s[8];
        sq_label(label, m);
        paint_fill(x, y, 56, 37, BACK);
        sq_box(x, y, 56, 37, SQ_LINE);
        sq_text(x + 3, y + 3, label, 1, SQ_LIGHT, BACK);
        sq_number(s, m->value, 1);
        sq_text(x + 3, y + 14, s, 2, SQ_WHITE, BACK);
        paint_fill(x + 3, y + 31, 50, 3, SQ_LINE);
        paint_fill(x + 3, y + 31, 50U * m->value / 127U, 3, c);
    }
    if (sq_changed(W_FADER_TITLE, 1)) { paint_fill(0, 175, 240, 10, BACK); sq_text(8, 177, "FADERS", 1, SQ_CYAN, BACK); }
    for (unsigned i = 0; i < SQ_FADERS; ++i) {
        const struct sq_control *m = &sq_map[t][SQ_KNOB_BANKS * SQ_KNOBS + i];
        unsigned y = 187 + i * 10U;
        if (!sq_changed(W_FADER + i, signature(m->value | m->cc << 8 | (unsigned)sq_colours[t] << 16, m->label, SQ_LABEL))) continue;
        char label[SQ_LABEL + 1], s[8];
        sq_label(label, m);
        paint_fill(0, y, 240, 9, BACK);
        sq_text(8, y, label, 1, SQ_LIGHT, BACK);
        paint_fill(70, y + 1, 130, 5, SQ_LINE);
        paint_fill(70, y + 1, 130U * m->value / 127U, 5, c);
        sq_number(s, m->value, 1);
        sq_text(206, y, s, 1, SQ_WHITE, BACK);
    }
}
static void sq_draw_steps_screen(void)
{
    unsigned t = sq.track;
    const struct seq_track *k = seq_track(t);
    unsigned running = (unsigned)seq_running(), here = running ? seq_position(t) : SQ_NONE;
    uint32_t colour = sq_colours[k->colour & 15U];
    if (sq_changed(W_STEP_TITLE, sq.page | (unsigned)sq.selected << 4 | (unsigned)sq.sticky << 12)) {
        char s[24], *p = sq_put(s, "PAGE "); p = sq_number(p, sq.page + 1L, 1); sq_put(p, "/8");
        paint_fill(0, 80, 240, 12, BACK);
        sq_text(8, 82, s, 1, SQ_CYAN, BACK);
        p = sq_put(s, "STEP "); p = sq_number(p, sq.selected + 1L, 1);
        if (sq.sticky) sq_put(p, "  KEYS SET NOTES");
        sq_text(70, 82, s, 1, sq.sticky ? SQ_RED : SQ_WHITE, BACK);
    }
    for (unsigned i = 0; i < 16; ++i) {
        unsigned s = sq.page * 16U + i, x = 4 + (i % 8U) * 29U, y = 94 + (i / 8U) * 34U;
        const struct seq_step *st = &k->step[s];
        unsigned beyond = s >= k->length, selected = s == sq.selected;
        uint32_t sig = signature(s | beyond << 8 | (s == here) << 9 | selected << 10 | (k->flags & SEQ_FLAG_DRUM) << 11 | colour << 12, st, sizeof *st);
        if (!sq_changed(W_TILE + i, sig)) continue;
        char text_buffer[8];
        paint_fill(x - 1, y - 1, 29, 33, BACK);
        if (beyond) { sq_box(x, y, 27, 31, SQ_DARK); continue; }
        uint16_t fill = BACK, number = SQ_FAINT;
        if (st->count) { fill = sq_565(sq_level(colour, 90U + 166U * st->velocity / 127U)); paint_fill(x, y, 27, 31, fill); number = BACK; }
        else sq_box(x, y, 27, 31, SQ_EMPTY);
        if (s == here) sq_box(x - 1, y - 1, 29, 33, SQ_WHITE);
        if (selected) { sq_box(x, y, 27, 31, SQ_RED); sq_box(x + 1, y + 1, 25, 29, SQ_RED); }
        sq_number(text_buffer, s + 1L, 1);
        sq_text(x + 3, y + 3, text_buffer, 1, number, fill);
        if (st->count) { sq_step_note(text_buffer, k, st->note[0]); sq_text(x + 3, y + 21, text_buffer, 1, BACK, fill); }
    }
    if (sq_changed(W_OVERVIEW_TITLE, 1)) { paint_fill(0, 164, 240, 10, BACK); sq_text(8, 166, "OVERVIEW", 1, SQ_CYAN, BACK); }
    uint16_t c = sq_565(colour);
    for (unsigned p = 0; p < SQ_PAGES; ++p) {
        uint32_t used = 0;
        for (unsigned i = 0; i < 16; ++i) used |= (uint32_t)(k->step[p * 16U + i].count != 0) << i;
        unsigned frame_x = 3 + p * 29U, mark = here / 16U == p ? here % 16U : 31U;
        unsigned in_length = k->length > p * 16U ? k->length - p * 16U : 0;
        if (!sq_changed(W_OVERVIEW + p, used | mark << 16 | (p == sq.page) << 21 | (in_length > 16 ? 16 : in_length) << 22 | (uint32_t)c << 27))
            continue;
        paint_fill(frame_x, 175, 29, 15, BACK);
        sq_box(frame_x, 176, 28, 12, p == sq.page ? SQ_WHITE : SQ_DARK);
        for (unsigned i = 0; i < 16 && i < in_length; ++i) {
            unsigned x = frame_x + 1 + i * 7U / 4U;
            if (used & (1U << i)) paint_fill(x, 178, 1, 8, c); else paint_fill(x, 184, 1, 2, SQ_EMPTY);
        }
        if (mark < 16) paint_fill(frame_x + 1 + mark * 7U / 4U, 175, 1, 14, SQ_WHITE);
    }
    const struct seq_step *st = &k->step[sq.selected];
    if (sq_changed(W_STEP_INFO, signature(sq.selected | (k->flags & SEQ_FLAG_DRUM) << 8 | (unsigned)sq.gate << 16, st, sizeof *st))) {
        char s[40], *p = s;
        paint_fill(0, 194, 240, 22, BACK);
        sq_text(8, 196, "NOTES", 1, SQ_LABEL_GREY, BACK);
        if (!st->count) sq_put(s, "-");
        for (unsigned n = 0; n < st->count; ++n) { if (n) *p++ = ' '; p = sq_step_note(p, k, st->note[n]); }
        sq_text(60, 196, s, 1, SQ_WHITE, BACK);
        sq_text(8, 207, "VEL", 1, SQ_LABEL_GREY, BACK);
        sq_number(s, st->velocity, 1); sq_text(32, 207, s, 1, SQ_WHITE, BACK);
        sq_text(60, 207, "GATE", 1, SQ_LABEL_GREY, BACK);
        p = sq_number(s, st->gate, 1); p = sq_put(p, " "); p = sq_number(p, st->gate * 100L / SEQ_STEP_TICKS, 1); sq_put(p, "%");
        sq_text(88, 207, s, 1, SQ_WHITE, BACK);
        sq_text(150, 207, "NEW", 1, SQ_LABEL_GREY, BACK);
        p = sq_number(s, sq.gate * 100L / SEQ_STEP_TICKS, 1); sq_put(p, "%");
        sq_text(174, 207, s, 1, SQ_WHITE, BACK);
    }
    if (sq_changed(W_STEP_HINT, 1)) {
        paint_fill(0, 216, 240, 10, BACK);
        sq_text(8, 218, "K1 BPM K2 LEN K3 GATE K4 VEL", 1, SQ_FAINT, BACK);
    }
}
static void sq_menu_value(char *out, unsigned item)
{
    static const char *const quantise[SEQ_MUTE_MODES] = {"INSTANT", "NEXT STEP", "NEXT BEAT", "NEXT BAR"};
    const struct seq_track *t = seq_track(sq.track);
    char *p;
    switch (item) {
    case SQ_MENU_QUANTISE: sq_put(out, quantise[seq_mute_quantise()]); break;
    case SQ_MENU_SWING: p = sq_number(out, seq_swing_percent(seq_swing()), 1); sq_put(p, "%"); break;
    case SQ_MENU_LAYOUT: sq_put(out, sq.layout ? "16 SEL+SH MUTE" : "8 SEL+8 MUTE"); break;
    case SQ_MENU_CLOCK_DIN: sq_put(out, seq_clock_ports() & SEQ_PORT_DIN ? "ON" : "OFF"); break;
    case SQ_MENU_CLOCK_USB: sq_put(out, seq_clock_ports() & SEQ_PORT_USB ? "ON" : "OFF"); break;
    case SQ_MENU_PORTS: sq_put(out, sq_ports_name(t->ports)); break;
    case SQ_MENU_TYPE: sq_put(out, t->flags & SEQ_FLAG_DRUM ? "DRUM" : "MELODIC"); break;
    default: *out = 0; break;
    }
}
static void sq_draw_menu_screen(void)
{
    static const char *const names[SQ_MENU_ITEMS] = {"MUTE QUANT", "SWING", "PAD LAYOUT", "CLOCK DIN", "CLOCK USB", "PORTS", "TYPE"};
    if (sq_changed(W_MENU_TITLE, 1)) { paint_fill(0, 80, 240, 12, BACK); sq_text(8, 82, "GLOBAL MENU", 1, SQ_CYAN, BACK); }
    for (unsigned i = 0; i < SQ_MENU_ITEMS; ++i) {
        char value[24], name[24], *p = name;
        sq_menu_value(value, i);
        if (i >= SQ_MENU_PORTS) { *p++ = 'T'; p = sq_number(p, sq.track + 1L, 2); *p++ = ' '; }
        sq_put(p, names[i]);
        unsigned y = 98 + i * 15U, selected = i == sq.menu_item;
        if (!sq_changed(W_MENU + i, signature(sq_sig_text(value) + selected, name, (unsigned)strlen(name)))) continue;
        uint16_t back = selected ? SQ_SELECT : BACK;
        paint_fill(0, y - 3, 240, 14, BACK);
        paint_fill(4, y - 3, 232, 13, back);
        sq_text(8, y, selected ? ">" : " ", 1, SQ_YELLOW, back);
        sq_text(20, y, name, 1, SQ_LIGHT, back);
        sq_text(130, y, value, 1, SQ_WHITE, back);
    }
    if (sq_changed(W_MENU_HINT, 1)) {
        paint_fill(0, 206, 240, 20, BACK);
        sq_text(8, 208, "K1 OR < > CHOOSE   K2 CHANGE", 1, SQ_FAINT, BACK);
        sq_text(8, 218, "SHIFT+GLOBE: DIAGNOSTICS", 1, SQ_FAINT, BACK);
    }
}
static void sq_text_diag(char text[12][48])
{
    static const char *const kinds[8] = {"BTN", "KEY", "PRS", "PAD", "ENC", "CMB", "PED", "FDR"};
    char *p;
    sq_put(text[0], "SEQADV DIAG  K1 LED");
    p = sq_put(text[1], seqadv_clock.running ? "RUN  BPM " : "STOP BPM "); sq_number(p, (long)seqadv_clock.bpm, 1);
    p = sq_put(text[2], "TICKS "); sq_number(p, (long)seqadv_clock.consumed, 1);
    p = sq_put(text[3], "LATE MIN US "); sq_number(p, (long)sq.shown_late_min, 1);
    p = sq_put(text[4], "LATE AVG US "); sq_number(p, (long)sq.shown_late_avg, 1);
    p = sq_put(text[5], "LATE MAX US "); sq_number(p, (long)sq.shown_late_max, 1);
    p = sq_put(text[6], "PEAK US "); sq_number(p, (long)(sq.late_peak / 24U), 1);
    p = sq_put(text[7], "OVER 1MS "); sq_number(p, (long)sq.late_over, 1);
    p = sq_put(text[8], "OUT "); p = sq_number(p, (long)sq.over_phase[0], 1);
    p = sq_put(p, " RD "); p = sq_number(p, (long)sq.over_phase[1], 1);
    p = sq_put(p, " DRW "); sq_number(p, (long)sq.over_phase[2], 1);
    p = sq_put(text[9], "MAX RD "); p = sq_number(p, (long)(sq.phase_max[1] / 24U), 1);
    p = sq_put(p, " DR "); sq_number(p, (long)(sq.phase_max[2] / 24U), 1);
    p = sq_put(text[10], "LOST "); p = sq_number(p, (long)sq.overruns, 1);
    p = sq_put(p, " ERR "); p = sq_number(p, (long)sq.errors, 1);
    p = sq_put(p, " RT "); sq_number(p, (long)seqadv_clock.retries, 1);
    /* Last raw panel event, to check control IDs on the device. */
    p = sq_put(text[11], "LAST "); p = sq_put(p, sq.events ? kinds[sq.kind & 7U] : "---");
    *p++ = ' '; p = sq_number(p, sq.id, 1); *p++ = ' '; sq_number(p, sq.value, 1);
}
/* DIAG, LED view (K1 right): pad LED frames, app/board/panel.c. Values to
 * expect: docs/seqadv/M2-design.md, section 15. */
static void sq_text_led_diag(char text[12][48])
{
    static const char *const modes[SMK37_RGB_MODES] = {"FIX", "OLD", "HIGH", "GAP"};
    struct smk37_rgb_stats r;
#ifdef FM1_OPEN_WEB
    memset(&r, 0, sizeof r);                /* no LED chain in the simulator */
    r.mode = sq_led_mode_now;
#else
    smk37_rgb_stats_read(&r);
#endif
    char *p;
    p = sq_put(text[0], "LED DIAG MODE "); sq_put(p, modes[r.mode % SMK37_RGB_MODES]);
    sq_put(text[1], "K1 PAGE  K2 MODE");
    p = sq_put(text[2], "SENT "); sq_number(p, (long)r.sent, 1);
    p = sq_put(text[3], "WAIT LCD "); sq_number(p, (long)r.wait_lcd, 1);
    p = sq_put(text[4], "WAIT GAP "); sq_number(p, (long)r.wait_gap, 1);
    p = sq_put(text[5], "LCD BIT1 "); sq_number(p, (long)r.high, 1);
    p = sq_put(text[6], "US "); p = sq_number(p, (long)r.us, 1); *p++ = ' ';
    p = sq_number(p, r.sent ? (long)r.us_min : 0L, 1); *p++ = '-'; sq_number(p, (long)r.us_max, 1);
    p = sq_put(text[7], "TIMEOUT "); p = sq_number(p, (long)r.timeouts, 1);
    p = sq_put(p, " BUSY "); sq_number(p, (long)r.busy, 1);
    p = sq_put(text[8], "REG CHG "); p = sq_number(p, (long)r.regs, 1);
    p = sq_put(p, " WHAT "); sq_number(p, (long)r.regs_which, 1);
    p = sq_put(text[9], "CON "); p = sq_hex(p, r.con); p = sq_put(p, " BD "); sq_number(p, (long)r.baud, 1);
    p = sq_put(text[10], "IOMAP "); sq_hex(p, r.iomap);
    p = sq_put(text[11], "LCD RECOVER "); sq_number(p, (long)r.lcd_recover, 1);
}
static void sq_draw_diag_screen(void)
{
    char lines[12][48];
    if (sq.diag_page) sq_text_led_diag(lines); else sq_text_diag(lines);
    for (unsigned line = 0; line < 12; ++line) {
        lines[line][20] = 0;                /* 20 columns at scale 2 */
        if (!sq_changed(W_DIAG + line, sq_sig_text(lines[line]))) continue;
        unsigned y = 4 + line * 20U;
        uint16_t c = line == 0 ? SQ_CYAN : line == (sq.diag_page ? 1U : 10U) ? SQ_FAINT : SQ_LIGHT;
        paint_fill(0, y, 240, 14, BACK);
        sq_text(0, y, lines[line], 2, c, BACK);
    }
}
/* The whole frame, in both passes of the band renderer (screen.c). */
static void sq_draw(void)
{
    /* A screen change marks every band; pass 2 then redraws them all. */
    if (sq_changed(W_BACK, sq.screen + 1U)) paint_fill(0, 0, FM1_SCREEN_WIDTH, FM1_SCREEN_HEIGHT, BACK);
    if (sq.screen == SQ_SCREEN_DIAG) { sq_draw_diag_screen(); return; }
    sq_draw_header();
    sq_draw_track_line();
    if (sq.screen == SQ_SCREEN_STEPS) sq_draw_steps_screen();
    else if (sq.screen == SQ_SCREEN_MENU) sq_draw_menu_screen();
    else sq_draw_track_screen();
    sq_draw_footer();
}

/* Called from groove_screen_control after the panel has been read. */
static void sq_frame(void)
{
    uint32_t now = fm1_millis();
    if (now - sq.window_start >= 1000U) {
        sq.window_start = now;
        if (sq.late_count) {
            sq.shown_late_min = sq.late_min / 24U; sq.shown_late_max = sq.late_max / 24U;
            sq.shown_late_avg = sq.late_sum / sq.late_count / 24U;
            sq.late_min = ~0U; sq.late_max = sq.late_sum = sq.late_count = 0;
        }
    }
    /* TEMPO+/- held with SHIFT: repeat. */
    if (sq.repeat_key != SQ_NONE) {
        if (!sq.shift) sq.repeat_key = SQ_NONE;
        else if ((int32_t)(now - sq.repeat_at) >= 0) {
            sq_tempo(seqadv_clock.bpm + (sq.repeat_key == SQ_KEY_TEMPO_UP ? 1U : -1U));
            sq.repeat_at = now + 60U;
        }
    }
    sq_leds();
    sq_draw();                              /* pass 1: mark what changed */
    sq_service();
    (void)paint_flush(sq_draw, 2);          /* pass 2: one band per free LCD DMA */
}
