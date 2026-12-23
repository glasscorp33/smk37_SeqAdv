/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* Host tests for the SeqAdv sequencer engine v2 (app/seqadv_seq.c).
 * Build: cc -std=c11 -Wall -Wextra -Werror -Iapp tests/seqadv/test_seq.c app/seqadv_seq.c
 * With -DSEQ_COUNT_OPS the worst-case work per tick is measured and printed. */
#include "seqadv_seq.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned failures, checks;
#define CHECK(cond) do { ++checks; if (!(cond)) { if (++failures < 40) \
    fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); } } while (0)

/* ---- Receiver: logs every message and checks note pairing ---- */
struct msg { uint32_t tick; uint8_t ports, n, b[3]; };
struct ctl { uint32_t tick; uint8_t track, slot; int value; };
enum { LOG_MAX = 1 << 18 };
static struct msg *msgs;
static struct ctl ctls[LOG_MAX];
static unsigned count, ncontrols;
static uint32_t now;
static int in_tick;
static uint8_t held[3][16][128];
static unsigned ons, offs, double_on, orphan_off, stray, bad_message;

static void midi(unsigned ports, const uint8_t *b, unsigned n)
{
    if (count < LOG_MAX) {
        struct msg *m = &msgs[count++];
        m->tick = now; m->ports = (uint8_t)ports; m->n = (uint8_t)n;
        memset(m->b, 0, 3); memcpy(m->b, b, n);
    }
    if (!ports || ports > 7) ++bad_message;
    if (n == 1) {
        if (b[0] != 0xf8 && b[0] != 0xfa && b[0] != 0xfc) ++bad_message;
        if (b[0] == 0xf8 && (!in_tick || now % 4)) ++stray;
        return;
    }
    unsigned status = b[0] & 0xf0U, ch = b[0] & 15U;
    if (n != 3 || b[1] > 127 || b[2] > 127 || (status != 0x90 && status != 0x80) || (status == 0x90 && !b[2])) { ++bad_message; return; }
    if (status == 0x90 && !in_tick) ++stray;            /* note-ons only come from ticks */
    for (unsigned p = 0; p < 3; ++p) {
        if (!(ports & (1U << p))) continue;
        if (status == 0x90) { if (held[p][ch][b[1]]) ++double_on; held[p][ch][b[1]] = 1; ++ons; }
        else { if (!held[p][ch][b[1]]) ++orphan_off; held[p][ch][b[1]] = 0; ++offs; }
    }
}
static void control(unsigned track, unsigned slot, int value)
{
    CHECK(track < SEQ_TRACKS && slot < SEQ_SLOTS && value >= -1 && value <= 127);
    if (ncontrols < LOG_MAX) ctls[ncontrols++] = (struct ctl){now, (uint8_t)track, (uint8_t)slot, value};
}
static const struct seq_out out = {midi, control};

static unsigned held_total(void)
{
    unsigned n = 0;
    for (unsigned p = 0; p < 3; ++p) for (unsigned c = 0; c < 16; ++c) for (unsigned k = 0; k < 128; ++k) n += held[p][c][k];
    return n;
}
static void clear_log(void) { count = ncontrols = 0; }
static void reset(void)
{
    seq_init();                 /* releases what the last test left */
    clear_log(); now = 0; memset(held, 0, sizeof held);
    ons = offs = double_on = orphan_off = stray = bad_message = 0;
    seq_seed(1);
}
static void tick1(void)
{
    now = seq_ticks(); in_tick = 1; seq_tick(); in_tick = 0;
}
static void run(unsigned n) { while (n--) tick1(); }
/* Run until tick t has been produced. */
static void run_to(uint32_t t) { while (seq_running() && seq_ticks() <= t) tick1(); }
static int is_on(const struct msg *m) { return m->n == 3 && (m->b[0] & 0xf0) == 0x90; }
static int is_off(const struct msg *m) { return m->n == 3 && (m->b[0] & 0xf0) == 0x80; }
/* Ticks of the note-ons of a note (-1 any) on a channel (-1 any). */
static unsigned on_ticks(int channel, int note, uint32_t *ticks, unsigned room)
{
    unsigned n = 0;
    for (unsigned i = 0; i < count; ++i)
        if (is_on(&msgs[i]) && (channel < 0 || (msgs[i].b[0] & 15) == channel) && (note < 0 || msgs[i].b[1] == note)) {
            if (n < room) ticks[n] = msgs[i].tick;
            ++n;
        }
    return n;
}
static unsigned off_ticks(int note, uint32_t *ticks, unsigned room)
{
    unsigned n = 0;
    for (unsigned i = 0; i < count; ++i)
        if (is_off(&msgs[i]) && (note < 0 || msgs[i].b[1] == note)) { if (n < room) ticks[n] = msgs[i].tick; ++n; }
    return n;
}
static unsigned ons_of(int note) { return on_ticks(-1, note, NULL, 0); }
#define EXPECT_ONS(note, ...) do { uint32_t want_[] = {__VA_ARGS__}, got_[64]; unsigned n_ = on_ticks(-1, note, got_, 64); \
    CHECK(n_ == sizeof want_ / sizeof *want_); \
    for (unsigned i_ = 0; i_ < n_ && i_ < sizeof want_ / sizeof *want_; ++i_) CHECK(got_[i_] == want_[i_]); } while (0)
static void clean(void)
{
    CHECK(!double_on && !orphan_off && !stray && !bad_message);
}
static void stop_clean(void)
{
    seq_stop();
    CHECK(held_total() == 0 && seq_sounding() == 0 && ons == offs);
    clean();
}

/* ---- Pool accounting: lists sorted, counted, disjoint; nothing leaks ---- */
static void audit(void)
{
    static uint8_t seen[SEQ_EVENTS];
    unsigned used = 0, bad = 0;
    memset(seen, 0, sizeof seen);
    for (unsigned sq = 0; sq < SEQ_SEQUENCES; ++sq)
        for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
            const struct seq_pattern *p = seq_pattern(t, sq);
            unsigned n = 0, step = 0, notes = 0, locks = 0;
            for (unsigned id = seq_first(t, sq); id != SEQ_NIL && n <= SEQ_EVENTS; id = seq_event(id)->next, ++n) {
                const struct seq_event *e = seq_event(id);
                unsigned s = e->step & 127U;
                if (id >= SEQ_EVENTS || seen[id]) { ++bad; break; }
                seen[id] = 1;
                if (s < step) ++bad;
                if (s != step || !n) notes = locks = 0;
                step = s;
                if (e->note >= 128) { ++locks; bad += notes != 0; }
                else { ++notes; bad += !e->velocity || seq_find(t, sq, s, e->note) != id; }
                bad += notes > SEQ_STEP_NOTES || locks > SEQ_STEP_LOCKS;
            }
            bad += n != p->count || !p->length || p->length > 128;
            used += n;
        }
    CHECK(bad == 0);
    CHECK(used + seq_free_events() + seq_undo_events() == SEQ_EVENTS);
}

static unsigned rng = 12345;
static unsigned rnd(unsigned n) { rng = rng * 1103515245U + 12345U; return (rng >> 8) % n; }
static const unsigned rates[] = {96, 64, 48, 32, 24, 16, 12, 8};
static unsigned add(unsigned t, unsigned step, unsigned note, unsigned gate)
{
    unsigned id = seq_note_add(t, seq_current(t), step, note, 100, gate);
    CHECK(id != SEQ_NIL);
    return id;
}
static void change(unsigned t, unsigned id, int nudge, int ratchet, int cond)
{ seq_note_change(t, seq_current(t), id, -1000, -1000, nudge, ratchet, cond); }

/* ---- Tests ---- */
static void test_gate_codes(void)
{
    CHECK(seq_gate_ticks(0) == 1 && seq_gate_ticks(1) == 1 && seq_gate_ticks(96) == 96);
    CHECK(seq_gate_ticks(97) == 108 && seq_gate_ticks(255) == 2004);
    CHECK(seq_gate_code(0) == 1 && seq_gate_code(96) == 96 && seq_gate_code(108) == 97 && seq_gate_code(5000) == 255);
    for (unsigned t = 1; t <= 2004; ++t) {
        unsigned got = seq_gate_ticks(seq_gate_code(t));
        CHECK(got + 6 >= t && got <= t + 6);
    }
    for (unsigned c = 1; c < 256; ++c) CHECK(seq_gate_code(seq_gate_ticks(c)) == c);
}

static void test_defaults(void)
{
    reset();
    static const char *const names[SEQ_TRACKS] = {"S-1 #1", "S-1 #2", "T-8 DRUMS", "T-8 BASS", "P-6 PADS",
        "P-6 GRAN", "FM-1", "SPARE", "TRACK 09", "TRACK 10", "TRACK 11", "TRACK 12", "TRACK 13",
        "TRACK 14", "TRACK 15", "TRACK 16"};
    static const unsigned channels[SEQ_TRACKS] = {1, 2, 10, 3, 11, 4, 5, 6, 7, 8, 9, 12, 13, 14, 15, 16};
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        const struct seq_track *k = seq_track(t);
        CHECK(!strcmp(k->name, names[t]) && k->channel + 1U == channels[t] && k->colour == t);
        CHECK(k->ports == (SEQ_PORT_DIN | SEQ_PORT_USB) && !k->lane_mutes);
        CHECK(((k->flags & SEQ_FLAG_DRUM) != 0) == (t == 2 || t == 4) && !(k->flags & SEQ_FLAG_MUTED));
        CHECK(k->pad_base == (t == 4 ? 48 : 36));
        for (unsigned s = 0; s < SEQ_SEQUENCES; ++s) {
            const struct seq_pattern *p = seq_pattern(t, s);
            CHECK(p->length == 16 && p->rate == 24 && !p->count && p->head == SEQ_NIL);
        }
        CHECK(seq_current(t) == 0 && seq_queued(t) == -1 && seq_position(t) == 0);
        CHECK(seq_scene_get(t, 3) == t);
    }
    CHECK(seq_free_events() == SEQ_EVENTS && !seq_running() && !seq_can_undo() && !seq_free());
    CHECK(seq_track(SEQ_TRACKS) == NULL && seq_event(SEQ_NIL) == NULL && seq_pattern(16, 0) == NULL);
    CHECK(seq_record_grid() == 24 && seq_record_strength() == 100 && seq_swing() == 0);
    CHECK(seq_clock_ports() == (SEQ_PORT_DIN | SEQ_PORT_USB) && seq_change() == SEQ_CHANGE_END);
    CHECK(seq_first(0, 16) == SEQ_NIL && seq_note_add(0, 0, 128, 1, 1, 1) == SEQ_NIL && seq_note_add(0, 0, 0, 128, 1, 1) == SEQ_NIL);
    seq_set_name(8, "LONG NAME OVER 12"); CHECK(!strcmp(seq_track(8)->name, "LONG NAME OV"));
    seq_set_name(8, "A\tB"); CHECK(!strcmp(seq_track(8)->name, "A_B"));
    seq_set_colour(8, 3); seq_set_arp(8, 200); seq_set_pad_base(8, 300);
    CHECK(seq_track(8)->colour == 3 && seq_track(8)->arp == 200 && seq_track(8)->pad_base == 127);
    uint32_t r = seq_revision(); seq_set_length(0, 0, 500); CHECK(seq_revision() != r && seq_pattern(0, 0)->length == 128);
    seq_set_length(0, 0, 0); CHECK(seq_pattern(0, 0)->length == 1);
    CHECK(seq_set_rate(0, 0, 25) == -1 && seq_set_rate(16, 0, 24) == -1 && seq_set_rate(0, 0, 8) == 0);
    r = seq_revision(); seq_transpose(99); CHECK(seq_revision() == r && seq_transposition() == 36);
}

