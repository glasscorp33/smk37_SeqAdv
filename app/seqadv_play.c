/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* Live playing: see seqadv_play.h.
 *
 * Every physical key or pad that is down (or latched by the arp) has one
 * entry. An entry holds its "tones" (the note after scale and chord) and is in
 * one of three modes: DIRECT (tones sound while down), REPEAT (tones are struck
 * on the grid) or ARP (tones only feed the arpeggiator). All output goes
 * through one reference counted voice table, which is what guarantees exactly
 * one off per on.
 *
 * An arp key released before the first step keeps its entry (tap) until that
 * step has sounded, then leaves while the note finishes its gate. */
#include "seqadv_play.h"
#include <string.h>

enum { M_DIRECT, M_ARP, M_REPEAT };
enum { VOICES = 128, ARP_SOUND = 24, ORIGIN_NOW = 1, ORIGIN_LAST = 2 };

struct held {
    uint8_t used, down, id, track, note, velocity, pressure, mode;
    uint8_t tap;                    /* arp: released, waiting for the first step */
    uint8_t on;                     /* its tones are referenced in the voice table */
    uint8_t count, tone[PLAY_CHORD];
    uint16_t since, left;           /* repeat: ticks since the press, ticks until the gate ends */
    uint32_t order;
};
struct voice { uint8_t note, track, count, fresh; };    /* fresh: struck since the last tick */
struct grid { uint32_t origin; uint8_t pending; };      /* grid of the arp or of the repeat while stopped */

static struct {
    play_out_fn out;
    struct held held[PLAY_SOURCES][PLAY_HELD];
    struct voice voice[VOICES];
    struct { uint8_t note, track; } snd[ARP_SOUND];     /* what the arp has sounding */
    uint8_t snd_count, have_last, down_dir;
    uint16_t arp_left;
    uint8_t stepped;                /* the arp has stepped since it last became non empty */
    /* grace window, only while running */
    uint8_t ticked, late, fired_valid, swing;   /* ticked: a tick was seen since the transport started */
    uint32_t last;                  /* last running tick */
    uint32_t late_point, fired;     /* grid points: of the missed step, of the last step that sounded */
    uint32_t order, random;
    uint32_t last_key;              /* arp: key of the last step; in chord mode its octave */
    struct grid arp_grid, rep_grid;
    struct play_arp arp;
    uint16_t repeat, repeat_gate, drums;
    uint8_t scale, root, chord, running;
    uint8_t memory_count, memory[PLAY_CHORD];
} P;

/* ---- Voices ---- */
static struct voice *voice_find(unsigned track, unsigned note)
{
    for (unsigned i = 0; i < VOICES; i++)
        if (P.voice[i].count && P.voice[i].note == note && P.voice[i].track == track) return &P.voice[i];
    return 0;
}

/* strike: a new hit of a gated note, which retriggers it if another owner already has it on. */
static int voice_on(unsigned track, unsigned note, unsigned velocity, int strike)
{
    struct voice *v = voice_find(track, note);
    if (v) {
        v->count++;
        if (strike && !v->fresh) {
            P.out(track, note, 0);
            P.out(track, note, velocity);
            v->fresh = 1;
        }
        return 1;
    }
    for (unsigned i = 0; i < VOICES; i++)
        if (!P.voice[i].count) {
            P.voice[i] = (struct voice){ (uint8_t)note, (uint8_t)track, 1, 1 };
            P.out(track, note, velocity);
            return 1;
        }
    return 0;
}

static void voice_off(unsigned track, unsigned note)
{
    struct voice *v = voice_find(track, note);
    if (v && !--v->count) P.out(track, note, 0);
}

/* ---- Scales and chords ---- */
static const uint16_t scale_mask[PLAY_SCALES] = {      /* bit n: n semitones above the root */
    0xfff, 0xab5, 0x5ad, 0x6ad, 0x5ab, 0xad5, 0x6b5, 0x9ad, 0xaad, 0x295, 0x4a9, 0x4e9, 0x555, 0xb6d, 0x18d, 0x5b3 };
