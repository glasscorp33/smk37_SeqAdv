/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* Host tests for the SeqAdv sequencer engine (app/seqadv_seq.c): the M1
 * single-track tests (on track 1) and the M2 tests for 16 tracks.
 * Build: cc -std=c11 -Wall -Wextra -Werror -Iapp tests/seqadv/test_seq.c app/seqadv_seq.c */
#include "seqadv_seq.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned failures, checks;
#define CHECK(cond) do { ++checks; if (!(cond)) { ++failures; \
    fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); } } while (0)

/* Every emitted message, stamped with the tick that produced it. */
struct event { unsigned tick, ports, n; uint8_t b[3]; };
enum { LOG_MAX = 1 << 20 };
static struct event *events;
static unsigned count, now;   /* now: index of the tick being produced */

/* Sounding notes as seen by a receiver, per port, channel and note. */
static uint8_t held[2][16][128];
static unsigned ons, offs, double_on, orphan_off, clocks;

static void emit(unsigned ports, const uint8_t *bytes, unsigned n)
{
    if (count < LOG_MAX) {
        struct event *e = &events[count++];
        e->tick = now; e->ports = ports; e->n = n; memcpy(e->b, bytes, n);
    }
    unsigned status = bytes[0] & 0xf0U, ch = bytes[0] & 15U;
    if (bytes[0] == 0xf8) ++clocks;
    for (unsigned p = 0; p < 2; ++p) {
        if (!(ports & (1U << p))) continue;
        if (status == 0x90 && n == 3 && bytes[2]) {
            if (held[p][ch][bytes[1]]) ++double_on;
            held[p][ch][bytes[1]] = 1; ++ons;
        } else if (status == 0x80 || (status == 0x90 && n == 3 && !bytes[2])) {
            if (!held[p][ch][bytes[1]]) ++orphan_off;
            held[p][ch][bytes[1]] = 0; ++offs;
        }
    }
}
static unsigned held_total(void)
{
    unsigned total = 0;
    for (unsigned p = 0; p < 2; ++p) for (unsigned c = 0; c < 16; ++c) for (unsigned k = 0; k < 128; ++k) total += held[p][c][k];
    return total;
}
static void reset(void)
{
    count = now = 0; memset(held, 0, sizeof held);
    ons = offs = double_on = orphan_off = clocks = 0;
    seq_init();
}
static void run(unsigned ticks) { for (unsigned i = 0; i < ticks; ++i) { seq_tick(emit); ++now; } }
static int is_on(const struct event *e) { return (e->b[0] & 0xf0) == 0x90 && e->n == 3 && e->b[2]; }
static int is_off(const struct event *e) { return (e->b[0] & 0xf0) == 0x80; }
static void put(unsigned step, unsigned note, unsigned gate)
{ uint8_t n = (uint8_t)note; CHECK(seq_step_set(0, step, &n, 1, 100, gate) == 0); }

/* 1. Clock on every 4th tick, ons only on step boundaries, order offs/clock/ons. */
static void test_clock_and_order(void)
{
    reset();
    for (unsigned s = 0; s < 16; ++s) put(s, 60 + s % 5, s % 2 ? 24 : 12);
    seq_start(emit);
    CHECK(count == 1 && events[0].b[0] == 0xfa && events[0].ports == SEQ_PORTS_ALL);
    unsigned first = count;
    run(16 * 24 * 4);
    CHECK(count > first + 1 && events[first].b[0] == 0xf8 && events[first].tick == 0);
    CHECK(is_on(&events[first + 1]) && events[first + 1].tick == 0 && events[first + 1].b[1] == 60);
    unsigned clock_ticks = 0;
    for (unsigned t = 0; t < 16 * 24 * 4; ++t) {
        unsigned phase = 0, clock_here = 0;     /* 0 offs, 1 clock, 2 ons */
        for (unsigned i = first; i < count; ++i) {
            const struct event *e = &events[i];
            if (e->tick != t) continue;
            if (e->b[0] == 0xf8) { CHECK(phase <= 1); phase = 1; ++clock_here; }
            else if (is_off(e)) CHECK(phase == 0);
            else if (is_on(e)) { CHECK(t % 24 == 0); phase = 2; }
            else CHECK(0);
        }
        CHECK(clock_here == (t % 4 == 0));
        clock_ticks += clock_here;
    }
    CHECK(clock_ticks == 16 * 24);
    CHECK(double_on == 0 && orphan_off == 0);
}