static void test_timing(void)
{
    /* Every rate and several lengths: ons on the step grid, offs a gate later. */
    for (unsigned r = 0; r < 8; ++r)
        for (unsigned len = 1; len <= 128; len += len < 3 ? 1 : 41) {
            reset();
            CHECK(!seq_set_rate(0, 0, rates[r]));
            seq_set_length(0, 0, len);
            for (unsigned s = 0; s < len; ++s) add(0, s, s, 3);
            seq_start();
            CHECK(count == 1 && msgs[0].b[0] == 0xfa && msgs[0].ports == 3);
            unsigned steps = len * 2 + 3;
            for (unsigned k = 0; k < steps; ++k) {
                CHECK(seq_position(0) == k % len && seq_position_tick(0) == 0 && seq_loops(0) == k / len);
                run(rates[r]);
            }
            unsigned k = 0;
            for (unsigned i = 0; i < count; ++i)
                if (is_on(&msgs[i])) { CHECK(msgs[i].b[1] == k % len && msgs[i].tick == k * rates[r]); ++k; }
                else if (is_off(&msgs[i])) CHECK(msgs[i].tick == (k - 1) * rates[r] + 3);
            CHECK(k == steps);
            stop_clean();
            CHECK(msgs[count - 1].b[0] == 0xfc && seq_ticks() == 0);
        }
    /* Order inside a tick: note-offs, clock, note-ons. */
    reset();
    add(0, 0, 60, 24); add(0, 1, 62, 24);
    seq_start(); clear_log(); run(25);
    unsigned phase = 0, t24 = 0;
    for (unsigned i = 0; i < count; ++i)
        if (msgs[i].tick == 24) {
            unsigned p = is_off(&msgs[i]) ? 0 : msgs[i].n == 1 ? 1 : 2;
            CHECK(p >= phase); phase = p; ++t24;
        }
    CHECK(t24 == 3);
    unsigned before = count; seq_stop(); CHECK(count == before + 2);
    before = count; seq_stop(); CHECK(count == before);
    run(50); CHECK(count == before);
    /* Long gates. */
    reset();
    seq_set_length(0, 0, 128);
    add(0, 0, 60, 2004);
    seq_start(); run(2100);
    uint32_t off[4]; CHECK(off_ticks(60, off, 4) == 1 && off[0] == 2004);
    stop_clean();
    /* A new project while playing ends the run properly. */
    reset(); add(0, 0, 60, 96); seq_start(); run(3); seq_init(); CHECK(!seq_running() && msgs[count - 1].b[0] == 0xfc); stop_clean();
    /* Clock ports. */
    reset(); seq_set_clock_ports(SEQ_PORT_BLE); add(0, 0, 60, 6); seq_start(); run(48); seq_stop();
    unsigned rt = 0;
    for (unsigned i = 0; i < count; ++i) if (msgs[i].n == 1) { CHECK(msgs[i].ports == 4); ++rt; } else CHECK(msgs[i].ports == 3);
    CHECK(rt == 14);
    reset(); seq_set_clock_ports(0); add(0, 0, 60, 6); seq_start(); run(48); seq_stop();
    CHECK(count == 2);
    /* Rate change while running: positions stay locked to the grid. */
    reset();
    for (unsigned s = 0; s < 16; ++s) add(0, s, 40 + s, 2);
    seq_start(); run(48); CHECK(!seq_set_rate(0, 0, 12));
    CHECK(seq_position(0) == 4);
    run(24);
    EXPECT_ONS(44, 48); EXPECT_ONS(45, 60);
    seq_set_length(0, 0, 2); CHECK(seq_position(0) == 0);   /* 72 / 12 = step 6 of 2 */
    stop_clean();
}

static void test_editing(void)
{
    reset();
    for (unsigned n = 0; n < 16; ++n) add(0, 3, 40 + n, 12);
    CHECK(seq_note_add(0, 0, 3, 99, 100, 12) == SEQ_NIL && seq_step_notes(0, 0, 3) == 16);
    unsigned id = seq_note_add(0, 0, 3, 45, 7, 200);
    CHECK(id != SEQ_NIL && seq_step_notes(0, 0, 3) == 16 && seq_event(id)->velocity == 7);
    CHECK(seq_pattern(0, 0)->count == 16 && seq_find(0, 0, 3, 45) == id && seq_find(0, 0, 4, 45) == SEQ_NIL);
    add(0, 1, 30, 5); add(0, 9, 45, 5); add(0, 127, 45, 5);
    CHECK(seq_step_first(0, 0, 0) == SEQ_NIL && seq_event(seq_first(0, 0))->note == 30);
    uint32_t mask[4];
    seq_used(0, 0, -1, mask); CHECK(mask[0] == ((1U << 1) | (1U << 3) | (1U << 9)) && !mask[1] && mask[3] == 0x80000000U);
    seq_used(0, 0, 45, mask); CHECK(mask[0] == ((1U << 3) | (1U << 9)));
    seq_note_change(0, 0, id, 500, 9999, -100, 9, 999);
    CHECK(seq_event(id)->velocity == 127 && seq_gate_ticks(seq_event(id)->gate) == 2004);
    CHECK(seq_event_nudge(id) == -24 && seq_event_ratchet(id) == 4 && seq_event(id)->cond == SEQ_COND_LAST);
    seq_note_change(0, 0, id, -1000, -1000, 100, -1000, -1000);
    CHECK(seq_event_nudge(id) == 23 && seq_event_ratchet(id) == 4 && seq_event(id)->velocity == 127);
    seq_note_change(0, 0, id, 0, 0, -1000, 0, -5);
    CHECK(seq_event(id)->velocity == 1 && seq_gate_ticks(seq_event(id)->gate) == 1 && seq_event_ratchet(id) == 1 && !seq_event(id)->cond);
    unsigned lock = seq_lock_set(0, 0, 3, 5, 200, 99, 0);
    CHECK(lock != SEQ_NIL && seq_event(lock)->velocity == 127 && seq_event_nudge(lock) == 23);
    CHECK(seq_step_first(0, 0, 3) == lock && seq_step_locks(0, 0, 3) == 1 && seq_lock_get(0, 0, 3, 5) == 127);
    CHECK(seq_lock_get(0, 0, 3, 6) == -1 && seq_lock_set(0, 0, 3, 40, 1, 0, 0) == SEQ_NIL);
    seq_note_change(0, 0, lock, 3, 3, 3, 3, 3); CHECK(seq_event(lock)->velocity == 127);
    CHECK(seq_lock_set(0, 0, 3, 5, 9, 23, 0) == lock && seq_lock_get(0, 0, 3, 5) == 9);
    CHECK(seq_lock_set(0, 0, 3, 5, 8, 2, 0) != lock && seq_step_locks(0, 0, 3) == 2 && seq_lock_get(0, 0, 3, 5) == 8);
    CHECK(seq_lock_set(0, 0, 3, 5, 77, 7, 1) != SEQ_NIL && seq_step_locks(0, 0, 3) == 1 && seq_lock_get(0, 0, 3, 5) == 77);
    for (unsigned s = 0; s < SEQ_SLOTS; ++s) for (unsigned o = 0; o < 2; ++o) (void)seq_lock_set(0, 0, 3, s, 1, o, 0);
    CHECK(seq_step_locks(0, 0, 3) == SEQ_STEP_LOCKS);
    CHECK(seq_step_notes(0, 0, 3) == 16);
    audit();
    seq_remove(0, 0, seq_find(0, 0, 9, 45)); CHECK(seq_step_first(0, 0, 9) == SEQ_NIL);
    seq_remove(0, 0, SEQ_NIL); seq_remove(0, 0, 9000);
    seq_lane_clear(0, 0, 45); CHECK(seq_step_notes(0, 0, 127) == 0 && seq_step_notes(0, 0, 3) == 15);
    seq_lock_clear(0, 0, 5); CHECK(seq_lock_get(0, 0, 3, 5) == -1);
    seq_step_clear(0, 0, 3); CHECK(seq_step_first(0, 0, 3) == SEQ_NIL && seq_pattern(0, 0)->count == 1);
    seq_pattern_clear(0, 0); CHECK(seq_first(0, 0) == SEQ_NIL && seq_free_events() + seq_undo_events() == SEQ_EVENTS);
    audit();
}

static void test_swing_nudge(void)
{
    static const unsigned off[] = {0, 2, 4, 6, 8, 12}, percent[] = {50, 54, 58, 62, 66, 75};
    for (unsigned w = 0; w < SEQ_SWINGS; ++w) {
        reset();
        seq_set_swing(w); CHECK(seq_swing() == w && seq_swing_percent(w) == percent[w]);
        CHECK(!seq_set_rate(1, 0, 48) && !seq_set_rate(2, 0, 16));
        for (unsigned t = 0; t < 3; ++t) { seq_set_channel(t, t); for (unsigned s = 0; s < 16; ++s) add(t, s, 60, 1); }
        seq_start(); run(48 * 16);
        unsigned k[3] = {0}, rate[3] = {24, 48, 16};
        for (unsigned i = 0; i < count; ++i)
            if (is_on(&msgs[i])) {
                unsigned t = msgs[i].b[0] & 15, late = (k[t] & 1) ? (t == 0 ? off[w] : t == 1 ? 2 * off[w] : 0) : 0;
                CHECK(msgs[i].tick == k[t] * rate[t] + late); ++k[t];
            }
        CHECK(k[0] == 32 && k[1] == 16 && k[2] == 48);
        stop_clean();
    }
    /* Swing changed at random while playing: every step still sounds once. */
    reset();
    for (unsigned s = 0; s < 16; ++s) add(0, s, 60 + s % 2, 1);
    seq_start();
    for (unsigned t = 0; t < 24 * 400; ++t) { if (!rnd(7)) seq_set_swing(rnd(SEQ_SWINGS)); tick1(); }
    unsigned k = 0;
    for (unsigned i = 0; i < count; ++i)
        if (is_on(&msgs[i])) { CHECK(msgs[i].tick / 24 == k && msgs[i].tick % 24 <= 12 && msgs[i].b[1] == 60 + k % 2); ++k; }
    CHECK(k == 400);
    stop_clean();
    /* Nudge: late, early in the previous step, early on step 0 (tick 0 at the
     * start, afterwards at the end of the previous pass). */
    reset();
    seq_set_length(0, 0, 4);
    change(0, add(0, 0, 60, 2), -5, -1000, -1000);
    change(0, add(0, 1, 61, 2), 7, -1000, -1000);
    change(0, add(0, 2, 62, 2), -24, -1000, -1000);
    seq_start(); run(96 * 3);
    EXPECT_ONS(60, 0, 91, 187, 283); EXPECT_ONS(61, 31, 127, 223); EXPECT_ONS(62, 24, 120, 216);
    stop_clean();
    /* Clamped to the window of the step before and its own. */
    reset();
    CHECK(!seq_set_rate(0, 0, 8)); seq_set_length(0, 0, 4);
    change(0, add(0, 1, 61, 1), -20, -1000, -1000);
    change(0, add(0, 2, 62, 1), 20, -1000, -1000);
    seq_start(); run(64);
    EXPECT_ONS(61, 0, 32); EXPECT_ONS(62, 23, 55);
    stop_clean();
    /* One-step pattern with an early note: once per pass. */
    reset(); seq_set_length(0, 0, 1);
    change(0, add(0, 0, 60, 2), -3, -1000, -1000);
    seq_start(); run(96);
    EXPECT_ONS(60, 0, 21, 45, 69, 93);
    stop_clean();
}

static void test_ratchet(void)
{
    reset();
    change(0, add(0, 1, 60, 96), -1000, 4, -1000);
    seq_start(); run(96);
    EXPECT_ONS(60, 24, 30, 36, 42);
    uint32_t o[8]; CHECK(off_ticks(60, o, 8) == 4);
    for (unsigned i = 0; i < 4; ++i) CHECK(o[i] == 24 + i * 6 + 5);
    stop_clean();
    reset(); CHECK(!seq_set_rate(0, 0, 8));
    change(0, add(0, 0, 60, 1), -1000, 3, -1000);
    seq_start(); run(16); EXPECT_ONS(60, 0, 2, 4); stop_clean();
    reset(); CHECK(!seq_set_rate(0, 0, 96));
    change(0, add(0, 0, 60, 4), -1000, 2, -1000);
    seq_start(); run(96); EXPECT_ONS(60, 0, 48);
    CHECK(off_ticks(60, o, 8) == 2 && o[0] == 4 && o[1] == 52); stop_clean();
    /* Muting stops the remaining hits; so do stop and release. */
    for (unsigned how = 0; how < 3; ++how) {
        reset();
        change(0, add(0, 0, 60, 96), -1000, 4, -1000);
        seq_start(); run(7);
        if (how == 0) seq_mute(0, 1); else if (how == 1) seq_release_track(0); else seq_stop();
        CHECK(seq_sounding() == 0);
        run(60); CHECK(ons_of(60) == 2);
        stop_clean();
    }
}