static const char scale_names[PLAY_SCALES][6] = {
    "OFF", "MAJ", "MIN", "DOR", "PHRY", "LYD", "MIXO", "HMIN", "MMIN", "PEN+", "PEN-", "BLUE", "WHOL", "DIM", "HIRA", "SPAN" };
static const char chord_names[PLAY_CHORDS][6] = {
    "OFF", "TRI", "7TH", "MAJ", "MIN", "SUS2", "SUS4", "POWER", "MAJ7", "MIN7", "DOM7", "MIN9", "DIM", "AUG", "OCT", "MEMO" };
/* Semitones above the played note; a 0 after the first entry ends the chord. */
static const uint8_t chord_shape[PLAY_CHORD_MEMORY][PLAY_CHORD] = {
    { 0 }, { 0, 4, 7 }, { 0, 4, 7, 11 }, { 0, 4, 7 }, { 0, 3, 7 }, { 0, 2, 7 }, { 0, 5, 7 }, { 0, 7, 12 },
    { 0, 4, 7, 11 }, { 0, 3, 7, 10 }, { 0, 4, 7, 10 }, { 0, 3, 10, 14 }, { 0, 3, 6 }, { 0, 4, 8 }, { 0, 12 } };

static int in_scale(unsigned note) { return scale_mask[P.scale] >> ((note + 12u - P.root) % 12u) & 1; }

unsigned play_snap(unsigned note)
{
    if (note > 127) note = 127;
    for (unsigned n = note + 1; n-- > 0;)
        if (in_scale(n)) return n;
    while (!in_scale(note)) note++;     /* nothing below: the bottom of the range */
    return note;
}

unsigned play_chord_notes(unsigned note, uint8_t out[PLAY_CHORD])
{
    unsigned n = play_snap(note), count = 0;
    if (P.scale && (P.chord == PLAY_CHORD_TRIAD || P.chord == PLAY_CHORD_SEVENTH)) {
        unsigned size = P.chord == PLAY_CHORD_TRIAD ? 3 : 4;
        for (; count < size && n <= 127; count++) {
            out[count] = (uint8_t)n;
            for (unsigned skip = 0; skip < 2; skip++)
                do n++; while (!in_scale(n));
        }
        return count;
    }
    const uint8_t *shape = P.chord == PLAY_CHORD_MEMORY ? P.memory : chord_shape[P.chord];
    unsigned size = P.chord == PLAY_CHORD_MEMORY ? P.memory_count : PLAY_CHORD;
    for (unsigned i = 0; i < size && (!i || shape[i]); i++)
        if (n + shape[i] <= 127) out[count++] = (uint8_t)(n + shape[i]);
    return count;
}

/* ---- Entries ---- */
static unsigned mode_of(unsigned source, const struct held *h)
{
    int drum = P.drums >> h->track & 1;
    if (P.repeat && (source == PLAY_PADS || drum)) return M_REPEAT;
    return source == PLAY_KEYS && P.arp.on ? M_ARP : M_DIRECT;
}

static unsigned tones_of(unsigned source, const struct held *h, uint8_t tone[PLAY_CHORD])
{
    if (source == PLAY_KEYS && !(P.drums >> h->track & 1)) return play_chord_notes(h->note, tone);
    tone[0] = h->note;
    return 1;
}

static void sound(struct held *h, unsigned velocity, int strike)
{
    for (unsigned i = 0; i < h->count; i++) voice_on(h->track, h->tone[i], velocity, strike);
    h->on = 1;
}

static void silence(struct held *h)
{
    if (!h->on) return;
    h->on = 0;
    for (unsigned i = 0; i < h->count; i++) voice_off(h->track, h->tone[i]);
}

static int any_in_mode(unsigned mode)
{
    for (unsigned s = 0; s < PLAY_SOURCES; s++)
        for (unsigned i = 0; i < PLAY_HELD; i++)
            if (P.held[s][i].used && P.held[s][i].mode == mode) return 1;
    return 0;
}