/* 2. The note-off arrives exactly gate ticks after its note-on. */
static void test_gate(void)
{
    static const unsigned gates[] = {1, 2, 11, 12, 23, 24, 25, 47, 95, 96};
    for (unsigned g = 0; g < sizeof gates / sizeof gates[0]; ++g) {
        reset();
        put(0, 64, gates[g]);
        seq_start(emit);
        run(16 * 24 * 3);
        unsigned pairs = 0;
        for (unsigned i = 0; i < count; ++i) {
            if (!is_on(&events[i])) continue;
            unsigned j = i + 1;
            while (j < count && !(is_off(&events[j]) && events[j].b[1] == 64)) ++j;
            if (j == count) continue;       /* still sounding at the end of the run */
            CHECK(events[j].tick - events[i].tick == gates[g]);
            ++pairs;
        }
        CHECK(pairs >= 2);
        CHECK(double_on == 0 && orphan_off == 0);
    }
}

/* 3. Lengths 1, 16, 17, 128 wrap to step 0. */
static void test_lengths(void)
{
    static const unsigned lengths[] = {1, 16, 17, 128};
    for (unsigned l = 0; l < 4; ++l) {
        reset();
        for (unsigned s = 0; s < SEQ_STEPS; ++s) put(s, s, 6);
        seq_set_length(0, lengths[l]);
        CHECK(seq_track(0)->length == lengths[l]);
        seq_start(emit);
        unsigned steps = lengths[l] * 3 + 5;
        for (unsigned k = 0; k < steps; ++k) {
            CHECK(seq_position(0) == k % lengths[l]);
            run(24);
        }
        unsigned k = 0;
        for (unsigned i = 0; i < count; ++i) {
            if (!is_on(&events[i])) continue;
            CHECK(events[i].b[1] == k % lengths[l]);
            CHECK(events[i].tick == k * 24);
            ++k;
        }
        CHECK(k == steps);
    }
    reset();
    seq_set_length(0, 0); CHECK(seq_track(0)->length == 1);
    seq_set_length(0, 500); CHECK(seq_track(0)->length == 128);
}

/* 4. A sounding note that starts again is released first. */
static void test_retrigger(void)
{
    reset();
    put(0, 60, 48); put(1, 60, 48);
    seq_start(emit);
    run(24 * 2 + 1);
    unsigned at = 0, seen = 0;
    for (unsigned i = 0; i < count; ++i)
        if (events[i].tick == 24 && (is_on(&events[i]) || is_off(&events[i]))) {
            if (!seen) CHECK(is_off(&events[i]) && events[i].b[1] == 60);
            else CHECK(is_on(&events[i]) && events[i].b[1] == 60);
            ++seen; at = i;
        }
    CHECK(seen == 2 && at > 0);
    CHECK(double_on == 0 && orphan_off == 0);
    seq_stop(emit);
    CHECK(held_total() == 0 && ons == offs);
}

/* 5. Stop releases everything; long randomised run with edits keeps one
 * note-off per note-on, on the note-on's own channel and ports. */