static void test_voices(void)
{
    reset();
    seq_set_channel(1, 0);
    add(0, 0, 60, 48); add(1, 0, 60, 48); add(1, 1, 60, 48);
    seq_start(); run(100); CHECK(ons == 6 && offs == 6); stop_clean();    /* two ports */
    /* More notes than voices: the ones closest to their end go first. */
    reset();
    for (unsigned t = 0; t < 8; ++t) {
        seq_set_channel(t, t);
        for (unsigned n = 0; n < 16; ++n) add(t, 0, 40 + n, t == 0 ? 200 : 1500);
    }
    seq_start(); run(1);
    CHECK(seq_sounding() == SEQ_VOICES && seq_track_sounding(0) == 0);
    stop_clean();
    /* Settings changes end sounding notes where they started. */
    for (unsigned how = 0; how < 2; ++how) {
        reset(); add(0, 0, 60, 96); seq_start(); run(3); clear_log();
        if (how) seq_set_ports(0, SEQ_PORT_DIN); else seq_set_channel(0, 9);
        CHECK(count == 1 && is_off(&msgs[0]) && msgs[0].b[0] == 0x80 && msgs[0].ports == 3);
        stop_clean();
    }
    reset(); seq_set_ports(0, 0); add(0, 0, 60, 6); seq_start(); run(30); CHECK(!ons); stop_clean();
}

static void test_transpose(void)
{
    reset();
    for (unsigned t = 0; t < 4; ++t) seq_set_channel(t, t);
    seq_set_transposed(1, 0); CHECK(seq_track(1)->flags & SEQ_FLAG_NO_TRANSPOSE);
    for (unsigned t = 0; t < 4; ++t) add(t, 0, 125, 6);
    add(3, 0, 2, 6);
    seq_transpose(7); seq_start(); run(1);
    CHECK(on_ticks(0, 120, NULL, 0) == 1);          /* 132 folds to 120 */
    CHECK(on_ticks(1, 125, NULL, 0) == 1 && on_ticks(2, 125, NULL, 0) == 1);    /* off, drum */
    CHECK(on_ticks(3, 9, NULL, 0) == 1);
    seq_transpose(-36); run_to(16 * 24);
    CHECK(on_ticks(0, 89, NULL, 0) == 1 && on_ticks(3, 2, NULL, 0) == 1);    /* 2 - 36 folds back to 2 */
    stop_clean();
}

static void test_mute(void)
{
    static const unsigned grid[] = {1, 24, 96, 384};
    for (unsigned q = 0; q < 4; ++q) {
        reset();
        seq_set_mute_quantise(q); CHECK(seq_mute_quantise() == q);
        for (unsigned s = 0; s < 16; ++s) add(0, s, 60, 96);
        seq_start(); run(30);
        seq_mute(0, 1);
        CHECK(seq_mute_pending(0) == (q != 0) && seq_muted(0) == (q == 0));
        run_to((30 + grid[q] - 1) / grid[q] * grid[q] + 2);
        CHECK(seq_muted(0) && !seq_mute_pending(0) && !held_total());
        uint32_t t = seq_ticks(); clear_log(); run(48); CHECK(!ons_of(-1) || !held_total());
        seq_mute(0, 0); clear_log(); run_to(t + 48 + 400);
        uint32_t first[1]; CHECK(on_ticks(-1, -1, first, 1) && first[0] % 24 == 0 && !seq_muted(0));
        stop_clean();
    }
    reset(); seq_set_mute_quantise(SEQ_MUTE_BAR); seq_start(); run(5);
    seq_mute(2, 1); seq_mute(3, 1); seq_mute(3, 0); CHECK(seq_mute_pending(2) && !seq_mute_pending(3));
    seq_stop(); CHECK(seq_muted(2) && !seq_muted(3) && !seq_mute_pending(2));
    seq_set_mute_quantise(77); CHECK(seq_mute_quantise() == SEQ_MUTE_INSTANT);
    /* Lane mutes. */
    reset();
    add(2, 0, 36, 96); add(2, 0, 38, 96); add(2, 4, 36, 6); add(2, 4, 38, 6);
    seq_start(); run(3); seq_lane_mute(2, 2, 1);
    CHECK(seq_lane_muted(2, 2) && !seq_lane_muted(2, 0) && seq_track_sounding(2) == 1);
    run(100); CHECK(ons_of(36) == 2 && ons_of(38) == 1);
    seq_set_drum(2, 0); clear_log(); run_to(16 * 24); CHECK(ons_of(38) == 1);
    add(2, 0, 38, 96); run_to(16 * 24 + 3); seq_set_drum(2, 1); CHECK(seq_track_sounding(2) == 1);
    stop_clean();
}

static unsigned controls_are(const struct ctl *want, unsigned n)
{
    if (ncontrols != n) return 0;
    for (unsigned i = 0; i < n; ++i)
        if (ctls[i].tick != want[i].tick || ctls[i].slot != want[i].slot || ctls[i].value != want[i].value) return 0;
    return 1;
}
static void test_locks(void)
{
    reset();
    seq_set_length(0, 0, 4);
    add(0, 1, 60, 6);
    (void)seq_lock_set(0, 0, 1, 3, 90, 0, 1);
    (void)seq_lock_set(0, 0, 2, 3, 91, 0, 1);
    (void)seq_lock_set(0, 0, 1, 36, 10, 5, 0);
    seq_start(); run(96);
    const struct ctl a[] = {{24, 0, 3, 90}, {29, 0, 36, 10}, {48, 0, 3, 91}, {72, 0, 3, -1}};
    CHECK(controls_are(a, 4));
    seq_stop(); CHECK(ncontrols == 4);
    /* Before the notes of the same tick. */
    reset();
    add(0, 0, 60, 6); (void)seq_lock_set(1, 0, 0, 0, 1, 0, 1);
    seq_start(); clear_log(); unsigned before = 0; run(1);
    CHECK(ncontrols == 1); (void)before;
    seq_stop();                                     /* pending revert is sent */
    CHECK(ncontrols == 2 && ctls[1].value == -1);
    /* A REVERT lock swings with its step, a recorded one does not. */
    reset(); seq_set_swing(5);
    (void)seq_lock_set(0, 0, 1, 1, 5, 0, 1); (void)seq_lock_set(0, 0, 1, 2, 6, 0, 0);
    seq_start(); run(60);
    const struct ctl b[] = {{24, 0, 2, 6}, {36, 0, 1, 5}, {48, 0, 1, -1}};
    CHECK(controls_are(b, 3));
    stop_clean();
    /* A HOLD lock takes over from a pending revert. */
    reset();
    (void)seq_lock_set(0, 0, 0, 1, 5, 0, 1); (void)seq_lock_set(0, 0, 1, 1, 6, 0, 0);
    seq_start(); run(96); CHECK(ncontrols == 2); seq_stop(); CHECK(ncontrols == 2);
    /* Locks also run without a control callback. */
    static const struct seq_out quiet = {midi, NULL};
    reset(); (void)seq_lock_set(0, 0, 0, 1, 5, 0, 1); seq_set_out(&quiet); seq_start(); run(60); seq_stop();
    seq_set_out(&out);
}

static unsigned passes_with(unsigned cond, unsigned passes, int fill_on)
{
    reset();
    seq_set_length(0, 0, 1);
    change(0, add(0, 0, 60, 2), -1000, -1000, (int)cond);
    seq_fill(fill_on); seq_start();
    unsigned mask = 0;
    for (unsigned p = 0; p < passes; ++p) { unsigned n = ons; run(24); mask |= (unsigned)(ons != n) << p; }
    stop_clean(); seq_fill(0);
    return mask;
}
static void test_conditions(void)
{
    CHECK(passes_with(SEQ_COND_ALWAYS, 8, 0) == 0xff && passes_with(0, 32, 0) == 0);
    CHECK(passes_with(SEQ_COND_FILL, 8, 0) == 0 && passes_with(SEQ_COND_FILL, 8, 1) == 0xff);
    CHECK(passes_with(SEQ_COND_NOT_FILL, 8, 0) == 0xff && passes_with(SEQ_COND_NOT_FILL, 8, 1) == 0);
    CHECK(passes_with(SEQ_COND_FIRST, 8, 0) == 1 && passes_with(SEQ_COND_NOT_FIRST, 8, 0) == 0xfe);
    static const unsigned of[] = {2, 2, 3, 3, 3, 4, 4, 4, 4, 8, 8}, nth[] = {1, 2, 1, 2, 3, 1, 2, 3, 4, 1, 8};
    for (unsigned c = 0; c < 11; ++c) {
        unsigned want = 0;
        for (unsigned p = 0; p < 24; ++p) want |= (unsigned)(p % of[c] == nth[c] - 1) << p;
        CHECK(passes_with(SEQ_COND_1_2 + c, 24, 0) == want);
    }
    /* Chance: the rate is right and the seed decides. */
    for (unsigned chance = 10; chance < 100; chance += 40) {
        reset(); seq_set_length(0, 0, 1); change(0, add(0, 0, 60, 2), -1000, -1000, (int)chance);
        seq_start(); run(24 * 2000);
        unsigned heard = ons / 2; CHECK(heard > 20 * chance - 120 && heard < 20 * chance + 120);
        stop_clean();
    }
    uint32_t a[64], b[64]; unsigned na = 0, nb;
    for (unsigned round = 0; round < 2; ++round) {
        reset(); seq_seed(42); seq_set_length(0, 0, 1); change(0, add(0, 0, 60, 2), -1000, -1000, 50);
        seq_start(); run(24 * 64);
        if (!round) na = on_ticks(-1, 60, a, 64);
        else { nb = on_ticks(-1, 60, b, 64); CHECK(na == nb && !memcmp(a, b, na * sizeof *a)); }
        stop_clean();
    }
    /* PRE follows the last conditional note of the track. */
    reset(); seq_set_length(0, 0, 4);
    change(0, add(0, 0, 60, 2), -1000, -1000, SEQ_COND_1_2);
    change(0, add(0, 1, 61, 2), -1000, -1000, SEQ_COND_PRE);
    add(0, 2, 63, 2);
    change(0, add(0, 3, 62, 2), -1000, -1000, SEQ_COND_NOT_PRE);
    seq_start(); run(96 * 4);
    EXPECT_ONS(60, 0, 192); EXPECT_ONS(61, 24, 216); EXPECT_ONS(62, 168, 360);
    stop_clean();
    /* A muted track keeps judging its conditions. */
    reset(); seq_set_length(0, 0, 2);
    change(0, add(0, 0, 60, 2), -1000, -1000, SEQ_COND_1_2);
    change(0, add(0, 1, 61, 2), -1000, -1000, SEQ_COND_PRE);
    seq_start(); seq_mute(0, 1); run(10); seq_mute(0, 0); run(30);
    EXPECT_ONS(61, 24);
    stop_clean();
    /* The early step 0 of the next pass counts as that pass. */
    reset(); seq_set_length(0, 0, 2);
    change(0, add(0, 0, 60, 2), -2, -1000, SEQ_COND_2_2);
    seq_start(); run(48 * 6); EXPECT_ONS(60, 46, 142, 238);
    stop_clean();
}