/* ---- Grid ---- */
static unsigned swing_of(uint32_t step, unsigned rate, unsigned swing)
{
    unsigned d = !(step & 1) ? 0 : rate == 24 ? swing : rate == 48 ? 2 * swing : 0;
    return d < rate ? d : rate - 1;
}

/* Is a step due? If so *gate is its length: percent of the rate, at least 1
 * tick and never past the next step. */
static int step_due(uint32_t phase, unsigned rate, unsigned swing, unsigned percent, uint16_t *gate)
{
    uint32_t step = phase / rate;
    unsigned d = swing_of(step, rate, swing);
    if (phase % rate != d) return 0;
    unsigned room = rate - d + swing_of(step + 1, rate, swing), g = rate * percent / 100;
    if (g > room) g = room;
    *gate = (uint16_t)(g ? g : 1);
    return 1;
}

static uint32_t grid_phase(struct grid *g, uint32_t tick)
{
    if (P.running) return tick;
    if (g->pending) {
        g->origin = tick - (g->pending == ORIGIN_LAST);
        g->pending = 0;
    }
    return tick - g->origin;
}

static unsigned repeat_length(void)
{
    unsigned g = P.repeat * P.repeat_gate / 100u;
    return g ? g : 1;
}

/* ---- Arpeggiator ---- */
static void arp_silence(void)
{
    for (unsigned i = 0; i < P.snd_count; i++) voice_off(P.snd[i].track, P.snd[i].note);
    P.snd_count = 0;
    P.arp_left = 0;
}

static void arp_rewind(void) { P.have_last = P.down_dir = 0; }

static void arp_forget(void)
{
    arp_rewind();
    P.stepped = P.late = 0;
    P.arp_grid.pending = 0;
}

/* After entries may have gone: if the last arp key went, stop. (A tap's note
 * that is still ringing without any entry is left to finish.) */
static void arp_check(int had_arp)
{
    if (!had_arp || any_in_mode(M_ARP)) return;
    arp_silence();
    arp_forget();
}

/* Gate of a step with `room` ticks to the next one. */
static uint16_t arp_gate(unsigned room)
{
    unsigned g = P.arp.rate * P.arp.gate / 100u;
    if (g > room) g = room;
    return (uint16_t)(g ? g : 1);
}

/* Tick at which step `s` of the running grid falls. */
static uint32_t step_tick(uint32_t s) { return s * P.arp.rate + swing_of(s, P.arp.rate, P.swing); }

/* The arp's first key has just been pressed while running: was a step missed
 * by so little that it should still sound? */
static void arp_grace(void)
{
    unsigned window = P.arp.rate / 4u;
    if (window > 6) window = 6;
    if (!P.ticked) return;
    uint32_t s = P.last / P.arp.rate;
    if (step_tick(s) > P.last) s--;             /* a swung step still to come (s > 0) */
    uint32_t point = step_tick(s);
    if (P.last - point > window || (P.fired_valid && P.fired == point)) return;
    P.late = 1;
    P.late_point = point;
}

static void arp_play(unsigned track, unsigned note, unsigned velocity)
{
    for (unsigned i = 0; i < P.snd_count; i++)
        if (P.snd[i].track == track && P.snd[i].note == note) return;
    if (P.snd_count < ARP_SOUND && voice_on(track, note, velocity, 1)) {
        P.snd[P.snd_count].track = (uint8_t)track;
        P.snd[P.snd_count++].note = (uint8_t)note;
    }
}

/* One note the arp can play. Its key gives the place in the pattern: octave
 * first, then pitch (or the order of pressing). Keys, not list positions, are
 * remembered, so adding and removing notes does not disturb the pattern. */
struct element { uint32_t key; uint8_t note, track, velocity, octave; };