static unsigned rng = 12345;
static unsigned rnd(unsigned n) { rng = rng * 1103515245U + 12345U; return (rng >> 16) % n; }
static void test_stop_and_random(void)
{
    reset();
    uint8_t chord[4] = {60, 64, 67, 71};
    CHECK(seq_step_set(0, 0, chord, 4, 90, 96) == 0);
    put(1, 50, 96); put(2, 52, 30);
    seq_start(emit);
    run(24 * 3 + 5);
    CHECK(held_total() > 0);
    seq_stop(emit);
    CHECK(held_total() == 0 && seq_sounding() == 0);
    CHECK(events[count - 1].b[0] == 0xfc);
    unsigned before = count;
    seq_stop(emit);                         /* stopping twice sends nothing */
    CHECK(count == before);

    for (unsigned round = 0; round < 20; ++round) {
        reset();
        rng = 1000U + round;
        for (unsigned s = 0; s < SEQ_STEPS; ++s)
            if (rnd(3)) {
                uint8_t notes[4]; unsigned n = 1 + rnd(4);
                for (unsigned i = 0; i < n; ++i) notes[i] = (uint8_t)(36 + rnd(24));
                CHECK(seq_step_set(0, s, notes, n, 1 + rnd(127), 1 + rnd(96)) == 0);
            }
        seq_set_length(0, 1 + rnd(128));
        seq_start(emit);
        for (unsigned t = 0; t < 40000; ++t) {
            seq_tick(emit); ++now;
            switch (rnd(400)) {
            case 0: seq_set_length(0, 1 + rnd(128)); break;
            case 1: seq_set_channel(0, rnd(16)); break;
            case 2: seq_step_clear(0, rnd(SEQ_STEPS)); break;
            case 3: { uint8_t n = (uint8_t)(rnd(128)); (void)seq_step_set(0, rnd(SEQ_STEPS), &n, 1, 100, 1 + rnd(96)); break; }
            case 4: (void)seq_step_add_note(0, rnd(SEQ_STEPS), rnd(128)); break;
            case 5: seq_step_gate(0, rnd(SEQ_STEPS), rnd(200)); break;
            case 6: seq_set_ports(0, rnd(4)); break;
            case 7: if (!rnd(10)) { seq_stop(emit); CHECK(held_total() == 0); seq_start(emit); } break;
            case 8: if (!rnd(10)) seq_start(emit); break;   /* restart while running */
            default: break;
            }
            CHECK(seq_sounding() <= SEQ_VOICES);
        }
        seq_stop(emit);
        CHECK(held_total() == 0 && seq_sounding() == 0);
        CHECK(double_on == 0 && orphan_off == 0);
        CHECK(ons == offs && ons > 1000);
    }
    /* Ticks while stopped send nothing. */
    before = count; run(100); CHECK(count == before);
}

/* 6. Four notes on one step start on the same tick. */
static void test_chord(void)
{
    reset();
    uint8_t chord[4] = {48, 55, 60, 64};
    CHECK(seq_step_set(0, 3, chord, 4, 77, 20) == 0);
    CHECK(seq_step(0, 3)->count == 4);
    uint8_t five[5] = {1, 2, 3, 4, 5};
    CHECK(seq_step_set(0, 4, five, 5, 100, 12) == -1);
    CHECK(seq_step_add_note(0, 3, 70) == -1);
    CHECK(seq_step_add_note(0, 3, 55) == 0 && seq_step(0, 3)->count == 4);  /* duplicate */
    uint8_t dup[3] = {50, 50, 51};
    CHECK(seq_step_set(0, 5, dup, 3, 100, 12) == 0 && seq_step(0, 5)->count == 2);
    seq_start(emit);
    run(16 * 24);
    unsigned seen = 0;
    for (unsigned i = 0; i < count; ++i)
        if (is_on(&events[i])) {
            if (events[i].b[1] == 50 || events[i].b[1] == 51) continue;
            CHECK(events[i].tick == 3 * 24 && events[i].b[1] == chord[seen] && events[i].b[2] == 77);
            ++seen;
        }
    CHECK(seen == 4);
    CHECK(double_on == 0 && orphan_off == 0);
}