static void test_record(void)
{
    reset();
    CHECK(seq_record_on(0, 60, 100) == SEQ_NIL);        /* stopped */
    seq_start();
    CHECK(seq_record_on(16, 60, 100) == SEQ_NIL && seq_record_on(0, 128, 100) == SEQ_NIL);
    run(20);                                            /* quantised ahead to step 1 */
    unsigned id = seq_record_on(0, 60, 90);
    CHECK(id != SEQ_NIL && (seq_event(id)->step & 127) == 1 && (seq_event(id)->step & 128) && seq_event_nudge(id) == 0);
    run(30); seq_record_off(0, 60);
    CHECK(seq_gate_ticks(seq_event(id)->gate) == 30 && !(seq_event(id)->step & 128));
    CHECK(!ons_of(60));                                 /* not heard twice */
    run_to(384 + 30); EXPECT_ONS(60, 408);
    /* Behind the playhead: no FRESH, heard next pass. Minimum length. */
    run_to(384 + 2 * 24 + 5);
    id = seq_record_on(0, 62, 90);
    CHECK((seq_event(id)->step & 127) == 2 && !(seq_event(id)->step & 128));
    seq_record_off(0, 62); CHECK(seq_gate_ticks(seq_event(id)->gate) == 12);
    /* Same note twice in one step replaces. */
    CHECK(seq_record_on(0, 62, 40) == id && seq_step_notes(0, 0, 2) == 1 && seq_event(id)->velocity == 40);
    seq_record_off(0, 62);
    stop_clean();
    /* Around the end of the pattern. */
    reset(); seq_start(); run(382);
    id = seq_record_on(0, 60, 90);
    CHECK((seq_event(id)->step & 127) == 0 && (seq_event(id)->step & 128) && seq_event_nudge(id) == 0);
    run(40); seq_record_off(0, 60);
    CHECK(seq_gate_ticks(seq_event(id)->gate) == 40);
    run_to(384 * 2 + 1); EXPECT_ONS(60, 768);
    stop_clean();
    /* As played, partial strength, swung grid, coarse grid. */
    reset(); seq_set_record_grid(0, 100); seq_start(); run(31);
    id = seq_record_on(0, 60, 90); CHECK((seq_event(id)->step & 127) == 1 && seq_event_nudge(id) == 7);
    stop_clean();
    reset(); seq_set_record_grid(24, 50); seq_start(); run(34);
    id = seq_record_on(0, 60, 90); CHECK((seq_event(id)->step & 127) == 1 && seq_event_nudge(id) == 5);
    stop_clean();
    reset(); seq_set_swing(5); seq_set_record_grid(24, 100); seq_start(); run(33);
    id = seq_record_on(0, 60, 90); CHECK((seq_event(id)->step & 127) == 1 && seq_event_nudge(id) == 0);
    run(10); seq_record_off(0, 60); run(90); run_to(384 + 40); EXPECT_ONS(60, 420);
    stop_clean();
    reset(); seq_set_record_grid(48, 100); seq_start(); run(61);
    id = seq_record_on(0, 60, 90); CHECK((seq_event(id)->step & 127) == 2 && seq_event_nudge(id) == 0);
    stop_clean();
    seq_set_record_grid(10, 500); CHECK(seq_record_grid() == 0 && seq_record_strength() == 100);
    /* Every time of every rate lands on the nearest representable tick. */
    for (unsigned r = 0; r < 8; ++r)
        for (unsigned at = 0; at < 3 * rates[r]; ++at) {
            reset(); seq_set_record_grid(0, 0); CHECK(!seq_set_rate(0, 0, rates[r])); seq_set_length(0, 0, 3);
            seq_start(); run(at);
            id = seq_record_on(0, 60, 90);
            int time = (int)((seq_event(id)->step & 127) * rates[r]) + seq_event_nudge(id), span = 3 * (int)rates[r];
            int d = (time - (int)at + span) % span; if (d > span / 2) d = span - d;
            CHECK(rates[r] <= 48 ? d == 0 : d <= (int)(rates[r] - 47));
            seq_stop();
        }
    /* Stop closes held notes; a removed note is left alone. */
    reset(); seq_start(); run(1);
    id = seq_record_on(0, 60, 90); run(50); seq_stop();
    CHECK(seq_gate_ticks(seq_event(id)->gate) == 50);
    reset(); seq_start(); run(1);
    (void)seq_record_on(0, 60, 90); seq_pattern_clear(0, 0); seq_record_off(0, 60); stop_clean();
    audit();
}

static void test_record_control(void)
{
    reset();
    seq_record_control(0, 1, 5); CHECK(!seq_pattern(0, 0)->count);
    seq_start(); run(2);
    seq_record_control(0, 1, 10); seq_record_control(0, 1, 10);
    CHECK(seq_pattern(0, 0)->count == 1);
    run(2); seq_record_control(0, 1, 11);
    CHECK(seq_pattern(0, 0)->count == 1 && seq_lock_get(0, 0, 0, 1) == 11);
    CHECK(!ncontrols);                                  /* what was just played is not sent back */
    run(8); seq_record_control(0, 1, 12);
    CHECK(seq_pattern(0, 0)->count == 2);
    tick1(); seq_record_control_end(0, 1);
    run_to(384 + 20); CHECK(ncontrols == 2 && ctls[0].value == 11 && ctls[1].value == 12);
    /* A second movement replaces what the playhead passes. */
    run_to(2 * 384 - 1);
    clear_log();
    for (unsigned i = 0; i < 48; ++i) { if (i % 12 == 0) seq_record_control(0, 1, 40 + i); tick1(); }
    CHECK(seq_lock_get(0, 0, 0, 1) == 40 && seq_pattern(0, 0)->count == 4 && !ncontrols);
    /* It ends by itself after a beat. */
    run(200);
    clear_log(); run_to(3 * 384 + 47); CHECK(ncontrols == 4);
    /* A movement over old locks removes them, also reverting ones. */
    seq_stop(); seq_pattern_clear(0, 0);
    (void)seq_lock_set(0, 0, 1, 1, 100, 3, 1); (void)seq_lock_set(0, 0, 2, 2, 100, 0, 0);
    clear_log(); seq_start(); seq_record_control(0, 1, 7); run(70);
    CHECK(seq_lock_get(0, 0, 1, 1) == -1 && seq_lock_get(0, 0, 2, 2) == 100 && ncontrols == 1);
    for (unsigned s = 0; s < 40; ++s) seq_record_control(0, s, s);  /* more than tracked at once */
    run(400);
    stop_clean(); audit();
}

static void test_erase(void)
{
    reset();
    for (unsigned s = 0; s < 16; ++s) { add(0, s, 60, 2); add(0, s, 61, 2); (void)seq_lock_set(0, 0, s, 0, s, 0, 0); }
    change(0, seq_find(0, 0, 8, 60), -4, -1000, -1000);
    seq_start(); run(5 * 24);
    seq_erase(0, 60, 1); run(5 * 24); seq_erase(0, 60, 0);
    for (unsigned s = 0; s < 16; ++s) {
        CHECK((seq_find(0, 0, s, 60) == SEQ_NIL) == (s >= 5 && s < 10));
        CHECK(seq_find(0, 0, s, 61) != SEQ_NIL);
    }
    CHECK(ons_of(60) == 5 && ons_of(61) == 10);          /* erased ones did not sound */
    audit();
    seq_erase(0, -1, 1); run(384);
    CHECK(seq_pattern(0, 0)->count == 16 && ncontrols > 20);
    seq_erase(0, -1, 0);
    add(0, 0, 70, 2); run(400); CHECK(seq_find(0, 0, 0, 70) != SEQ_NIL);
    stop_clean(); audit();
}

/* Sequence s of track t plays note 20 + s on step 0 (channel t). */
static void make_sequences(unsigned tracks, const unsigned *length, unsigned n)
{
    for (unsigned t = 0; t < tracks; ++t) {
        seq_set_channel(t, t);
        for (unsigned s = 0; s < n; ++s) {
            seq_set_length(t, s, length[s]);
            CHECK(seq_note_add(t, s, 0, 20 + s, 100, 2) != SEQ_NIL);
        }
    }
}
static void test_change(void)
{
    static const unsigned length[] = {16, 8, 24, 16};
    /* Select while stopped. */
    reset(); make_sequences(2, length, 4);
    seq_select(1, 2); CHECK(seq_current(0) == 2 && seq_current(1) == 2 && seq_queued(0) == -1);
    seq_select(0, 16); CHECK(seq_current(0) == 2);
    /* END, BAR, NOW. */
    for (unsigned mode = 0; mode < SEQ_CHANGE_MODES; ++mode) {
        reset(); make_sequences(2, length, 4); seq_set_change(mode);
        seq_select(0, 2);                               /* 24 steps: 576 ticks */
        seq_start(); run(30);
        seq_select(0, 1); CHECK(seq_queued(0) == 1 && seq_queued(1) == 1 && seq_current(0) == 2);
        unsigned at = mode == SEQ_CHANGE_NOW ? 48 : mode == SEQ_CHANGE_BAR ? 384 : 576;
        run_to(at - 1); CHECK(seq_current(0) == 2 && !ons_of(21));
        run(1); CHECK(seq_current(0) == 1 && seq_queued(0) == -1);
        if (mode == SEQ_CHANGE_NOW) {
            CHECK(seq_position(0) == 2 && !ons_of(21));     /* same place in the bar */
            run_to(192); EXPECT_ONS(21, 192, 192);
        } else {
            CHECK(seq_position(0) == 0 && seq_loops(0) == 0);
            EXPECT_ONS(21, at, at);                         /* step 0 on that very tick, two tracks */
        }
        stop_clean();
    }
    /* Asking for the current one cancels. */
    reset(); make_sequences(1, length, 4); seq_start(); run(3);
    seq_select(0, 1); seq_select(0, 0); CHECK(seq_queued(0) == -1); run(800); CHECK(!ons_of(21)); stop_clean();
    /* A queued change applies at stop. */
    reset(); seq_start(); seq_select(0, 3); seq_stop(); CHECK(seq_current(0) == 3 && seq_queued(0) == -1);
    /* FREE: each track on its own, END is its own pattern end. */
    reset(); make_sequences(2, length, 4); seq_set_free(1); CHECK(seq_free());
    seq_select(1, 1); seq_start(); run(2);
    seq_select(0, 3); seq_select(1, 2);
    CHECK(seq_queued(0) == 3 && seq_queued(1) == 2);
    run_to(192); CHECK(seq_current(1) == 2 && seq_current(0) == 0);
    run_to(384); CHECK(seq_current(0) == 3);
    EXPECT_ONS(22, 192); EXPECT_ONS(23, 384);
    seq_set_free(0); CHECK(seq_current(1) == 3); run_to(770); stop_clean();
    /* The old pattern's notes finish their gate. */
    reset(); (void)seq_note_add(0, 0, 14, 60, 100, 96); seq_start(); seq_select(0, 1); run_to(500);
    uint32_t o[2]; CHECK(off_ticks(60, o, 2) == 1 && o[0] == 336 + 96); stop_clean();
    /* Its early step 0 is not played when the change takes over. */
    reset(); change(0, add(0, 0, 60, 2), -3, -1000, -1000);
    seq_start(); seq_select(0, 1); run_to(900); EXPECT_ONS(60, 0); stop_clean();
    reset(); change(0, add(0, 0, 60, 2), -3, -1000, -1000);
    seq_start(); run_to(400); seq_select(0, 1); run_to(900); EXPECT_ONS(60, 0, 381); stop_clean();
    for (unsigned mode = 0; mode < 2; ++mode) {
        reset(); seq_set_change(mode); unsigned step = mode ? 0 : 2;
        change(0, add(0, step, 60, 2), -3, -1000, -1000);
        seq_start(); run(5); seq_select(0, 1); run_to(900);
        CHECK(ons_of(60) == (mode ? 1u : 0u)); stop_clean();    /* BAR: only the first pass */
    }
    /* LINKED END is the longest pattern that has content; none = one bar. */
    reset(); seq_set_length(3, 0, 64); seq_set_length(0, 0, 4); add(0, 0, 60, 2); add(1, 0, 61, 2); seq_set_length(1, 0, 12);
    seq_start(); seq_select(0, 1); run_to(287); CHECK(seq_current(0) == 0); run(1); CHECK(seq_current(0) == 1);
    stop_clean();
    reset(); seq_set_length(0, 0, 3); seq_start(); run(1); seq_select(0, 1);
    run_to(383); CHECK(seq_current(0) == 0); run(1); CHECK(seq_current(0) == 1); stop_clean();
    /* Chains, both directions; LINKED and FREE. */
    for (unsigned free = 0; free < 2; ++free) {
        static const unsigned four[] = {4, 4, 4, 4};
        reset(); make_sequences(2, four, 4); seq_set_free((int)free);
        unsigned first = 9, last = 9;
        CHECK(!seq_chained(0, &first, &last));
        seq_chain(0, 1, 3); CHECK(seq_chained(0, &first, &last) && first == 1 && last == 3 && seq_current(0) == 1);
        CHECK(seq_current(1) == (free ? 0u : 1u));
        seq_start(); run(96 * 7);
        uint32_t t[16];
        CHECK(on_ticks(0, 21, t, 16) == 3 && t[1] == 288 && on_ticks(0, 22, t, 16) == 2 && t[0] == 96);
        CHECK(on_ticks(0, 23, t, 16) == 2 && t[0] == 192);
        stop_clean();
        reset(); make_sequences(2, four, 4); seq_set_free((int)free);
        seq_start(); run(5); seq_chain(0, 3, 2); run_to(96 * 4 - 1);
        CHECK(on_ticks(0, 23, t, 16) == 2 && t[0] == 96 && t[1] == 288);
        CHECK(on_ticks(0, 22, t, 16) == 1 && t[0] == 192);
        seq_select(0, 0); CHECK(!seq_chained(0, NULL, NULL));
        stop_clean();
    }
    reset(); add(0, 0, 60, 2); seq_chain(0, 0, 0); seq_start(); run(800); CHECK(ons_of(60) == 3); stop_clean();
}