/* Iterates all elements; *it starts at 0. */
static int arp_next(unsigned *it, struct element *e)
{
    unsigned per = PLAY_CHORD * 4u;
    while (*it < PLAY_HELD * per) {
        unsigned i = *it / per, j = *it % per / 4, o = *it % 4;
        const struct held *h = &P.held[PLAY_KEYS][i];
        if (!h->used || h->mode != M_ARP) { *it = (i + 1) * per; continue; }
        ++*it;
        if (j >= h->count || o >= P.arp.octaves || h->tone[j] + 12 * o > 127) continue;
        e->note = (uint8_t)(h->tone[j] + 12 * o);
        e->track = h->track;
        e->velocity = h->velocity;
        e->octave = (uint8_t)o;
        e->key = (uint32_t)o << 28
               | (P.arp.mode == PLAY_ARP_ORDER ? (h->order & 0x3ffffff) << 2 | j : (uint32_t)h->tone[j] << 4 | h->track);
        return 1;
    }
    return 0;
}

/* The element nearest to `from` in the given direction (strictly beyond it
 * unless `same`). With from_valid 0: the first one in that direction. */
static int arp_seek(int down, int from_valid, uint32_t from, int same, struct element *best)
{
    struct element e;
    unsigned it = 0;
    int found = 0;
    while (arp_next(&it, &e)) {
        if (from_valid && !(same && e.key == from) && (down ? e.key >= from : e.key <= from)) continue;
        if (!found || (down ? e.key > best->key : e.key < best->key)) *best = e, found = 1;
    }
    return found;
}

static void arp_step(void)
{
    struct element e;
    unsigned it = 0, count = 0;
    arp_silence();
    if (P.arp.mode == PLAY_ARP_REPEAT) {
        unsigned octave = P.have_last ? P.last_key + 1 : 0;
        for (unsigned tries = 0; tries < 4 && !P.snd_count; tries++, octave++) {
            unsigned o = octave % P.arp.octaves;
            for (it = 0; arp_next(&it, &e);)
                if (e.octave == o) arp_play(e.track, e.note, e.velocity);
            if (P.snd_count) P.last_key = o, P.have_last = 1;
        }
        return;
    }
    if (P.arp.mode == PLAY_ARP_RANDOM) {
        /* not the same key twice in a row, if there is another one */
        int avoid = P.have_last;
        while (arp_next(&it, &e)) count += !avoid || e.key != P.last_key;
        if (!count) {
            avoid = 0;
            for (it = 0; arp_next(&it, &e);) count++;
        }
        if (!count) return;
        P.random ^= P.random << 13;
        P.random ^= P.random >> 17;
        P.random ^= P.random << 5;
        unsigned pick = P.random % count;
        for (it = 0; arp_next(&it, &e);)
            if ((!avoid || e.key != P.last_key) && !pick--) break;
    } else {
        int updown = P.arp.mode == PLAY_ARP_INCL || P.arp.mode == PLAY_ARP_EXCL;
        int down = updown ? P.down_dir : P.arp.mode == PLAY_ARP_DOWN;
        if (!arp_seek(down, P.have_last, P.last_key, 0, &e)) {
            if (updown) {       /* turn round: INCL plays the end again, EXCL does not */
                down = !down;
                P.down_dir = (uint8_t)down;
                if (!arp_seek(down, 1, P.last_key, P.arp.mode == PLAY_ARP_INCL, &e)
                    && !arp_seek(down, 0, 0, 0, &e)) return;
            } else if (!arp_seek(down, 0, 0, 0, &e)) return;
        }
    }
    P.last_key = e.key;
    P.have_last = 1;
    arp_play(e.track, e.note, e.velocity);
}

/* ---- Events ---- */
static struct held *held_find(unsigned source, unsigned id)
{
    for (unsigned i = 0; i < PLAY_HELD; i++)
        if (P.held[source][i].used && P.held[source][i].id == id) return &P.held[source][i];
    return 0;
}

static void held_remove(struct held *h)
{
    silence(h);
    h->used = 0;
}

static void drop_latched(void)
{
    for (unsigned i = 0; i < PLAY_HELD; i++) {
        struct held *h = &P.held[PLAY_KEYS][i];
        if (h->used && !h->down && !h->tap) held_remove(h);
    }
}