/* Defaults from the design. */
static void test_defaults(void)
{
    reset();
    const struct seq_track *t = seq_track(0);
    CHECK(t->length == 16 && t->channel == 0 && t->ports == (SEQ_PORT_DIN | SEQ_PORT_USB));
    for (unsigned s = 0; s < SEQ_STEPS; ++s)
        CHECK(t->step[s].count == 0 && t->step[s].gate == 12 && t->step[s].velocity == 100);
    CHECK(!seq_running() && seq_position(0) == 0);
    seq_set_channel(0, 9); put(0, 60, 12);
    seq_start(emit); run(1);
    CHECK(count == 3 && events[2].b[0] == 0x99 && events[2].b[1] == 60 && events[2].b[2] == 100);
    seq_set_channel(0, 3); run(12);            /* off goes to the old channel */
    unsigned old_channel_off = 0;
    for (unsigned i = 0; i < count; ++i) old_channel_off += events[i].b[0] == 0x89 && events[i].tick == 12;
    CHECK(old_channel_off == 1 && held_total() == 0);
    seq_set_ports(0, SEQ_PORT_DIN); seq_stop(emit); seq_start(emit); run(1);
    CHECK(events[count - 1].ports == SEQ_PORT_DIN && events[count - 1].b[0] == 0x93);
    seq_stop(emit);
    CHECK(held_total() == 0);
}


/* ---- M2: 16 tracks ---- */
static void putt(unsigned t, unsigned step, unsigned note, unsigned gate)
{ uint8_t n = (uint8_t)note; CHECK(seq_step_set(t, step, &n, 1, 100, gate) == 0); }
static unsigned ch_of(const struct event *e) { return e->b[0] & 15U; }

/* The default track setup of the design. */
static void test_track_defaults(void)
{
    reset();
    static const char *const names[SEQ_TRACKS] = {"S-1 #1", "S-1 #2", "T-8 DRUMS", "T-8 BASS", "P-6 PADS",
        "P-6 GRAN", "FM-1", "SPARE", "TRACK 09", "TRACK 10", "TRACK 11", "TRACK 12", "TRACK 13",
        "TRACK 14", "TRACK 15", "TRACK 16"};
    static const unsigned channels[SEQ_TRACKS] = {1, 2, 10, 3, 11, 4, 5, 6, 7, 8, 9, 12, 13, 14, 15, 16};
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        const struct seq_track *k = seq_track(t);
        CHECK(!strcmp(k->name, names[t]));
        CHECK(k->channel + 1U == channels[t]);
        CHECK(k->length == 16 && k->rate == 24 && k->ports == SEQ_PORTS_ALL && k->colour == t);
        CHECK(((k->flags & SEQ_FLAG_DRUM) != 0) == (t == 2 || t == 4));
        CHECK(!(k->flags & SEQ_FLAG_MUTED));
        CHECK(k->pad_base == (t == 4 ? 48 : 36));
    }
    CHECK(seq_track(SEQ_TRACKS) == NULL && seq_step(SEQ_TRACKS, 0) == NULL && seq_step(0, SEQ_STEPS) == NULL);
    CHECK(seq_swing() == 0 && seq_mute_quantise() == SEQ_MUTE_INSTANT && seq_clock_ports() == SEQ_PORTS_ALL);
    seq_set_name(8, "LONG NAME OVER 12"); CHECK(!strcmp(seq_track(8)->name, "LONG NAME OV"));
    seq_set_name(8, "A\tB"); CHECK(!strcmp(seq_track(8)->name, "A_B"));
    seq_set_drum(9, 1); CHECK(seq_track(9)->flags & SEQ_FLAG_DRUM);
    seq_set_drum(9, 0); CHECK(!(seq_track(9)->flags & SEQ_FLAG_DRUM));
}