static void test_song(void)
{
    static const unsigned four[] = {4, 4, 4, 4};
    reset(); make_sequences(2, four, 4);
    CHECK(seq_song_length() == 0 && seq_song_entry(0) == NULL);
    CHECK(!seq_song_insert(0, 1, 2) && !seq_song_insert(9, 3, 500) && !seq_song_insert(1, 2, 0));
    CHECK(seq_song_length() == 3 && seq_song_entry(1)->scene == 2 && seq_song_entry(1)->repeats == 1);
    CHECK(seq_song_entry(2)->repeats == 99);
    seq_song_change(2, 3, 1); seq_song_mode(1); CHECK(seq_song_on());
    seq_start(); run_to(96 * 4 - 1);
    CHECK(seq_running() && seq_song_position() == 2);
    run(1);
    CHECK(!seq_running() && !held_total() && seq_song_position() == 0);
    uint32_t t[16];
    CHECK(on_ticks(0, 21, t, 16) == 2 && t[0] == 0 && t[1] == 96);
    CHECK(on_ticks(0, 22, t, 16) == 1 && t[0] == 192 && on_ticks(0, 23, t, 16) == 1 && t[0] == 288);
    clean();
    /* Looped, with seek while stopped and while playing. */
    clear_log(); seq_song_loop(1); CHECK(seq_song_looped());
    seq_song_seek(2); CHECK(seq_song_position() == 2);
    seq_start(); run_to(96 + 10);
    CHECK(on_ticks(0, 23, t, 16) == 1 && on_ticks(0, 21, t, 16) == 1 && t[0] == 96);
    seq_song_seek(1); CHECK(seq_song_position() == 0);
    run_to(192); CHECK(seq_song_position() == 1 && on_ticks(0, 22, t, 16) == 1 && t[0] == 192);
    seq_stop(); CHECK(seq_song_position() == 1);
    /* Remove and insert keep pointing at the same entry. */
    seq_song_seek(2); CHECK(!seq_song_insert(0, 0, 1) && seq_song_position() == 3);
    seq_song_remove(0); CHECK(seq_song_position() == 2);
    seq_song_remove(2); CHECK(seq_song_position() == 0);
    /* Selecting by hand leaves the song. */
    seq_start(); run(3); seq_select(0, 0); CHECK(!seq_song_on()); run(200); stop_clean();
    /* Song mode switched on while playing enters at the next pass. */
    seq_start(); clear_log(); run(3); seq_song_mode(1); run_to(96);
    CHECK(seq_current(0) == 1); stop_clean();
    while (seq_song_length()) seq_song_remove(0);
    for (unsigned i = 0; i < SEQ_SONG; ++i) CHECK(!seq_song_insert(i, i, 1));
    CHECK(seq_song_insert(0, 0, 1) == -1 && seq_song_entry(63)->scene == 15);
    /* An empty song plays normally. */
    reset(); add(0, 0, 60, 2); seq_song_mode(1); seq_start(); run(400); CHECK(seq_running() && ons_of(60) == 2); stop_clean();
    /* FREE: scenes. */
    reset(); make_sequences(2, four, 4); seq_set_free(1);
    seq_select(0, 1); seq_select(1, 2); seq_scene_store(5);
    CHECK(seq_scene_get(5, 0) == 1 && seq_scene_get(5, 1) == 2);
    seq_scene_set(6, 0, 3); CHECK(seq_scene_get(6, 0) == 3 && seq_scene_get(6, 1) == 6);
    seq_scene_set(6, 1, 0);
    CHECK(!seq_song_insert(0, 5, 1) && !seq_song_insert(1, 6, 1)); seq_song_mode(1);
    seq_start(); run_to(150);
    CHECK(on_ticks(0, 21, t, 16) == 1 && on_ticks(1, 22, t, 16) == 1 && on_ticks(0, 23, t, 16) == 1 && on_ticks(1, 20, t, 16) == 1);
    run_to(500); stop_clean();
}

static void test_beat_repeat(void)
{
    reset();
    for (unsigned s = 0; s < 16; ++s) add(0, s, 40 + s, 2);
    seq_beat_repeat(2); CHECK(!seq_beat_repeating());
    seq_start(); run(5 * 24);
    seq_beat_repeat(2); CHECK(seq_beat_repeating() == 2);
    clear_log(); run(6 * 24);
    unsigned k = 0;
    for (unsigned i = 0; i < count; ++i)
        if (is_on(&msgs[i])) { CHECK(msgs[i].b[1] == 43 + k % 2 && msgs[i].tick == (5 + k) * 24); ++k; }
    CHECK(k == 6 && seq_position(0) == 11);             /* the real position ran on */
    seq_beat_repeat(0); clear_log(); run(24);
    EXPECT_ONS(51, 264);
    /* Switched on inside a step, the rhythm stays on the grid; also before the first loop is full. */
    run(7); seq_beat_repeat(1); clear_log(); run_to(384);
    for (unsigned i = 0; i < count; ++i) if (is_on(&msgs[i])) CHECK(msgs[i].tick % 24 == 0 && msgs[i].b[1] == 52);
    stop_clean();
    reset(); for (unsigned s = 0; s < 16; ++s) add(0, s, 40 + s, 2);
    change(0, seq_find(0, 0, 4, 44), -3, -1000, -1000);
    change(0, seq_find(0, 0, 8, 48), -3, -1000, -1000);
    seq_start(); run(8 * 24); seq_beat_repeat(4); clear_log(); run(3 * 96);
    CHECK(ons_of(48) == 0 && ons_of(44) == 3);          /* nothing from outside the loop, once a pass */
    seq_beat_repeat(16); seq_beat_repeat(99); CHECK(seq_beat_repeating() == 16); run(50);
    add(0, 0, 90, 2); run(500);
    stop_clean(); CHECK(!seq_beat_repeating());
}

static void fill_pool(unsigned first_sequence, unsigned n)
{
    for (unsigned i = 0; i < n; ++i)
        CHECK(seq_note_add(i / 1536 % 16, first_sequence + i / (1536 * 16), i / 16 % 96, i % 16, 100, 6) != SEQ_NIL);
}
static void test_copy_undo(void)
{
    reset();
    add(0, 0, 60, 6); add(0, 3, 61, 6); add(0, 20, 62, 6); (void)seq_lock_set(0, 0, 3, 1, 5, 2, 1);
    (void)seq_note_add(1, 1, 0, 70, 100, 6);
    CHECK(!seq_set_rate(0, 0, 48)); seq_set_length(0, 0, 8);
    CHECK(seq_pattern_copy(0, 0, 1, 1) == 0 && seq_pattern(1, 1)->count == 4 && seq_pattern(1, 1)->rate == 48);
    CHECK(seq_find(1, 1, 3, 61) != SEQ_NIL && seq_find(1, 1, 0, 70) == SEQ_NIL && seq_lock_get(1, 1, 3, 1) == 5);
    CHECK(seq_pattern_copy(0, 0, 0, 0) == 0 && seq_pattern_copy(0, 0, 16, 0) == -1);
    CHECK(seq_sequence_copy(0, 2) == 0 && seq_pattern(0, 2)->count == 4 && seq_sequence_copy(0, 0) == 0);
    /* Double: the content repeats; what was hidden in the new range goes. */
    add(0, 9, 65, 6);
    CHECK(seq_pattern_double(0, 0) == 0 && seq_pattern(0, 0)->length == 16);
    CHECK(seq_find(0, 0, 8, 60) != SEQ_NIL && seq_find(0, 0, 11, 61) != SEQ_NIL && seq_lock_get(0, 0, 11, 1) == 5);
    CHECK(seq_find(0, 0, 9, 65) == SEQ_NIL && seq_find(0, 0, 20, 62) != SEQ_NIL && seq_pattern(0, 0)->count == 7);
    seq_set_length(0, 0, 65); CHECK(seq_pattern_double(0, 0) == -1);
    audit();
    seq_sequence_clear(2); CHECK(!seq_pattern(0, 2)->count && seq_pattern(0, 2)->length == 8);
}

/* ---- Snapshots of every pattern, through the public API ---- */
struct shot {
    uint16_t count[256]; uint8_t length[256], rate[256];
    unsigned used;
    uint8_t e[SEQ_EVENTS][6];
};
static struct shot shot_a, shot_b, shot_c, shot_d;
static void snap(struct shot *o)
{
    memset(o, 0, sizeof *o);
    for (unsigned n = 0; n < 256; ++n) {
        const struct seq_pattern *p = seq_pattern(n % 16, n / 16);
        o->count[n] = p->count; o->length[n] = p->length; o->rate[n] = p->rate;
        for (unsigned id = p->head; id != SEQ_NIL; id = seq_event(id)->next) {
            const struct seq_event *e = seq_event(id);
            uint8_t *d = o->e[o->used++];
            d[0] = e->step & 127; d[1] = e->note; d[2] = e->velocity; d[3] = e->gate; d[4] = e->timing; d[5] = e->cond;
        }
    }
}
static int same_events(const struct shot *x, const struct shot *y)
{ return x->used == y->used && !memcmp(x->count, y->count, sizeof x->count) && !memcmp(x->e, y->e, 6 * x->used); }
static int same_shot(const struct shot *x, const struct shot *y)
{ return same_events(x, y) && !memcmp(x->length, y->length, 256) && !memcmp(x->rate, y->rate, 256); }
static uint32_t pattern_hash(void)
{
    uint32_t h = 2166136261U;
    for (unsigned n = 0; n < 16 * 16; ++n)
        for (unsigned id = seq_first(n % 16, n / 16); id != SEQ_NIL; id = seq_event(id)->next) {
            const struct seq_event *e = seq_event(id);
            const uint8_t d[7] = {(uint8_t)n, (uint8_t)(e->step & 127), e->note, e->velocity, e->gate, e->timing, e->cond};
            for (unsigned i = 0; i < 7; ++i) h = (h ^ d[i]) * 16777619U;
        }
    return h;
}