static void key_down(unsigned source, unsigned id, unsigned track, unsigned note, unsigned velocity)
{
    int had_arp = any_in_mode(M_ARP), had_repeat = any_in_mode(M_REPEAT);
    struct held *h = held_find(source, id), k = { 0 };
    if (h) held_remove(h);
    k.used = k.down = 1;
    k.id = (uint8_t)id;
    k.track = (uint8_t)track;
    k.note = (uint8_t)note;
    k.velocity = (uint8_t)(velocity > 127 ? 127 : velocity);
    k.mode = (uint8_t)mode_of(source, &k);
    k.count = (uint8_t)tones_of(source, &k, k.tone);
    k.order = ++P.order;

    if (k.mode == M_ARP && P.arp.latch) {       /* a new first key replaces the latched chord */
        int down = 0;
        for (unsigned i = 0; i < PLAY_HELD; i++) {
            const struct held *o = &P.held[PLAY_KEYS][i];
            down |= o->used && o->down && o->mode == M_ARP;
        }
        if (!down) {
            drop_latched();
            arp_rewind();
        }
    }
    h = 0;
    for (unsigned i = 0; i < PLAY_HELD && !h; i++)
        if (!P.held[source][i].used) h = &P.held[source][i];
    if (h) {
        *h = k;
        if (h->mode == M_DIRECT) sound(h, h->velocity, 0);
        else if (h->mode == M_REPEAT) {
            if (!had_repeat && !P.running) P.rep_grid.pending = ORIGIN_LAST;
            sound(h, h->velocity, 1);
            h->left = (uint16_t)repeat_length();
        } else if (!had_arp) {
            if (P.running) arp_grace();
            else P.arp_grid.pending = ORIGIN_NOW;
        }
    }
    arp_check(had_arp);
}

void play_event(enum play_source source, unsigned id, unsigned track, unsigned note, unsigned velocity)
{
    if ((unsigned)source >= PLAY_SOURCES || id > 63) return;
    if (velocity) {
        if (note <= 127) key_down(source, id, track & 15, note, velocity);
        return;
    }
    struct held *h = held_find(source, id);
    if (!h) return;
    if (h->mode == M_ARP && P.arp.latch) h->down = 0;
    else if (h->mode == M_ARP && !P.stepped) h->down = 0, h->tap = 1;
    else {
        int arp = h->mode == M_ARP;
        held_remove(h);
        arp_check(arp);
    }
}

void play_pressure(enum play_source source, unsigned id, unsigned pressure)
{
    if ((unsigned)source >= PLAY_SOURCES) return;
    struct held *h = held_find(source, id);
    if (h && h->down) h->pressure = (uint8_t)(pressure > 127 ? 127 : pressure);
}

/* ---- Time ---- */
static void arp_tick(uint32_t tick)
{
    uint16_t gate;
    uint32_t point = tick;
    if (!step_due(grid_phase(&P.arp_grid, tick), P.arp.rate, P.swing, P.arp.gate, &gate)) {
        if (!P.late) return;
        uint32_t next = step_tick(P.late_point / P.arp.rate + 1);
        P.late = 0;
        if (tick <= P.late_point || tick >= next) return;       /* the position jumped */
        point = P.late_point;
        gate = arp_gate(next - tick);
    }
    P.late = 0;
    arp_step();
    P.arp_left = gate;
    if (P.running) P.fired = point, P.fired_valid = 1;
    P.stepped = 1;
    for (unsigned i = 0; i < PLAY_HELD; i++)       /* taps have had their step */
        if (P.held[PLAY_KEYS][i].tap) P.held[PLAY_KEYS][i].used = P.held[PLAY_KEYS][i].tap = 0;
    if (!any_in_mode(M_ARP)) arp_forget();         /* the note still runs out its gate */
}