/* 16 tracks, each on its own channel with its own length, wrap on their own. */
static void test_multitrack(void)
{
    reset();
    unsigned length[SEQ_TRACKS];
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        length[t] = 1 + (t * 7U + 3U) % 40U;
        seq_set_length(t, length[t]);
        seq_set_channel(t, t);
        for (unsigned s = 0; s < length[t]; ++s) putt(t, s, 20 + s, 3);
    }
    seq_start(emit);
    unsigned ticks = 24 * 200;
    run(ticks);
    unsigned k[SEQ_TRACKS] = {0};
    for (unsigned i = 0; i < count; ++i) {
        const struct event *e = &events[i];
        if (!is_on(e)) continue;
        unsigned t = ch_of(e);
        CHECK(e->tick == k[t] * 24U);
        CHECK(e->b[1] == 20 + k[t] % length[t]);
        ++k[t];
    }
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) CHECK(k[t] == 200);
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) CHECK(seq_position(t) == 200 % length[t]);
    CHECK(double_on == 0 && orphan_off == 0);
    seq_stop(emit);
    CHECK(held_total() == 0 && ons == offs);
}

/* Step resolution per track. */
static void test_rates(void)
{
    static const unsigned rates[] = {96, 64, 48, 32, 24, 16, 12, 8};
    reset();
    for (unsigned r = 0; r < 8; ++r) {
        CHECK(seq_set_rate(r, rates[r]) == 0 && seq_track(r)->rate == rates[r]);
        seq_set_channel(r, r);
        for (unsigned s = 0; s < 16; ++s) putt(r, s, 60, 4);
    }
    CHECK(seq_set_rate(0, 25) == -1 && seq_set_rate(0, 0) == -1 && seq_set_rate(SEQ_TRACKS, 24) == -1);
    CHECK(seq_track(0)->rate == 96);
    seq_start(emit);
    run(96 * 16);
    unsigned k[8] = {0};
    for (unsigned i = 0; i < count; ++i)
        if (is_on(&events[i])) { unsigned t = ch_of(&events[i]); CHECK(events[i].tick == k[t] * rates[t]); ++k[t]; }
    for (unsigned r = 0; r < 8; ++r) CHECK(k[r] == 96U * 16U / rates[r]);
    /* Changing the rate while playing: a step already past the new length
     * moves on at the next tick and nothing fires twice. */
    reset();
    for (unsigned s = 0; s < 16; ++s) putt(0, s, 40 + s, 2);
    seq_start(emit);
    run(20);                                /* step 0, tick 20 of 24 */
    CHECK(seq_set_rate(0, 12) == 0);
    run(1);                                 /* step 0 ends here */
    CHECK(seq_position(0) == 1);
    run(12 * 4);
    unsigned seen = 0;
    for (unsigned i = 0; i < count; ++i)
        if (is_on(&events[i])) { CHECK(events[i].b[1] == 40 + seen); ++seen; }
    CHECK(seen == 5 && double_on == 0 && orphan_off == 0);
}

/* Swing: odd 1/16 steps late by 0/2/4/6/8/12 ticks, odd 1/8 steps by twice
 * that, other rates straight. Clock stays on its grid. */