static void test_undo(void)
{
    /* One gesture over several patterns of several sequences; redo. */
    reset();
    CHECK(!seq_can_undo() && seq_undo() == -1);
    add(0, 0, 60, 6); (void)seq_note_add(3, 5, 1, 61, 100, 6); (void)seq_lock_set(2, 1, 2, 3, 4, 0, 1);
    snap(&shot_a);
    seq_undo_begin(); CHECK(seq_can_undo());        /* announcing drops nothing */
    add(0, 1, 62, 6); (void)seq_note_add(3, 5, 1, 61, 5, 6); seq_lock_clear(2, 1, 3);
    (void)seq_note_add(9, 15, 7, 63, 100, 6);
    snap(&shot_b); audit();
    CHECK(seq_undo_events() == 3 + 4);              /* three stored events, one record per pattern */
    CHECK(!seq_undo()); snap(&shot_c); CHECK(same_shot(&shot_a, &shot_c)); audit();
    CHECK(!seq_undo()); snap(&shot_c); CHECK(same_shot(&shot_b, &shot_c)); audit();
    CHECK(!seq_undo()); snap(&shot_c); CHECK(same_shot(&shot_a, &shot_c));
    /* The first edit after an undo starts a new group by itself. */
    add(0, 2, 70, 6); CHECK(!seq_undo()); snap(&shot_c); CHECK(same_shot(&shot_a, &shot_c));
    /* Edits that change nothing leave the stored gesture alone. */
    reset();
    unsigned id = add(0, 0, 60, 6); (void)seq_lock_set(0, 0, 0, 1, 5, 0, 1); (void)seq_note_add(1, 0, 0, 50, 100, 6);
    CHECK(seq_pattern_copy(1, 0, 1, 1) == 0);
    seq_undo_begin(); add(2, 0, 61, 6); snap(&shot_a);
    seq_undo_begin();
    uint32_t rev = seq_revision();
    CHECK(seq_note_add(0, 0, 0, 60, 100, 6) == id);
    seq_note_change(0, 0, id, 100, 6, 0, 1, 100); seq_note_change(0, 0, id, -1000, -1000, -1000, -1000, -1000);
    CHECK(seq_lock_set(0, 0, 0, 1, 5, 0, 1) != SEQ_NIL);
    seq_remove(0, 0, 9999); seq_step_clear(0, 0, 9); seq_lane_clear(0, 0, 99); seq_lock_clear(0, 0, 7);
    seq_pattern_clear(8, 8); seq_sequence_clear(9);
    CHECK(seq_pattern_copy(1, 0, 1, 1) == 0 && seq_pattern_copy(7, 7, 8, 8) == 0 && seq_sequence_copy(9, 10) == 0);
    CHECK(seq_note_add(0, 0, 0, 200, 1, 1) == SEQ_NIL);
    CHECK(seq_revision() == rev);
    snap(&shot_b); CHECK(same_shot(&shot_a, &shot_b));
    CHECK(!seq_undo() && !seq_pattern(2, 0)->count && seq_pattern(0, 0)->count == 2);
    /* Length and rate: not part of a gesture... */
    reset(); add(0, 0, 60, 6);
    seq_undo_begin(); seq_set_length(0, 0, 8); CHECK(!seq_set_rate(0, 0, 48)); add(0, 1, 61, 6);
    CHECK(!seq_undo() && seq_pattern(0, 0)->count == 1 && seq_pattern(0, 0)->length == 8 && seq_pattern(0, 0)->rate == 48);
    /* ...unless a doubling or a copy changed them. */
    seq_undo_begin(); add(0, 2, 62, 6); CHECK(!seq_pattern_double(0, 0) && seq_pattern(0, 0)->length == 16);
    CHECK(!seq_undo() && seq_pattern(0, 0)->length == 8 && seq_pattern(0, 0)->count == 1);
    CHECK(!seq_undo() && seq_pattern(0, 0)->length == 16 && seq_pattern(0, 0)->count == 4);
    CHECK(!seq_undo());
    seq_undo_begin(); add(0, 3, 63, 6); seq_set_length(0, 0, 5);
    CHECK(!seq_pattern_copy(1, 1, 0, 0) && seq_pattern(0, 0)->length == 16 && seq_pattern(0, 0)->rate == 24);
    CHECK(!seq_undo() && seq_pattern(0, 0)->length == 5 && seq_pattern(0, 0)->rate == 48 && seq_pattern(0, 0)->count == 1);
    /* Empty pattern doubled: only the length. */
    seq_undo_begin(); CHECK(!seq_pattern_double(4, 4) && seq_pattern(4, 4)->length == 32);
    CHECK(!seq_undo() && seq_pattern(4, 4)->length == 16);
    /* Whole sequences. */
    reset();
    for (unsigned t = 0; t < 16; ++t) { add(t, t, 40 + t, 6); (void)seq_note_add(t, 1, 0, 90, 100, 6); }
    snap(&shot_a); seq_undo_begin();
    CHECK(!seq_sequence_copy(0, 1)); snap(&shot_b);
    CHECK(!seq_undo()); snap(&shot_c); CHECK(same_shot(&shot_a, &shot_c));
    CHECK(!seq_undo()); snap(&shot_c); CHECK(same_shot(&shot_b, &shot_c)); audit();
    seq_undo_begin(); seq_sequence_clear(0); seq_sequence_clear(1);
    CHECK(!seq_undo()); snap(&shot_c); CHECK(same_shot(&shot_b, &shot_c));

    /* Pool shortage: the copy does not fit, the edit goes on without undo. */
    reset();
    fill_pool(0, SEQ_EVENTS - 100);                 /* 96 events per pattern */
    seq_undo_begin(); add(15, 0, 127, 6); CHECK(seq_can_undo()); audit();
    seq_undo_begin(); add(14, 15, 1, 6); CHECK(seq_can_undo());
    seq_pattern_clear(0, 0);                        /* 97 needed, about 96 free */
    CHECK(!seq_pattern(0, 0)->count && !seq_can_undo() && seq_free_events() > 1536);
    for (unsigned i = 0; i < 8; ++i) add(0, 100, i, 6);
    seq_undo_begin();
    fill_pool(8, seq_free_events() / 2);
    audit();
    reset();
    fill_pool(0, SEQ_EVENTS - 50);
    seq_undo_begin(); add(15, 15, 1, 6); CHECK(seq_can_undo() && seq_undo_events() == 1);
    seq_pattern_clear(0, 0);                        /* does not fit: the whole group goes */
    CHECK(!seq_can_undo() && seq_undo() == -1 && !seq_pattern(0, 0)->count && !seq_undo_events());
    add(15, 15, 2, 6); seq_step_clear(1, 0, 0); CHECK(!seq_can_undo());     /* nor is a partial one begun */
    seq_undo_begin(); add(15, 15, 3, 6); CHECK(seq_can_undo()); CHECK(!seq_undo() && seq_find(15, 0, 15, 3) == SEQ_NIL);
    audit();
    /* An edit that needs the room takes it from the undo store. */
    reset();
    for (unsigned i = 0; i < 16; ++i) add(0, 0, i, 6);
    fill_pool(1, SEQ_EVENTS - 16 - 40);
    seq_undo_begin(); seq_note_change(0, 0, seq_find(0, 0, 0, 3), 9, -1000, -1000, -1000, -1000);
    CHECK(seq_can_undo() && seq_undo_events() == 17);
    unsigned room = seq_free_events();
    for (unsigned i = 0; i < room; ++i) add(0, 1 + i / 16, i % 16, 6);
    CHECK(!seq_free_events() && seq_can_undo());
    add(0, 90, 1, 6); CHECK(!seq_can_undo() && seq_free_events() == 16);
    audit();
    seq_undo_begin();
    while (seq_free_events()) (void)seq_note_add(15, 15, seq_free_events() % 128, seq_free_events() / 128, 1, 1);
    audit();
    CHECK(seq_note_add(14, 14, 0, 1, 1, 1) != SEQ_NIL || !seq_can_undo());
    audit();
}

/* A recording take, erasing and movements are each undone as one gesture, also while playing. */
static void test_undo_live(void)
{
    static const unsigned four[] = {4, 4};
    reset(); make_sequences(2, four, 2); (void)seq_lock_set(0, 0, 1, 1, 5, 0, 0);
    snap(&shot_a);
    seq_chain(0, 0, 1); seq_start(); seq_undo_begin(); run(30);
    (void)seq_record_on(0, 60, 90); run(10); seq_record_off(0, 60);
    seq_record_control(1, 2, 3); run(80);
    CHECK(seq_current(0) == 1);
    (void)seq_record_on(1, 61, 90); seq_record_control(0, 2, 9); seq_record_control(0, 2, 10); run(2);
    snap(&shot_b); CHECK(!same_events(&shot_a, &shot_b));
    CHECK(!seq_undo()); snap(&shot_c); CHECK(same_shot(&shot_a, &shot_c)); audit();
    seq_record_off(1, 61); seq_record_control(0, 2, 11); run(3);        /* a new group */
    CHECK(seq_lock_get(0, seq_current(0), seq_position(0), 2) == 11);
    CHECK(!seq_undo()); snap(&shot_c); CHECK(same_shot(&shot_a, &shot_c));
    run(200); stop_clean(); audit();
    /* The note held at the undo is closed first, so redo brings it back complete. */
    reset(); seq_start(); run(1); (void)seq_record_on(0, 60, 90); run(50);
    CHECK(!seq_undo() && !seq_pattern(0, 0)->count);
    CHECK(!seq_undo() && seq_gate_ticks(seq_event(seq_first(0, 0))->gate) == 50);
    run(400); stop_clean();
    /* Erase while playing, undone while still held down. */
    reset(); for (unsigned s = 0; s < 16; ++s) add(0, s, 60, 2);
    snap(&shot_a); seq_start(); seq_undo_begin(); seq_erase(0, 60, 1); run(100);
    CHECK(seq_pattern(0, 0)->count == 11);
    CHECK(!seq_undo()); snap(&shot_c); CHECK(same_shot(&shot_a, &shot_c));
    CHECK(!seq_undo() && seq_pattern(0, 0)->count == 11 && !seq_undo());
    run(48); CHECK(seq_pattern(0, 0)->count == 13); seq_erase(0, -1, 0);    /* steps 4 to 6 */
    CHECK(!seq_undo() && seq_pattern(0, 0)->count == 16);
    run(400); stop_clean(); audit();
}