void play_tick(uint32_t tick, unsigned swing_ticks)
{
    uint16_t gate;
    for (unsigned i = 0; i < VOICES; i++) P.voice[i].fresh = 0;

    /* gate ends first, so that a note ends before the next one starts */
    if (P.arp_left && !--P.arp_left) arp_silence();
    for (unsigned s = 0; s < PLAY_SOURCES; s++)
        for (unsigned i = 0; i < PLAY_HELD; i++) {
            struct held *h = &P.held[s][i];
            if (!h->used || h->mode != M_REPEAT) continue;
            if (h->since < 0xffff) h->since++;
            if (h->left && !--h->left) silence(h);
        }

    if (any_in_mode(M_REPEAT)
        && step_due(grid_phase(&P.rep_grid, tick), P.repeat, swing_ticks, P.repeat_gate, &gate))
        for (unsigned pass = 0; pass < 2; pass++)      /* end all, then strike all */
            for (unsigned s = 0; s < PLAY_SOURCES; s++)
                for (unsigned i = 0; i < PLAY_HELD; i++) {
                    struct held *h = &P.held[s][i];
                    /* a grid point right after the press would flam */
                    if (!h->used || h->mode != M_REPEAT || (uint32_t)h->since * 4 < P.repeat) continue;
                    if (!pass) silence(h);
                    else {
                        sound(h, h->pressure ? h->pressure : h->velocity, 1);
                        h->left = gate;
                    }
                }

    P.swing = (uint8_t)(swing_ticks > 255 ? 255 : swing_ticks);
    if (P.running) P.last = tick, P.ticked = 1;
    if (any_in_mode(M_ARP)) arp_tick(tick);
}

void play_transport(int running)
{
    if (P.running == !!running) return;
    P.running = !!running;
    P.ticked = P.late = P.fired_valid = 0;
    /* stopped: what is held restarts its own grid at the next tick */
    P.arp_grid.pending = !running && any_in_mode(M_ARP) ? ORIGIN_NOW : 0;
    P.rep_grid.pending = !running && any_in_mode(M_REPEAT) ? ORIGIN_NOW : 0;
}

/* ---- Settings ---- */

/* A setting changed: end what no longer fits and carry the held keys over. */
static void reconfigure(void)
{
    int had_arp = any_in_mode(M_ARP), had_repeat = any_in_mode(M_REPEAT), arp_changed = 0;
    uint32_t changed[PLAY_SOURCES] = { 0 };
    for (unsigned s = 0; s < PLAY_SOURCES; s++)
        for (unsigned i = 0; i < PLAY_HELD; i++) {
            struct held *h = &P.held[s][i];
            if (!h->used) continue;
            uint8_t tone[PLAY_CHORD];
            unsigned mode = mode_of(s, h), count = tones_of(s, h, tone);
            if (mode == h->mode && count == h->count && !memcmp(tone, h->tone, count)) continue;
            arp_changed |= mode == M_ARP || h->mode == M_ARP;
            silence(h);
            h->left = 0;
            if (!h->down && mode != M_ARP) { h->used = 0; continue; }
            h->mode = (uint8_t)mode;
            h->count = (uint8_t)count;
            memcpy(h->tone, tone, count);
            changed[s] |= 1u << i;
        }
    if (arp_changed) arp_silence();
    for (unsigned s = 0; s < PLAY_SOURCES; s++)
        for (unsigned i = 0; i < PLAY_HELD; i++) {
            struct held *h = &P.held[s][i];
            if (!(changed[s] >> i & 1)) continue;
            if (h->mode == M_DIRECT) sound(h, h->velocity, 0);
            else if (h->mode == M_REPEAT) h->since = 0xffff;    /* starts at the next grid point */
        }
    if (!P.running && !had_arp && any_in_mode(M_ARP)) P.arp_grid.pending = ORIGIN_NOW;
    if (!P.running && !had_repeat && any_in_mode(M_REPEAT)) P.rep_grid.pending = ORIGIN_NOW;
    arp_check(had_arp);
}

void play_init(play_out_fn out)
{
    memset(&P, 0, sizeof P);
    P.out = out;
    P.random = 0x2545f491;
    P.arp = (struct play_arp){ 0, PLAY_ARP_UP, 24, 1, 50, 0 };
    P.repeat_gate = 50;
    P.memory_count = 1;
}