static void test_swing(void)
{
    static const unsigned offset[SEQ_SWINGS] = {0, 2, 4, 6, 8, 12};
    static const unsigned percent[SEQ_SWINGS] = {50, 54, 58, 62, 66, 75};
    for (unsigned w = 0; w < SEQ_SWINGS; ++w) {
        reset();
        seq_set_swing(w);
        CHECK(seq_swing() == w && seq_swing_percent(w) == percent[w]);
        CHECK(seq_set_rate(1, 48) == 0 && seq_set_rate(2, 16) == 0 && seq_set_rate(3, 12) == 0);
        for (unsigned t = 0; t < 4; ++t) {
            seq_set_channel(t, t);
            for (unsigned s = 0; s < 16; ++s) putt(t, s, 60, 1);
        }
        seq_start(emit);
        run(48 * 16);
        unsigned k[4] = {0}, rate[4] = {24, 48, 16, 12};
        for (unsigned i = 0; i < count; ++i) {
            const struct event *e = &events[i];
            if (e->b[0] == 0xf8) CHECK(e->tick % 4 == 0);
            if (!is_on(e)) continue;
            unsigned t = ch_of(e), late = (k[t] & 1U) ? (t == 0 ? offset[w] : t == 1 ? 2 * offset[w] : 0) : 0;
            CHECK(e->tick == (k[t] % 16U) * rate[t] + (k[t] / 16U) * 16U * rate[t] + late);
            CHECK(seq_swing_offset(t, k[t] % 16U) == late);
            ++k[t];
        }
        CHECK(k[0] == 32 && k[1] == 16 && k[2] == 48 && k[3] == 64);
        CHECK(double_on == 0 && orphan_off == 0 && clocks == 48 * 16 / 4);
    }
    reset(); seq_set_swing(99); CHECK(seq_swing() == SEQ_SWINGS - 1);
    CHECK(seq_swing_percent(99) == 75);
    /* Swing changes at random moments: every step still fires exactly once,
     * inside its own step. */
    reset();
    for (unsigned s = 0; s < 16; ++s) putt(0, s, 60 + s % 2, 1);
    seq_start(emit);
    rng = 77;
    for (unsigned t = 0; t < 24 * 400; ++t) { if (!rnd(7)) seq_set_swing(rnd(SEQ_SWINGS)); seq_tick(emit); ++now; }
    unsigned k = 0;
    for (unsigned i = 0; i < count; ++i)
        if (is_on(&events[i])) {
            CHECK(events[i].tick / 24U == k && events[i].tick % 24U <= 12U);
            CHECK(events[i].b[1] == 60 + k % 2);
            ++k;
        }
    CHECK(k == 400 && double_on == 0 && orphan_off == 0);
}

/* Instant mute: offs at mute time, nothing while muted, back on the next step. */
static void test_mute_instant(void)
{
    reset();
    for (unsigned s = 0; s < 16; ++s) putt(0, s, 50, 20);
    putt(1, 0, 70, 96);
    seq_set_channel(1, 1);
    seq_start(emit);
    run(30);                                /* step 1 note sounding (24..44) */
    unsigned before = count;
    seq_mute(emit, 0, 1);
    CHECK(seq_muted(0) && !seq_mute_pending(0));
    CHECK(count == before + 1 && is_off(&events[before]) && events[before].b[1] == 50 && events[before].tick == 30);
    CHECK(held[0][0][50] == 0 && held[0][1][70] == 1);   /* other tracks keep playing */
    run(24 * 3);
    for (unsigned i = before + 1; i < count; ++i) CHECK(!(is_on(&events[i]) && ch_of(&events[i]) == 0));
    seq_mute(emit, 0, 0);
    CHECK(!seq_muted(0));
    unsigned at = count;
    run(24);
    unsigned resumed = 0;
    for (unsigned i = at; i < count; ++i) if (is_on(&events[i]) && ch_of(&events[i]) == 0) { CHECK(events[i].tick % 24 == 0); ++resumed; }
    CHECK(resumed == 1);
    seq_mute(emit, 0, 1); seq_mute(emit, 0, 1);  /* twice: no extra messages */
    seq_stop(emit);
    CHECK(held_total() == 0 && double_on == 0 && orphan_off == 0 && ons == offs);
    /* Stopped: mute applies at once, the transport stays silent. */
    reset(); seq_set_mute_quantise(SEQ_MUTE_BAR);
    seq_mute(emit, 3, 1); CHECK(seq_muted(3) && !seq_mute_pending(3) && count == 0);
}