/* Random gestures against reference copies; also: every change moves the revision. */
static void random_change(void)
{
    static const unsigned t_of[] = {0, 1, 7, 15}, sq_of[] = {0, 2, 15};
    unsigned t = t_of[rnd(4)], sq = sq_of[rnd(3)], step = rnd(3) ? rnd(8) : rnd(128);
    unsigned id = seq_step_first(t, sq, step);
    switch (rnd(16)) {
    case 0: case 1: case 2: (void)seq_note_add(t, sq, step, 30 + rnd(8), 1 + rnd(3), 1 + rnd(3)); break;
    case 3: if (id != SEQ_NIL) seq_note_change(t, sq, id, 1 + (int)rnd(3), -1000, rnd(2) ? -1000 : (int)rnd(3), -1000, -1000); break;
    case 4: (void)seq_lock_set(t, sq, step, rnd(3), rnd(3), rnd(3), (int)rnd(2)); break;
    case 5: if (id != SEQ_NIL) seq_remove(t, sq, id); break;
    case 6: seq_step_clear(t, sq, step); break;
    case 7: seq_lane_clear(t, sq, 30 + rnd(8)); break;
    case 8: seq_lock_clear(t, sq, rnd(3)); break;
    case 9: if (!rnd(3)) seq_pattern_clear(t, sq); break;
    case 10: (void)seq_pattern_copy(t, sq, t_of[rnd(4)], sq_of[rnd(3)]); break;
    case 11: if (!rnd(4)) (void)seq_sequence_copy(sq, sq_of[rnd(3)]); break;
    case 12: if (!rnd(4)) seq_sequence_clear(sq); break;
    case 13: if (!rnd(4)) (void)seq_pattern_double(t, sq); break;
    default: break;
    }
}
static void test_undo_random(void)
{
    for (unsigned round = 0; round < 20; ++round) {
        reset(); rng = 4000 + round;
        int stored = 0;
        for (unsigned g = 0; g < 120; ++g) {
            snap(&shot_a);                              /* start of the gesture */
            seq_undo_begin();
            uint32_t first = seq_revision();
            for (unsigned k = rnd(8); k--;) {
                uint32_t rev = seq_revision(), hash = pattern_hash();
                random_change();
                if (pattern_hash() != hash) CHECK(seq_revision() != rev);
            }
            if (seq_revision() != first) { shot_d = shot_a; stored = 1; }  /* shot_d: what undo gives */
            snap(&shot_b); audit();
            CHECK(seq_can_undo() == stored);
            if (!stored) continue;
            uint32_t rev = seq_revision(), hash = pattern_hash();
            CHECK(!seq_undo()); snap(&shot_c); CHECK(same_shot(&shot_c, &shot_d)); audit();
            if (pattern_hash() != hash) CHECK(seq_revision() != rev);
            if (rnd(2)) { CHECK(!seq_undo()); snap(&shot_c); CHECK(same_shot(&shot_c, &shot_b)); }
            else shot_d = shot_b;                       /* left undone: undo would now redo */
        }
    }
    /* Gestures made of playing, recording and erasing. */
    for (unsigned round = 0; round < 12; ++round) {
        reset(); rng = 6000 + round;
        for (unsigned i = 0; i < 300; ++i) (void)seq_note_add(rnd(3), rnd(2), rnd(16), 30 + rnd(8), 1 + rnd(127), 1 + rnd(40));
        seq_chain(0, 0, 1); seq_start();
        for (unsigned g = 0; g < 40; ++g) {
            seq_undo_begin(); snap(&shot_a);
            uint32_t first = seq_revision();
            for (unsigned k = 0; k < 300; ++k) {
                uint32_t rev = seq_revision(), hash = pattern_hash();
                if (!rnd(12)) switch (rnd(7)) {
                    case 0: (void)seq_record_on(rnd(3), 30 + rnd(8), 1 + rnd(127)); break;
                    case 1: seq_record_off(rnd(3), 30 + rnd(8)); break;
                    case 2: seq_record_control(rnd(3), rnd(3), rnd(128)); break;
                    case 3: seq_erase(rnd(3), rnd(2) ? (int)(30 + rnd(8)) : -1, !rnd(3)); break;
                    default: random_change(); break;
                }
                tick1();
                if (pattern_hash() != hash) CHECK(seq_revision() != rev);
                if (count > LOG_MAX / 2) clear_log();
                ncontrols = 0;
            }
            for (unsigned t = 0; t < 3; ++t) { seq_erase(t, -1, 0); for (unsigned n = 30; n < 38; ++n) seq_record_off(t, n); }
            for (unsigned t = 0; t < 3; ++t) for (unsigned n = 0; n < 3; ++n) seq_record_control_end(t, n);
            audit();
            if (seq_revision() == first) continue;
            CHECK(seq_can_undo());
            snap(&shot_b);
            CHECK(!seq_undo()); snap(&shot_c); CHECK(same_events(&shot_c, &shot_a)); audit();
            CHECK(!seq_undo()); snap(&shot_c); CHECK(same_shot(&shot_c, &shot_b));
        }
        stop_clean(); audit();
    }
}

static void test_review(void)
{
    uint32_t t[16];
    /* A held key is not doubled by its own recording. */
    reset(); seq_start(); run(20);
    unsigned id = seq_record_on(0, 60, 90);
    run(1000); CHECK(!ons_of(60));
    seq_record_off(0, 60);
    CHECK(seq_gate_ticks(seq_event(id)->gate) == 372);      /* at most 383; long gates come in 12s */
    run_to(1200); CHECK(ons_of(60) == 1);
    stop_clean();
    reset(); seq_set_length(0, 0, 2); add(0, 0, 61, 2); seq_start(); run(20);
    id = seq_record_on(0, 60, 90); run(300); CHECK(!ons_of(60) && ons_of(61) > 3);
    seq_record_off(0, 60); CHECK(seq_gate_ticks(seq_event(id)->gate) == 47); run(100); CHECK(ons_of(60) == 2); stop_clean();
    reset(); seq_start(); run(20);
    for (unsigned n = 0; n < 32; ++n) (void)seq_record_on(0, 40 + n % 16, 90), (void)seq_record_on(1, 40 + n % 16, 90);
    run(800); CHECK(!ons);
    for (unsigned n = 0; n < 16; ++n) { seq_record_off(0, 40 + n); seq_record_off(1, 40 + n); }
    stop_clean();
    /* Recorded between start and the first tick. */
    for (unsigned v = 0; v < 3; ++v) {
        reset(); seq_set_swing(5); if (v == 1) seq_set_record_grid(0, 0); if (v == 2) seq_set_length(0, 0, 1);
        seq_start();
        id = seq_record_on(0, 60, 90);
        CHECK(id != SEQ_NIL && (seq_event(id)->step & 127) == 0 && seq_event_nudge(id) == 0);
        run(10); CHECK(!ons_of(60));
        seq_record_off(0, 60); CHECK(seq_gate_ticks(seq_event(id)->gate) == 12);
        run(v == 2 ? 24 : 400); CHECK(ons_of(60) == 1 && on_ticks(-1, 60, t, 1) && t[0] == (v == 2 ? 24U : 384U));
        stop_clean();
    }
    reset(); seq_start(); id = seq_record_on(0, 60, 90); seq_record_off(0, 60); run(10);
    CHECK(!ons_of(60) && seq_gate_ticks(seq_event(id)->gate) == 12); stop_clean();
    /* A chain starts at its first sequence. */
    for (unsigned free = 0; free < 2; ++free) {
        static const unsigned four[] = {4, 4, 4, 4};
        reset(); make_sequences(2, four, 4); seq_set_free((int)free);
        seq_chain(0, 1, 3); seq_start(); run(96 * 2 + 5); CHECK(seq_current(0) == 3);
        seq_stop(); clear_log(); seq_start(); CHECK(seq_current(0) == 1); run(1);
        CHECK(on_ticks(0, 21, t, 16) == 1 && t[0] == 0 && !on_ticks(0, 23, NULL, 0));
        CHECK(seq_current(1) == (free ? 0U : 1U));
        run(100); seq_start(); CHECK(seq_current(0) == 1);      /* also on a restart */
        stop_clean();
    }
    /* Selecting while stopped leaves song mode, too. */
    reset(); CHECK(!seq_song_insert(0, 1, 1)); seq_song_mode(1); seq_select(0, 2);
    CHECK(!seq_song_on() && seq_current(0) == 2); seq_start(); CHECK(seq_current(0) == 2); seq_stop();
    seq_song_mode(1); seq_chain(0, 3, 4); CHECK(!seq_song_on()); seq_start(); CHECK(seq_current(0) == 3); stop_clean();
    /* Ending one note's erase leaves the others. */
    reset(); for (unsigned s = 0; s < 16; ++s) { add(0, s, 60, 2); add(0, s, 61, 2); add(0, s, 62, 2); }
    seq_start(); seq_erase(0, 60, 1); seq_erase(0, 61, 1); run(4 * 24); seq_erase(0, 60, 0); run(4 * 24);
    CHECK(!ons_of(61) && ons_of(60) == 4 && ons_of(62) == 8);
    seq_erase(0, -1, 1); seq_erase(0, 61, 0); run(24); CHECK(seq_step_notes(0, 0, 8) == 0);
    seq_erase(0, -1, 0); run(7 * 24);
    CHECK(seq_step_notes(0, 0, 12) == 3 && ons_of(62) == 8 + 7); stop_clean();
}

/* ---- Random runs ---- */
static void random_edit(void)
{
    unsigned t = rnd(16), sq = rnd(3), step = rnd(3) ? rnd(16) : rnd(128);
    switch (rnd(72)) {
    case 0: case 1: case 2: (void)seq_note_add(t, sq, step, 30 + rnd(30), rnd(128), 1 + rnd(rnd(4) ? 40 : 2004)); break;
    case 3: case 4: {
        unsigned id = seq_step_first(t, sq, step);
        if (id != SEQ_NIL) seq_note_change(t, sq, id, (int)rnd(128), (int)rnd(200), (int)rnd(60) - 30, (int)rnd(6), rnd(2) ? 100 : (int)rnd(119));
        break; }
    case 5: (void)seq_lock_set(t, sq, step, rnd(40), rnd(128), rnd(96), (int)rnd(2)); break;
    case 6: { unsigned id = seq_step_first(t, sq, step); if (id != SEQ_NIL) seq_remove(t, sq, id); break; }
    case 7: seq_step_clear(t, sq, step); break;
    case 8: seq_lane_clear(t, sq, 30 + rnd(30)); break;
    case 9: seq_lock_clear(t, sq, rnd(40)); break;
    case 10: if (!rnd(8)) seq_pattern_clear(t, sq); break;
    case 11: (void)seq_pattern_copy(t, sq, rnd(16), rnd(3)); break;
    case 12: if (!rnd(8)) (void)seq_sequence_copy(sq, rnd(3)); break;
    case 13: if (!rnd(8)) seq_sequence_clear(sq); break;
    case 14: (void)seq_pattern_double(t, sq); break;
    case 15: seq_undo_begin(); break;
    case 16: (void)seq_undo(); break;
    case 17: seq_set_length(t, sq, rnd(3) ? 1 + rnd(20) : 1 + rnd(128)); break;
    case 18: (void)seq_set_rate(t, sq, rates[rnd(8)]); break;
    case 19: seq_set_channel(t, rnd(6)); break;
    case 20: seq_set_ports(t, rnd(8)); break;
    case 21: seq_set_drum(t, (int)rnd(2)); break;
    case 22: seq_set_transposed(t, (int)rnd(2)); break;
    case 23: seq_set_pad_base(t, 30 + rnd(10)); break;
    case 24: seq_lane_mute(t, rnd(16), (int)rnd(2)); break;
    case 25: case 26: seq_mute(t, (int)rnd(2)); break;
    case 27: seq_set_mute_quantise(rnd(4)); break;
    case 28: seq_transpose((int)rnd(73) - 36); break;
    case 29: seq_fill((int)rnd(2)); break;
    case 30: if (!rnd(3)) seq_beat_repeat(rnd(3) ? 0 : 1 + rnd(16)); break;
    case 31: seq_set_swing(rnd(6)); break;
    case 32: seq_set_clock_ports(rnd(8)); break;
    case 33: case 34: seq_select(t, sq); break;
    case 35: seq_chain(t, sq, rnd(3)); break;
    case 36: seq_set_change(rnd(3)); break;
    case 37: if (!rnd(4)) seq_set_free((int)rnd(2)); break;
    case 38: seq_scene_store(rnd(16)); break;
    case 39: seq_scene_set(rnd(16), t, sq); break;
    case 40: (void)seq_song_insert(rnd(8), rnd(3), 1 + rnd(3)); break;
    case 41: seq_song_remove(rnd(8)); break;
    case 42: if (!rnd(4)) seq_song_mode((int)rnd(2)); break;
    case 43: seq_song_loop((int)rnd(2)); break;
    case 44: seq_song_seek(rnd(8)); break;
    case 45: case 46: seq_set_record_grid((unsigned[]){0, 8, 12, 16, 24, 32, 48}[rnd(7)], rnd(101)); break;
    case 47: case 48: case 49: case 50: (void)seq_record_on(t, 30 + rnd(30), 1 + rnd(127)); break;
    case 51: case 52: case 53: seq_record_off(t, 30 + rnd(30)); break;
    case 54: case 55: case 56: seq_record_control(t, rnd(4), rnd(128)); break;
    case 57: seq_record_control_end(t, rnd(4)); break;
    case 58: seq_erase(t, rnd(3) ? (int)(30 + rnd(30)) : -1, !rnd(3)); break;
    case 59: seq_release_track(t); break;
    case 60: if (!rnd(30)) { seq_stop(); CHECK(!held_total() && !seq_sounding()); } break;
    case 61: if (!rnd(10) && !seq_running()) seq_start(); break;
    case 62: if (!rnd(40)) seq_start(); break;
    default: break;
    }
}
static void random_project(unsigned edits)
{
    for (unsigned i = 0; i < edits; ++i) random_edit();
}
static void test_random(void)
{
    for (unsigned round = 0; round < 24; ++round) {
        reset(); rng = 1000 + round; seq_seed(round);
        for (unsigned i = 0; i < 3000; ++i)
            (void)seq_note_add(rnd(16), rnd(3), rnd(32), 30 + rnd(30), 1 + rnd(127), 1 + rnd(60));
        seq_undo_begin(); (void)seq_note_add(0, 0, 0, 1, 1, 1);  /* so that a random undo does not remove all that */
        seq_start();
        for (unsigned k = 0; k < 8000; ++k) {
            tick1();
            if (!rnd(3)) random_edit();
            CHECK(seq_sounding() <= SEQ_VOICES);
            unsigned m = rnd(16);
            if (seq_muted(m)) CHECK(!seq_track_sounding(m));
            if (seq_running()) CHECK(seq_position(m) < seq_pattern(m, seq_current(m))->length);
            else { CHECK(!held_total()); seq_start(); }
            if (!(k % 997)) audit();
            if (count > LOG_MAX / 2) clear_log();
            if (ncontrols > LOG_MAX / 2) ncontrols = 0;
        }
        audit();
        stop_clean();
        CHECK(ons > 500);
        /* The free list is whole: everything can be allocated again. */
        for (unsigned s = 0; s < SEQ_SEQUENCES; ++s) seq_sequence_clear(s);
        fill_pool(0, SEQ_EVENTS);
        CHECK(seq_free_events() == 0);
        audit();
    }
}