void play_release_all(void)
{
    for (unsigned i = 0; i < VOICES; i++)
        if (P.voice[i].count) {
            P.voice[i].count = 0;
            P.out(P.voice[i].track, P.voice[i].note, 0);
        }
    memset(P.held, 0, sizeof P.held);
    P.snd_count = 0;
    P.arp_left = 0;
    P.rep_grid.pending = 0;
    arp_forget();
}

int play_busy(void)
{
    for (unsigned s = 0; s < PLAY_SOURCES; s++)
        for (unsigned i = 0; i < PLAY_HELD; i++)
            if (P.held[s][i].used) return 1;
    for (unsigned i = 0; i < VOICES; i++)
        if (P.voice[i].count) return 1;
    return 0;
}

void play_set_scale(unsigned scale, unsigned root)
{
    P.scale = (uint8_t)(scale < PLAY_SCALES ? scale : PLAY_SCALE_OFF);
    P.root = (uint8_t)(root % 12);
    reconfigure();
}
unsigned play_scale(void) { return P.scale; }
unsigned play_root(void) { return P.root; }
const char *play_scale_name(unsigned scale) { return scale_names[scale < PLAY_SCALES ? scale : 0]; }

void play_set_chord(unsigned chord)
{
    P.chord = (uint8_t)(chord < PLAY_CHORDS ? chord : PLAY_CHORD_OFF);
    reconfigure();
}
unsigned play_chord(void) { return P.chord; }
const char *play_chord_name(unsigned chord) { return chord_names[chord < PLAY_CHORDS ? chord : 0]; }

void play_chord_memory(const uint8_t *notes, unsigned count)
{
    unsigned lowest = 128, n = 1;
    int previous;
    for (unsigned i = 0; i < count; i++)
        if (notes[i] < lowest) lowest = notes[i];
    previous = (int)lowest;
    P.memory[0] = 0;
    while (n < PLAY_CHORD) {    /* the next higher distinct notes */
        unsigned next = 128;
        for (unsigned i = 0; i < count; i++)
            if (notes[i] > previous && notes[i] < next) next = notes[i];
        if (next > 127) break;
        P.memory[n++] = (uint8_t)(next - lowest);
        previous = (int)next;
    }
    P.memory_count = (uint8_t)n;
    reconfigure();
}

void play_set_arp(const struct play_arp *arp)
{
    struct play_arp a = *arp;
    a.on = !!a.on;
    a.latch = !!a.latch;
    if (a.mode >= PLAY_ARP_MODES) a.mode = PLAY_ARP_UP;
    if (!a.rate) a.rate = 24;
    a.octaves = a.octaves < 1 ? 1 : a.octaves > 4 ? 4 : a.octaves;
    a.gate = a.gate < 5 ? 5 : a.gate > 100 ? 100 : a.gate;
    if (a.mode != P.arp.mode) arp_rewind();
    P.arp = a;
    if (!a.latch) {
        int had_arp = any_in_mode(M_ARP);
        drop_latched();
        arp_check(had_arp);
    }
    reconfigure();
}
const struct play_arp *play_arp(void) { return &P.arp; }
const char *play_arp_name(unsigned mode)
{
    static const char names[PLAY_ARP_MODES][6] = { "UP", "DOWN", "INCL", "EXCL", "RAND", "ORDR", "REPT" };
    return names[mode < PLAY_ARP_MODES ? mode : 0];
}

void play_set_repeat(unsigned rate_ticks, unsigned gate_percent)
{
    P.repeat = (uint16_t)(rate_ticks > 384 ? 384 : rate_ticks);
    P.repeat_gate = (uint16_t)(gate_percent < 5 ? 5 : gate_percent > 100 ? 100 : gate_percent);
    reconfigure();
}
unsigned play_repeat(void) { return P.repeat; }

void play_set_drum_tracks(unsigned mask)
{
    P.drums = (uint16_t)mask;
    reconfigure();
}