/* Quantised mutes: queued to the next step, beat or bar of the global grid. */
static void test_mute_quantised(void)
{
    static const unsigned grid[SEQ_MUTE_MODES] = {1, 24, 96, 384};
    for (unsigned q = SEQ_MUTE_STEP; q < SEQ_MUTE_MODES; ++q) {
        reset();
        seq_set_mute_quantise(q);
        CHECK(seq_mute_quantise() == q);
        for (unsigned s = 0; s < 16; ++s) putt(0, s, 50, 30);  /* gate overlaps the next step */
        seq_start(emit);
        run(30);
        seq_mute(emit, 0, 1);
        CHECK(!seq_muted(0) && seq_mute_pending(0));
        unsigned due = (30 + grid[q] - 1) / grid[q] * grid[q];
        if (due == 30) due += grid[q];
        while (now <= due) { CHECK(!seq_muted(0)); seq_tick(emit); ++now; }
        CHECK(seq_muted(0) && !seq_mute_pending(0));
        /* The mute's note-offs come first on that tick, before its clock. */
        unsigned first = count;
        for (unsigned i = 0; i < count; ++i) if (events[i].tick == due) { first = i; break; }
        CHECK(first < count && is_off(&events[first]));
        for (unsigned i = 0; i < count; ++i) {
            if (is_on(&events[i])) CHECK(events[i].tick < due);
            if (events[i].tick == due && events[i].b[0] == 0xf8) CHECK(i > first);
        }
        CHECK(held_total() == 0);
        /* Unmute, then cancel a queued change by asking for the current state. */
        seq_mute(emit, 0, 0); CHECK(seq_mute_pending(0));
        seq_mute(emit, 0, 1); CHECK(!seq_mute_pending(0) && seq_muted(0));
        run(grid[q] * 2); CHECK(seq_muted(0));
        seq_mute(emit, 0, 0);
        unsigned asked = now;
        run(grid[q] + 24);
        CHECK(!seq_muted(0));
        unsigned first_on = 0;
        for (unsigned i = 0; i < count; ++i) if (is_on(&events[i]) && events[i].tick >= asked) { first_on = events[i].tick; break; }
        CHECK(first_on >= asked && first_on % 24 == 0 && first_on - asked <= grid[q] + 24);
        seq_stop(emit);
        CHECK(held_total() == 0 && double_on == 0 && orphan_off == 0 && ons == offs);
    }
    /* A queued change is applied at stop; switching to INSTANT flushes it. */
    reset(); seq_set_mute_quantise(SEQ_MUTE_BAR);
    seq_start(emit); run(5);
    seq_mute(emit, 2, 1); CHECK(seq_mute_pending(2));
    seq_stop(emit); CHECK(seq_muted(2) && !seq_mute_pending(2));
    seq_start(emit); run(5);
    seq_mute(emit, 2, 0); CHECK(seq_mute_pending(2));
    seq_set_mute_quantise(SEQ_MUTE_INSTANT); run(1);
    CHECK(!seq_muted(2) && !seq_mute_pending(2));
    seq_set_mute_quantise(77); CHECK(seq_mute_quantise() == SEQ_MUTE_INSTANT);
}

/* Two tracks on one channel playing the same note: off before the second on. */
static void test_shared_channel(void)
{
    reset();
    seq_set_channel(1, 0);
    putt(0, 0, 60, 48); putt(1, 0, 60, 48); putt(1, 1, 62, 12);
    seq_start(emit);
    run(100);
    CHECK(double_on == 0 && orphan_off == 0);
    unsigned order = 0;
    for (unsigned i = 0; i < count; ++i)
        if (events[i].tick == 0 && events[i].n == 3 && events[i].b[1] == 60) {
            CHECK(order == 1 ? is_off(&events[i]) : is_on(&events[i]));
            ++order;
        }
    CHECK(order == 3);
    seq_stop(emit);
    CHECK(held_total() == 0 && seq_sounding() == 0);
}