/* ---- Project stream ---- */
enum { STREAM_MAX = 1 << 17 };
static uint8_t stream_a[STREAM_MAX], stream_b[STREAM_MAX], stream_empty[STREAM_MAX];
static unsigned save_to(uint8_t *data, unsigned chunk)
{
    unsigned n = 0, size = seq_save_size();
    seq_save_begin();
    for (;;) {
        unsigned room = chunk ? chunk : 1 + rnd(200);
        if (n + room > STREAM_MAX) room = STREAM_MAX - n;
        int got = seq_save_read(data + n, room);
        CHECK(got >= 0);
        if (got <= 0) break;
        n += (unsigned)got;
    }
    CHECK(n == size);
    return n;
}
static int load_from(const uint8_t *data, unsigned size, unsigned chunk)
{
    seq_load_begin();
    for (unsigned at = 0; at < size;) {
        unsigned n = chunk ? chunk : 1 + rnd(100);
        if (n > size - at) n = size - at;
        if (seq_load_write(data + at, n)) { CHECK(seq_load_end() == -1); return -1; }
        at += n;
    }
    return seq_load_end();
}
static void test_stream(void)
{
    reset();
    unsigned empty = save_to(stream_empty, 7);
    CHECK(empty == 16 + 16 + 16 * 20 + 256 && !memcmp(stream_empty, "SQPJ\1", 5));
    CHECK(load_from(stream_empty, empty, 0) == 0);
    for (unsigned round = 0; round < 60; ++round) {
        reset(); rng = 7000 + round;
        random_project(round < 2 ? 0 : 3000);
        if (round == 1) { fill_pool(0, SEQ_EVENTS); for (unsigned i = 0; i < SEQ_SONG; ++i) (void)seq_song_insert(i, i, 99); }
        if (round == 2) { seq_undo_begin(); seq_start(); run(100); (void)seq_record_on(0, 3, 3); }
        unsigned a = save_to(stream_a, round % 3 ? 0 : 4096);
        uint32_t r = seq_revision();
        CHECK(seq_save_size() == a && seq_revision() == r);
        seq_stop();
        a = save_to(stream_a, 0);
        unsigned free = seq_free_events() + seq_undo_events();
        reset();
        CHECK(load_from(stream_a, a, round % 2 ? 0 : 1) == 0);
        CHECK(seq_free_events() == free && !seq_can_undo() && !seq_transposition());
        audit();
        unsigned b = save_to(stream_b, 0);
        CHECK(a == b && !memcmp(stream_a, stream_b, a));
        seq_start(); run(500); stop_clean();
    }
    /* Edits during a save are noticed. */
    reset(); add(0, 0, 60, 6); seq_save_begin();
    CHECK(seq_save_read(stream_a, 10) == 10); add(0, 1, 60, 6); CHECK(seq_save_read(stream_a, 10) == -1);
    /* Loading while playing stops first; truncated and padded streams fail. */
    reset(); add(0, 0, 60, 96); seq_start(); run(3);
    unsigned a = save_to(stream_a, 0);
    seq_load_begin(); CHECK(!seq_running() && !held_total());
    CHECK(seq_load_write(stream_a, a - 1) == 0 && seq_load_end() == -1);
    CHECK(seq_load_write(stream_a, 1) == -1 && seq_load_end() == -1);
    unsigned n = save_to(stream_b, 0); CHECK(n == empty && !memcmp(stream_b, stream_empty, n));
    stream_a[a] = 0;
    CHECK(load_from(stream_a, a + 1, 3) == -1);
    seq_load_begin(); CHECK(seq_load_write(stream_a, a) == 0 && seq_load_write(stream_a, 1) == -1 && seq_load_end() == -1);
    uint32_t rev = seq_revision();
    CHECK(load_from(stream_a, a, 0) == 0 && seq_pattern(0, 0)->count == 1 && seq_revision() != rev);
    rev = seq_revision();
    CHECK(load_from(stream_a, a - 1, 0) == -1 && seq_revision() != rev);
    CHECK(load_from(stream_a, a, 0) == 0);
    CHECK(seq_load_end() == -1 && seq_pattern(0, 0)->count == 1);
}
/* Corrupted streams: rejected ones leave the empty project, accepted ones are sane. */
static void test_corrupt(unsigned rounds)
{
    static uint8_t base[4][STREAM_MAX]; unsigned size[4];
    for (unsigned i = 0; i < 4; ++i) {
        reset(); rng = 99 + i; random_project(i == 3 ? 4000 : 0);
        for (unsigned k = 0; k < 6 * i; ++k) {
            (void)seq_note_add(rnd(16), rnd(16), rnd(128), rnd(128), 1 + rnd(127), 1 + rnd(2004));
            (void)seq_lock_set(rnd(16), rnd(16), rnd(128), rnd(40), rnd(128), rnd(96), (int)rnd(2));
        }
        for (unsigned k = 0; k < i; ++k) (void)seq_song_insert(k, k, k + 1);
        size[i] = save_to(base[i], 0);
    }
    unsigned accepted = 0;
    for (unsigned r = 0; r < rounds; ++r) {
        unsigned which = rnd(100) ? rnd(3) : 3, n = size[which];
        memcpy(stream_a, base[which], n);
        unsigned kind = rnd(10);
        if (kind == 0) n = rnd(n);
        else if (kind == 1) for (n += 1 + rnd(20); size[which] < n;) { stream_a[n - 1] = (uint8_t)rnd(256); if (n - 1 == size[which]) break; --n; }
        else if (kind == 2) { n = rnd(600); for (unsigned i = rnd(2) ? 0 : 5; i < n; ++i) stream_a[i] = (uint8_t)rnd(256); }
        else for (unsigned k = 1 + rnd(kind < 7 ? 1 : 8); k--;) {
            /* favour the header and the variable part */
            unsigned at = rnd(3) || size[which] <= 608 ? rnd(n) : rnd(2) ? rnd(16) : 608 + rnd(n - 608);
            stream_a[at] = rnd(3) ? (uint8_t)(stream_a[at] ^ (1U << rnd(8))) : (uint8_t)rnd(rnd(2) ? 4 : 256);
        }
        int ok = load_from(stream_a, n, which == 3 ? 512 : 0) == 0;
        accepted += ok;
        if (ok) {
            if (!(r % 16)) audit();
            if (!(r % 64)) { count = ncontrols = 0; memset(held, 0, sizeof held); ons = offs = 0; seq_start(); run(100); stop_clean(); }
        } else if (!(r % 16)) {
            unsigned e = save_to(stream_b, 4096);
            CHECK(!memcmp(stream_b, stream_empty, e) && seq_free_events() == SEQ_EVENTS);
        }
    }
    CHECK(accepted > rounds / 20 && accepted < rounds);
    printf("corrupted streams: %u loads, %u accepted\n", rounds, accepted);
}

#ifdef SEQ_COUNT_OPS
extern uint32_t seq_ops;
static uint32_t worst(unsigned ticks, void (*each)(unsigned))
{
    uint32_t top = 0;
    for (unsigned i = 0; i < ticks; ++i) {
        if (each) each(i);
        uint32_t before = seq_ops; tick1();
        if (seq_ops - before > top) top = seq_ops - before;
    }
    return top;
}
static void rerecord(unsigned i) { for (unsigned t = 0; t < 16; ++t) seq_record_control(t, 1 + i % 2, i % 128); }
static uint32_t erase_all_tracks(void)
{
    for (unsigned t = 0; t < 16; ++t) seq_erase(t, -1, 1);
    return 0;
}
static void crowd(void)
{
    /* Two full steps (16 notes, 64 locks) of as many tracks as the pool holds, the rest in notes. */
    for (unsigned t = 0; t < 16; ++t) {
        seq_set_length(t, 0, 2);
        for (unsigned s = 0; s < 2 && t < 9; ++s) {
            for (unsigned l = 0; l < 64; ++l) (void)seq_lock_set(t, 0, s, l % 40, 1, l / 40 + 1, 1);
            for (unsigned n = 0; n < 16; ++n) {
                unsigned id = seq_note_add(t, 0, s, 40 + n, 100, 2004);
                if (id != SEQ_NIL) change(t, id, -10, 4, 50);
            }
        }
    }
}
static void measure(void)
{
    reset(); crowd(); seq_start();
    printf("work per tick (loop iterations): full steps %u", (unsigned)worst(400, NULL));
    seq_select(0, 1); printf(", change queued %u", (unsigned)worst(400, NULL));
    seq_stop(); reset(); crowd(); seq_start(); printf(", 16 controls recording %u", (unsigned)worst(400, rerecord));
    seq_stop(); reset();
    for (unsigned t = 0; t < 16; ++t) for (unsigned i = 0; i < 768; ++i) (void)seq_note_add(t, 0, i / 6, i % 6, 1, 1);
    seq_set_change(SEQ_CHANGE_NOW); seq_select(0, 1); seq_start(); run(380); seq_select(0, 0);
    printf(", full pool entered mid-bar %u", (unsigned)worst(10, NULL));
    for (unsigned t = 0; t < 16; ++t) seq_set_length(t, 0, 128);
    printf(", full pool re-walk after edits %u", (unsigned)worst(1, NULL));
    printf("\n");
    seq_stop(); reset();
    /* 16 patterns of 384 events: the first change of each copies it, the next gesture drops those copies. */
    for (unsigned t = 0; t < 16; ++t) for (unsigned i = 0; i < 384; ++i) (void)seq_note_add(t, 0, i / 3, i % 3, 1, 1);
    seq_start(); run(23); seq_undo_begin(); (void)erase_all_tracks();
    printf("undo: first erase on 16 patterns of 384 events %u", (unsigned)worst(1, NULL));
    run(23); seq_undo_begin();
    printf(", next gesture (drop and copy again) %u\n", (unsigned)worst(2, NULL));
    seq_stop();
}
#endif

int main(int argc, char **argv)
{
    msgs = calloc(LOG_MAX, sizeof *msgs);
    if (!msgs) return 2;
    seq_set_out(&out);
    test_gate_codes();
    test_defaults();
    test_timing();
    test_editing();
    test_swing_nudge();
    test_ratchet();
    test_voices();
    test_transpose();
    test_mute();
    test_locks();
    test_conditions();
    test_record();
    test_record_control();
    test_erase();
    test_change();
    test_song();
    test_beat_repeat();
    test_copy_undo();
    test_undo();
    test_undo_live();
    test_review();
    test_undo_random();
    test_random();
    test_stream();
    test_corrupt(argc > 1 ? (unsigned)strtoul(argv[1], NULL, 10) : 200000);
#ifdef SEQ_COUNT_OPS
    measure();
#endif
    free(msgs);
    printf("seqadv engine: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