/* Clock, Start and Stop go only to the clock ports. */
static void test_clock_ports(void)
{
    reset();
    seq_set_clock_ports(SEQ_PORT_DIN);
    putt(0, 0, 60, 6);
    seq_start(emit); run(48); seq_stop(emit);
    unsigned realtime = 0;
    for (unsigned i = 0; i < count; ++i)
        if (events[i].n == 1) { CHECK(events[i].ports == SEQ_PORT_DIN); ++realtime; }
        else CHECK(events[i].ports == SEQ_PORTS_ALL);
    CHECK(realtime == 2 + 12);
    reset();
    seq_set_clock_ports(0);
    putt(0, 0, 60, 6);
    seq_start(emit); run(48); seq_stop(emit);
    for (unsigned i = 0; i < count; ++i) CHECK(events[i].n == 3);
    CHECK(ons == 2 && offs == 2);
    seq_set_clock_ports(SEQ_PORTS_ALL);
}

/* Long randomised run over 16 tracks with mutes, swing, rates and edits. */
static void test_random_tracks(void)
{
    for (unsigned round = 0; round < 12; ++round) {
        reset();
        rng = 5000U + round;
        for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
            seq_set_channel(t, rnd(16));
            seq_set_length(t, 1 + rnd(128));
            (void)seq_set_rate(t, (unsigned[]){96, 64, 48, 32, 24, 16, 12, 8}[rnd(8)]);
            for (unsigned s = 0; s < SEQ_STEPS; ++s)
                if (!rnd(3)) {
                    uint8_t notes[4]; unsigned n = 1 + rnd(4);
                    for (unsigned i = 0; i < n; ++i) notes[i] = (uint8_t)(30 + rnd(40));
                    CHECK(seq_step_set(t, s, notes, n, 1 + rnd(127), 1 + rnd(96)) == 0);
                }
        }
        seq_set_mute_quantise(rnd(SEQ_MUTE_MODES));
        seq_start(emit);
        for (unsigned k = 0; k < 30000; ++k) {
            seq_tick(emit); ++now;
            unsigned t = rnd(SEQ_TRACKS);
            switch (rnd(120)) {
            case 0: seq_set_length(t, 1 + rnd(128)); break;
            case 1: seq_set_channel(t, rnd(16)); break;
            case 2: seq_step_clear(t, rnd(SEQ_STEPS)); break;
            case 3: { uint8_t n = (uint8_t)rnd(128); (void)seq_step_set(t, rnd(SEQ_STEPS), &n, 1, 100, 1 + rnd(96)); break; }
            case 4: (void)seq_step_add_note(t, rnd(SEQ_STEPS), rnd(128)); break;
            case 5: seq_step_gate(t, rnd(SEQ_STEPS), rnd(200)); break;
            case 6: seq_set_ports(t, rnd(4)); break;
            case 7: case 8: case 9: seq_mute(emit, t, (int)rnd(2)); break;
            case 10: seq_set_swing(rnd(SEQ_SWINGS)); break;
            case 11: (void)seq_set_rate(t, (unsigned[]){96, 64, 48, 32, 24, 16, 12, 8}[rnd(8)]); break;
            case 12: seq_set_mute_quantise(rnd(SEQ_MUTE_MODES)); break;
            case 13: if (!rnd(20)) { seq_stop(emit); CHECK(held_total() == 0 && seq_sounding() == 0); seq_start(emit); } break;
            case 14: if (!rnd(20)) seq_start(emit); break;
            default: break;
            }
            for (unsigned m = 0; m < SEQ_TRACKS; ++m) if (seq_muted(m)) CHECK(seq_track_sounding(m) == 0);
        }
        seq_stop(emit);
        CHECK(held_total() == 0 && seq_sounding() == 0);
        CHECK(double_on == 0 && orphan_off == 0);
        CHECK(ons == offs && ons > 2000);
    }
}

int main(void)
{
    events = calloc(LOG_MAX, sizeof *events);
    if (!events) return 2;
    test_defaults();
    test_clock_and_order();
    test_gate();
    test_lengths();
    test_retrigger();
    test_stop_and_random();
    test_chord();
    test_track_defaults();
    test_multitrack();
    test_rates();
    test_swing();
    test_mute_instant();
    test_mute_quantised();
    test_shared_channel();
    test_clock_ports();
    test_random_tracks();
    free(events);
    printf("seqadv engine: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
