/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* Host tests of app/seqadv_play.c:
 * cc -std=c11 -O2 -Wall -Wextra -Werror -Iapp tests/seqadv/test_play.c app/seqadv_play.c */
#include "seqadv_play.h"
#include <stdio.h>
#include <string.h>

static unsigned checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { if (++failures < 30) printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

struct ev { int t; uint8_t track, note, vel; };
static struct ev ev[4096];
static unsigned nev, sounding;
static uint8_t is_on[16][128];
static int now;                 /* last tick processed */
static uint32_t next_tick;
static unsigned swing;

static void out(unsigned track, unsigned note, unsigned velocity)
{
    CHECK(track < 16 && note < 128 && velocity < 128);
    CHECK(is_on[track & 15][note & 127] == !velocity);  /* strictly alternating */
    is_on[track & 15][note & 127] = velocity != 0;
    if (velocity) sounding++; else sounding--;
    if (nev < 4096) ev[nev++] = (struct ev){ now, (uint8_t)track, (uint8_t)note, (uint8_t)velocity };
}

static void reset(void)
{
    memset(is_on, 0, sizeof is_on);
    nev = sounding = swing = 0;
    next_tick = 0;
    now = -1;
    play_init(out);
}
static void run(unsigned n) { while (n--) { now = (int)next_tick; play_tick(next_tick++, swing); } }
static void down(unsigned id, unsigned note) { play_event(PLAY_KEYS, id, 0, note, 100); }
static void up(unsigned id) { play_event(PLAY_KEYS, id, 0, 0, 0); }

/* the notes of the ons (or offs) since event `from` */
static unsigned list(unsigned from, int on, int *notes, int *ticks)
{
    unsigned n = 0;
    for (unsigned i = from; i < nev; i++)
        if (!ev[i].vel == !on) {
            if (notes) notes[n] = ev[i].note;
            if (ticks) ticks[n] = ev[i].t;
            n++;
        }
    return n;
}

static int seq_is(unsigned from, const int *want, unsigned n)
{
    int got[4096];
    unsigned m = list(from, 1, got, 0);
    int ok = m >= n && !memcmp(got, want, n * sizeof *want);
    if (!ok) {
        printf("  got:");
        for (unsigned i = 0; i < m && i < n + 2; i++) printf(" %d", got[i]);
        printf("\n");
    }
    return ok;
}
#define SEQ(from, ...) do { const int w_[] = { __VA_ARGS__ }; CHECK(seq_is(from, w_, sizeof w_ / sizeof *w_)); } while (0)

static void arp_on(unsigned mode, unsigned rate, unsigned oct, unsigned gate, int latch)
{
    play_set_arp(&(struct play_arp){ 1, (uint8_t)mode, (uint8_t)rate, (uint8_t)oct, (uint8_t)gate, (uint8_t)latch });
}
static void arp_off(void) { play_set_arp(&(struct play_arp){ 0, 0, 24, 1, 50, 0 }); }

static void test_direct(void)
{
    reset();
    CHECK(!play_busy());
    down(1, 60);
    CHECK(nev == 1 && is_on[0][60] && play_busy());
    down(2, 60);
    CHECK(nev == 1);
    up(1);
    CHECK(nev == 1 && is_on[0][60]);     /* the other key still holds it */
    up(2);
    CHECK(nev == 2 && !sounding && !play_busy());
    up(2);
    up(9);
    CHECK(nev == 2);
    /* up ends what down started, even if the caller's track or note moved */
    play_event(PLAY_KEYS, 3, 5, 40, 90);
    play_event(PLAY_KEYS, 3, 7, 90, 0);
    CHECK(!sounding && ev[nev - 1].track == 5 && ev[nev - 1].note == 40);
    /* same id down twice */
    down(4, 61);
    down(4, 62);
    CHECK(sounding == 1 && is_on[0][62]);
    up(4);
    CHECK(!sounding);
    /* keys and pads use separate ids */
    down(1, 60);
    play_event(PLAY_PADS, 1, 0, 60, 80);
    up(1);
    CHECK(is_on[0][60]);
    play_event(PLAY_PADS, 1, 0, 0, 0);
    CHECK(!sounding);
    /* capacity */
    for (unsigned i = 0; i < 40; i++) down(i, 20 + i);
    CHECK(sounding == PLAY_HELD);
    play_release_all();
    CHECK(!sounding && !play_busy());
}

static const char *const intervals[PLAY_SCALES] = {
    "0123456789AB", "024579B", "023578A", "023579A", "013578A", "024679B", "024579A", "023578B",
    "023579B", "02479", "0357A", "03567A", "02468A", "0235689B", "02378", "014578A" };

static void test_scales(void)
{
    reset();
    for (unsigned s = 0; s < PLAY_SCALES; s++) {
        CHECK(strlen(play_scale_name(s)) <= 5);
        for (unsigned root = 0; root < 12; root++) {
            play_set_scale(s, root);
            CHECK(play_scale() == s && play_root() == root);
            unsigned mask = 0;
            for (const char *p = intervals[s]; *p; p++)
                mask |= 1u << ((unsigned)(*p <= '9' ? *p - '0' : *p - 'A' + 10) + root) % 12;
            if (!s) mask = 0xfff;
            for (unsigned n = 0; n < 128; n++) {
                unsigned got = play_snap(n), want = n;
                while (want && !(mask >> want % 12 & 1)) want--;
                if (!(mask >> want % 12 & 1)) while (!(mask >> want % 12 & 1)) want++;
                CHECK(got == want);
            }
        }
    }
    for (unsigned c = 0; c < PLAY_CHORDS; c++) CHECK(strlen(play_chord_name(c)) <= 5);
    for (unsigned m = 0; m < PLAY_ARP_MODES; m++) CHECK(strlen(play_arp_name(m)) <= 5);
}

static int chord_is(unsigned note, unsigned n, unsigned a, unsigned b, unsigned c, unsigned d)
{
    uint8_t got[PLAY_CHORD];
    unsigned want[4] = { a, b, c, d };
    if (play_chord_notes(note, got) != n) return 0;
    for (unsigned i = 0; i < n; i++)
        if (got[i] != want[i]) return 0;
    return 1;
}

static void test_chords(void)
{
    reset();
    CHECK(chord_is(60, 1, 60, 0, 0, 0));
    play_set_chord(PLAY_CHORD_TRIAD);
    CHECK(chord_is(62, 3, 62, 66, 69, 0));               /* major without a scale */
    play_set_chord(PLAY_CHORD_SEVENTH);
    CHECK(chord_is(60, 4, 60, 64, 67, 71));
    play_set_scale(PLAY_SCALE_MAJOR, 0);
    play_set_chord(PLAY_CHORD_TRIAD);
    CHECK(chord_is(60, 3, 60, 64, 67, 0));               /* I */
    CHECK(chord_is(62, 3, 62, 65, 69, 0));               /* ii */
    CHECK(chord_is(71, 3, 71, 74, 77, 0));               /* vii dim */
    CHECK(chord_is(61, 3, 60, 64, 67, 0));               /* snapped first */
    play_set_chord(PLAY_CHORD_SEVENTH);
    CHECK(chord_is(67, 4, 67, 71, 74, 77));              /* G7 */
    play_set_scale(PLAY_SCALE_MINOR, 9);
    CHECK(chord_is(57, 4, 57, 60, 64, 67));              /* Am7 */
    play_set_scale(PLAY_SCALE_DORIAN, 2);
    play_set_chord(PLAY_CHORD_TRIAD);
    CHECK(chord_is(67, 3, 67, 71, 74, 0));               /* IV major */
    play_set_scale(PLAY_SCALE_HARM_MIN, 0);
    CHECK(chord_is(67, 3, 67, 71, 74, 0));               /* V major */
    play_set_scale(PLAY_SCALE_PENTA_MAJ, 0);
    CHECK(chord_is(60, 3, 60, 64, 69, 0));               /* every other scale step */
    play_set_scale(PLAY_SCALE_MAJOR, 0);
    CHECK(chord_is(127, 1, 127, 0, 0, 0));               /* notes above 127 dropped */
    static const struct { unsigned type, n, a, b, c; } fixed[] = {
        { PLAY_CHORD_MAJ, 3, 4, 7, 0 }, { PLAY_CHORD_MIN, 3, 3, 7, 0 }, { PLAY_CHORD_SUS2, 3, 2, 7, 0 },
        { PLAY_CHORD_SUS4, 3, 5, 7, 0 }, { PLAY_CHORD_POWER, 3, 7, 12, 0 }, { PLAY_CHORD_MAJ7, 4, 4, 7, 11 },
        { PLAY_CHORD_MIN7, 4, 3, 7, 10 }, { PLAY_CHORD_DOM7, 4, 4, 7, 10 }, { PLAY_CHORD_MIN9, 4, 3, 10, 14 },
        { PLAY_CHORD_DIM, 3, 3, 6, 0 }, { PLAY_CHORD_AUG, 3, 4, 8, 0 }, { PLAY_CHORD_OCT, 2, 12, 0, 0 } };
    for (unsigned i = 0; i < sizeof fixed / sizeof *fixed; i++) {
        play_set_chord(fixed[i].type);
        CHECK(chord_is(62, fixed[i].n, 62, 62 + fixed[i].a, 62 + fixed[i].b, 62 + fixed[i].c));
    }
    play_set_scale(0, 0);
    play_set_chord(PLAY_CHORD_MEMORY);
    CHECK(chord_is(60, 1, 60, 0, 0, 0));                 /* nothing stored */
    const uint8_t mem[] = { 67, 52, 67, 55, 60, 72 };
    play_chord_memory(mem, 6);
    CHECK(chord_is(60, 4, 60, 63, 68, 75));
    play_chord_memory(mem, 0);
    CHECK(chord_is(60, 1, 60, 0, 0, 0));

    /* shared notes of two chords */
    reset();
    play_set_chord(PLAY_CHORD_MAJ);
    down(1, 60);
    down(2, 67);
    CHECK(sounding == 5);
    up(1);
    CHECK(sounding == 3 && is_on[0][67]);
    up(2);
    CHECK(!sounding && !play_busy());
    /* drum tracks: keys are raw; pads always are */
    play_set_scale(PLAY_SCALE_MAJOR, 0);
    play_set_drum_tracks(1u << 3);
    play_event(PLAY_KEYS, 0, 3, 37, 100);
    CHECK(sounding == 1 && is_on[3][37]);
    play_event(PLAY_PADS, 0, 0, 61, 100);
    CHECK(sounding == 2 && is_on[0][61]);
    play_release_all();
}

static void test_arp_modes(void)
{
    static const struct { unsigned mode; int want[9]; } t[] = {
        { PLAY_ARP_UP, { 60, 64, 67, 60, 64, 67, 60, 64, 67 } },
        { PLAY_ARP_DOWN, { 67, 64, 60, 67, 64, 60, 67, 64, 60 } },
        { PLAY_ARP_INCL, { 60, 64, 67, 67, 64, 60, 60, 64, 67 } },
        { PLAY_ARP_EXCL, { 60, 64, 67, 64, 60, 64, 67, 64, 60 } },
        { PLAY_ARP_ORDER, { 64, 60, 67, 64, 60, 67, 64, 60, 67 } } };
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
        reset();
        arp_on(t[i].mode, 12, 1, 50, 0);
        down(1, 64);
        down(2, 60);
        down(3, 67);
        CHECK(nev == 0 && play_busy());
        run(12 * 9);
        CHECK(seq_is(0, t[i].want, 9));
        up(1); up(2); up(3);
        CHECK(!sounding && !play_busy());
    }
    /* octaves, and notes above 127 */
    reset();
    arp_on(PLAY_ARP_UP, 8, 3, 50, 0);
    down(1, 60);
    down(2, 67);
    run(8 * 8);
    SEQ(0, 60, 67, 72, 79, 84, 91, 60, 67);
    play_release_all();
    reset();
    arp_on(PLAY_ARP_DOWN, 8, 4, 50, 0);
    down(1, 110);
    down(2, 120);
    run(8 * 5);
    SEQ(0, 122, 120, 110, 122, 120);
    play_release_all();
    /* one note */
    for (unsigned m = 0; m < PLAY_ARP_MODES; m++) {
        reset();
        arp_on(m, 8, 1, 50, 0);
        down(1, 50);
        run(8 * 4);
        SEQ(0, 50, 50, 50, 50);
        up(1);
        CHECK(!sounding && !play_busy());
    }
    /* whole chord */
    reset();
    arp_on(PLAY_ARP_REPEAT, 12, 2, 50, 0);
    down(1, 60);
    down(2, 64);
    run(12 * 3);
    SEQ(0, 60, 64, 72, 76, 60, 64);
    int ticks[16];
    list(0, 1, 0, ticks);
    CHECK(ticks[0] == 0 && ticks[1] == 0 && ticks[2] == 12 && ticks[4] == 24);
    play_release_all();
    /* random: only held notes, never twice in a row, all of them */
    reset();
    arp_on(PLAY_ARP_RANDOM, 8, 1, 50, 0);
    down(1, 60);
    down(2, 64);
    down(3, 67);
    run(8 * 200);
    int notes[512], seen[128] = { 0 };
    unsigned n = list(0, 1, notes, 0);
    CHECK(n == 200);
    for (unsigned i = 0; i < n; i++) {
        seen[notes[i]]++;
        if (i) CHECK(notes[i] != notes[i - 1]);
    }
    CHECK(seen[60] > 20 && seen[64] > 20 && seen[67] > 20 && seen[60] + seen[64] + seen[67] == 200);
    play_release_all();
}

static void test_arp_timing(void)
{
    static const unsigned rates[] = { 8, 12, 16, 24, 32, 48, 64, 96 };
    static const unsigned gates[] = { 5, 50, 100 };
    static const unsigned swings[] = { 0, 4, 12 };
    int on[64], off[64];
    for (unsigned r = 0; r < 8; r++)
        for (unsigned g = 0; g < 3; g++)
            for (unsigned w = 0; w < 3; w++) {
                unsigned rate = rates[r], sw = swings[w];
                reset();
                play_transport(1);
                swing = sw;
                arp_on(PLAY_ARP_UP, rate, 1, gates[g], 0);
                run(8);                             /* press off the grid, past the grace window */
                down(1, 60);
                run(rate * 9);
                up(1);
                unsigned n = list(0, 1, 0, on), m = list(0, 0, 0, off);
                CHECK(n >= 7 && m >= n - 1);
                for (unsigned i = 0; i < n; i++) {
                    unsigned s = (unsigned)on[i] / rate;
                    unsigned d = s & 1 ? rate == 24 ? sw : rate == 48 ? 2 * sw : 0 : 0;
                    CHECK(s == (8 + rate - 1) / rate + i);
                    CHECK((unsigned)on[i] == s * rate + d);
                }
                for (unsigned i = 0; i + 1 < n; i++) {
                    int len = off[i] - on[i], want = (int)(rate * gates[g] / 100);
                    if (want < 1) want = 1;
                    if (want > on[i + 1] - on[i]) want = on[i + 1] - on[i];
                    CHECK(len == want);
                }
            }
    /* running: a press waits for the grid, position 0 included */
    reset();
    play_transport(1);
    arp_on(PLAY_ARP_UP, 24, 1, 50, 0);
    down(1, 60);
    run(1);
    CHECK(list(0, 1, 0, on) == 1 && on[0] == 0);
    play_release_all();
    /* stopped: sounds on the next tick, keeps the rate from there */
    reset();
    next_tick = 1003;
    run(4);
    arp_on(PLAY_ARP_UP, 24, 1, 50, 0);
    down(1, 60);
    run(73);
    CHECK(list(0, 1, 0, on) == 4 && on[0] == 1007 && on[1] == 1031 && on[3] == 1079);
    /* adding and removing keys keeps the grid */
    down(2, 64);
    run(24);
    up(1);
    run(24);
    CHECK(list(0, 1, 0, on) == 6 && on[4] == 1103 && on[5] == 1127);
    up(2);
    CHECK(!play_busy() && !sounding);
    /* a new first key starts its own grid again */
    run(7);
    unsigned from = nev;
    down(1, 60);
    run(1);
    CHECK(list(from, 1, 0, on) == 1 && on[0] == now);
    /* stopping the sequencer with keys held carries on from the next tick */
    play_transport(1);
    run(30);
    play_transport(0);
    from = nev;
    run(25);
    CHECK(list(from, 1, 0, on) == 2 && on[0] == now - 24 && on[1] == now);
    play_release_all();
}

static void test_arp_changes(void)
{
    reset();
    arp_on(PLAY_ARP_UP, 8, 1, 50, 0);
    down(1, 60);
    down(2, 67);
    run(8);                                 /* 60 */
    down(3, 64);                            /* added: comes next */
    run(16);
    SEQ(0, 60, 64, 67);
    unsigned from = nev;
    run(8);                                 /* 60 */
    up(1);
    down(4, 72);
    run(32);
    SEQ(from, 60, 64, 67, 72, 64);
    from = nev;
    up(2);                                  /* 67 gone; after 64 comes 72 */
    run(24);
    SEQ(from, 72, 64, 72);
    play_release_all();
    /* order mode appends */
    reset();
    arp_on(PLAY_ARP_ORDER, 8, 2, 50, 0);
    down(1, 64);
    down(2, 60);
    run(16);
    down(3, 62);
    run(40);
    SEQ(0, 64, 60, 62, 76, 72, 74, 64);
    play_release_all();
}

static void test_latch(void)
{
    reset();
    arp_on(PLAY_ARP_UP, 8, 1, 50, 1);
    down(1, 60);
    down(2, 64);
    up(1);
    up(2);
    run(32);
    SEQ(0, 60, 64, 60, 64);
    CHECK(play_busy());
    unsigned from = nev;
    down(3, 70);                            /* replaces */
    down(4, 72);                            /* adds */
    run(32);
    SEQ(from, 70, 72, 70, 72);
    up(3);
    from = nev;
    run(16);                                /* 4 still down: 70 stays */
    SEQ(from, 70, 72);
    up(4);
    run(4);
    down(1, 50);                            /* same grid */
    int on[8];
    from = nev;
    run(16);
    CHECK(list(from, 1, 0, on) == 2 && on[0] % 8 == 0);
    SEQ(from, 50, 50);
    up(1);
    arp_on(PLAY_ARP_UP, 8, 1, 50, 0);       /* latch off */
    CHECK(!play_busy() && !sounding);
    arp_on(PLAY_ARP_UP, 8, 1, 50, 1);
    down(1, 50);
    up(1);
    run(3);
    arp_off();
    CHECK(!play_busy() && !sounding);
    /* latch off keeps what is still down */
    arp_on(PLAY_ARP_UP, 8, 1, 50, 1);
    down(1, 50);
    down(2, 55);
    up(1);
    arp_on(PLAY_ARP_UP, 8, 1, 50, 0);
    from = nev;
    run(16);
    SEQ(from, 55, 55);
    up(2);
    CHECK(!play_busy() && !sounding);
}

static void test_chord_arp(void)
{
    reset();
    play_set_scale(PLAY_SCALE_MAJOR, 0);
    play_set_chord(PLAY_CHORD_TRIAD);
    arp_on(PLAY_ARP_UP, 8, 1, 50, 0);
    down(1, 60);
    down(2, 64);                            /* E G B: E and G shared */
    run(48);
    SEQ(0, 60, 64, 67, 71, 60, 64);
    unsigned from = nev;
    play_set_chord(PLAY_CHORD_OFF);         /* held keys carry on */
    run(24);
    SEQ(from, 60, 64, 60);
    play_release_all();
}

static void test_mode_changes(void)
{
    reset();
    down(1, 60);
    arp_on(PLAY_ARP_UP, 8, 1, 50, 0);       /* direct note ends, arp takes over at once */
    CHECK(!sounding && play_busy());
    run(1);
    CHECK(sounding == 1 && is_on[0][60]);
    arp_off();                              /* sounds directly again */
    CHECK(sounding == 1 && is_on[0][60]);
    run(100);
    CHECK(sounding == 1);
    unsigned from = nev;
    play_set_chord(PLAY_CHORD_MAJ);
    CHECK(sounding == 3);
    play_set_chord(PLAY_CHORD_MAJ);
    CHECK(sounding == 3 && nev == from + 4);    /* no retrigger without a change */
    play_set_scale(PLAY_SCALE_MAJOR, 1);    /* C is in Db major */
    CHECK(sounding == 3 && nev == from + 4);
    play_set_scale(PLAY_SCALE_MAJOR, 2);    /* C is not in D major */
    CHECK(sounding == 3 && is_on[0][59]);
    up(1);
    CHECK(!sounding && !play_busy());

    reset();
    play_set_drum_tracks(1);
    down(1, 36);
    play_event(PLAY_PADS, 1, 1, 40, 70);
    CHECK(sounding == 2);
    play_set_repeat(24, 50);
    CHECK(!sounding);
    run(1);
    CHECK(sounding == 2);
    play_set_repeat(0, 50);
    CHECK(sounding == 2);
    run(100);
    CHECK(sounding == 2);
    up(1);
    play_event(PLAY_PADS, 1, 1, 0, 0);
    CHECK(!sounding && !play_busy());
}

static void test_repeat(void)
{
    static const unsigned rates[] = { 8, 12, 16, 24, 32, 48, 64, 96 };
    int on[64], off[64];
    for (unsigned r = 0; r < 8; r++)
        for (unsigned at = 1; at <= rates[r]; at++) {       /* press at every phase */
            unsigned rate = rates[r];
            reset();
            play_transport(1);
            play_set_repeat(rate, 50);
            run(at);                                        /* last tick: at - 1 */
            play_event(PLAY_PADS, 0, 0, 36, 90);
            CHECK(sounding == 1 && nev == 1);               /* at once */
            run(rate * 4);
            play_event(PLAY_PADS, 0, 0, 0, 0);
            CHECK(!sounding && !play_busy());
            unsigned n = list(0, 1, 0, on);
            list(0, 0, 0, off);
            unsigned grid = (at + rate - 1) / rate * rate;
            unsigned since = grid - (at - 1);
            unsigned first = since * 4 < rate ? grid + rate : grid;
            CHECK(n >= 3 && (unsigned)on[1] == first);
            for (unsigned i = 2; i < n; i++) CHECK((unsigned)(on[i] - on[i - 1]) == rate);
            for (unsigned i = 0; i + 1 < n; i++) CHECK(off[i] <= on[i + 1] && off[i] > on[i] - 1);
        }
    /* stopped: its own grid from the press */
    reset();
    next_tick = 501;
    run(1);
    play_set_repeat(24, 100);
    play_event(PLAY_PADS, 0, 0, 36, 90);
    run(72);
    CHECK(list(0, 1, 0, on) == 4 && on[1] == 525 && on[2] == 549 && on[3] == 573);
    play_release_all();
    /* swing */
    reset();
    play_transport(1);
    swing = 8;
    play_set_repeat(24, 50);
    play_event(PLAY_PADS, 0, 0, 36, 90);
    run(100);
    CHECK(list(0, 1, 0, on) >= 5 && on[1] == 32 && on[2] == 48 && on[3] == 80 && on[4] == 96);
    play_release_all();
    /* velocity follows pressure */
    reset();
    play_set_repeat(12, 50);
    play_event(PLAY_PADS, 0, 2, 36, 90);
    run(13);
    CHECK(ev[nev - 1].vel == 90 && ev[nev - 1].track == 2);
    play_pressure(PLAY_PADS, 0, 33);
    run(12);
    CHECK(ev[nev - 1].vel == 33);
    play_pressure(PLAY_PADS, 0, 0);
    run(12);
    CHECK(ev[nev - 1].vel == 90);
    play_release_all();
    /* keys repeat on drum tracks only, and repeat wins over the arp there */
    reset();
    play_set_repeat(12, 50);
    play_set_drum_tracks(1u << 1);
    arp_on(PLAY_ARP_UP, 48, 1, 50, 0);
    play_event(PLAY_KEYS, 0, 1, 36, 90);
    CHECK(sounding == 1);
    run(48);
    CHECK(list(0, 1, 0, 0) == 5);
    up(0);
    down(0, 60);
    CHECK(!sounding);                       /* melodic track: arp */
    play_release_all();
    /* two pads on the same note: one hit per step */
    reset();
    play_transport(1);
    play_set_repeat(24, 100);
    play_event(PLAY_PADS, 0, 0, 36, 90);
    play_event(PLAY_PADS, 1, 0, 36, 90);
    CHECK(nev == 1);
    run(97);
    CHECK(list(0, 1, 0, 0) == 5);
    play_event(PLAY_PADS, 0, 0, 0, 0);
    CHECK(sounding == 1);
    play_event(PLAY_PADS, 1, 0, 0, 0);
    CHECK(!sounding && !play_busy());
}

static unsigned step_at(unsigned s, unsigned rate, unsigned sw)
{
    return s * rate + (s & 1 ? rate == 24 ? sw : rate == 48 ? 2 * sw : 0 : 0);
}
static unsigned step_of(unsigned t, unsigned rate, unsigned sw)    /* last step at or before t */
{
    unsigned s = t / rate;
    return step_at(s, rate, sw) > t ? s - 1 : s;
}
static unsigned window_of(unsigned rate) { return rate / 4 > 6 ? 6 : rate / 4; }
static int gate_of(unsigned rate, unsigned pct, int room)
{
    int g = (int)(rate * pct / 100);
    if (g > room) g = room;
    return g < 1 ? 1 : g;
}

static const unsigned all_rates[] = { 8, 12, 16, 24, 32, 48, 64, 96 };

static void test_grace(void)
{
    static const unsigned swings[] = { 0, 2, 4, 6, 8, 12 }, gates[] = { 5, 50, 100 };
    int on[64], off[64];
    for (unsigned r = 0; r < 8; r++)
        for (unsigned w = 0; w < 6; w++)
            for (unsigned g = 0; g < 3; g++)
                for (unsigned at = 1; at <= 4 * all_rates[r]; at++)    /* every press phase */
                    for (int tap = 0; tap < 2; tap++) {
                        unsigned rate = all_rates[r], sw = swings[w], pct = gates[g];
                        unsigned s = step_of(at - 1, rate, sw);
                        int late = at - 1 - step_at(s, rate, sw) <= window_of(rate);
                        unsigned first = late ? at : step_at(s + 1, rate, sw);
                        unsigned fs = step_of(first, rate, sw);
                        reset();
                        play_transport(1);
                        swing = sw;
                        arp_on(PLAY_ARP_UP, rate, 1, pct, 0);
                        run(at);
                        down(1, 60);
                        if (tap) up(1);
                        CHECK(nev == 0 && play_busy());
                        run(rate * 4);
                        unsigned n = list(0, 1, 0, on), m = list(0, 0, 0, off);
                        if (tap) {
                            CHECK(n == 1 && m == 1 && !play_busy() && !sounding);
                            CHECK((unsigned)on[0] == first);
                            CHECK(off[0] - on[0] == gate_of(rate, pct, (int)(step_at(fs + 1, rate, sw) - first)));
                        } else {
                            CHECK(n >= 3 && m >= n - 1);
                            CHECK((unsigned)on[0] == first);
                            for (unsigned i = 1; i < n; i++) CHECK((unsigned)on[i] == step_at(fs + i, rate, sw));
                            for (unsigned i = 0; i + 1 < n; i++)
                                CHECK(off[i] - on[i] == gate_of(rate, pct, (int)(step_at(fs + i + 1, rate, sw)) - on[i]));
                            up(1);
                            CHECK(!play_busy() && !sounding);
                        }
                    }
    /* no doubled step: released and pressed again inside the window */
    for (unsigned r = 0; r < 8; r++)
        for (unsigned late_first = 0; late_first < 2; late_first++) {
            unsigned rate = all_rates[r];
            reset();
            play_transport(1);
            arp_on(PLAY_ARP_UP, rate, 1, 50, 0);
            if (late_first) run(rate + 1);
            down(1, 60);
            if (!late_first) run(rate + 1);
            else run(1);
            unsigned from = nev;
            CHECK(list(0, 1, 0, on) == (late_first ? 1u : 2u));
            up(1);
            down(1, 62);
            run(1);
            CHECK(list(from, 1, 0, on) == 0);
            run(rate * 2);
            CHECK(list(from, 1, 0, on) == 2 && on[0] == (int)rate * 2 && on[1] == (int)rate * 3);
            play_release_all();
        }
    /* a restarted transport forgets the old grid points */
    reset();
    play_transport(1);
    arp_on(PLAY_ARP_UP, 24, 1, 50, 0);
    down(1, 60);
    run(1);
    up(1);
    play_transport(0);
    play_transport(1);
    next_tick = 0;
    down(1, 60);                        /* before tick 0: simply on the grid */
    unsigned from = nev;
    run(1);
    CHECK(list(from, 1, 0, on) == 1 && on[0] == 0);
    play_release_all();
}

static void test_taps(void)
{
    int on[64], off[64];
    for (unsigned r = 0; r < 8; r++) {      /* stopped */
        unsigned rate = all_rates[r];
        reset();
        next_tick = 700;
        run(5);
        arp_on(PLAY_ARP_UP, rate, 1, 50, 0);
        down(1, 60);
        up(1);
        CHECK(play_busy() && nev == 0);
        run(1);
        CHECK(sounding == 1 && ev[0].t == 705);
        play_event(PLAY_PADS, 0, 1, 40, 90);    /* other input does not cut the tap */
        play_event(PLAY_PADS, 0, 0, 0, 0);
        CHECK(sounding == 1);
        run(rate * 3);
        CHECK(list(0, 1, 0, on) == 2 && list(0, 0, 0, off) == 2 && off[1] == 705 + (int)rate / 2);
        CHECK(!play_busy() && !sounding);
        down(1, 60);                            /* release all cancels a tap */
        up(1);
        play_release_all();
        unsigned before = nev;
        run(rate * 2);
        CHECK(nev == before && !play_busy());
    }
    /* two keys tapped: one step */
    reset();
    arp_on(PLAY_ARP_UP, 24, 1, 50, 0);
    down(1, 64);
    down(2, 60);
    up(1);
    up(2);
    run(100);
    SEQ(0, 60);
    CHECK(list(0, 1, 0, 0) == 1 && !play_busy());
    /* a held key carries on after a tapped one had the first step */
    reset();
    arp_on(PLAY_ARP_UP, 8, 1, 50, 0);
    down(1, 60);
    down(2, 67);
    up(1);
    run(24);
    SEQ(0, 60, 67, 67);
    up(2);
    CHECK(!play_busy() && !sounding);
    /* tapped while already stepping: not queued */
    reset();
    arp_on(PLAY_ARP_UP, 8, 1, 50, 0);
    down(1, 60);
    run(2);
    down(2, 67);
    up(2);
    run(24);
    SEQ(0, 60, 60, 60, 60);
    play_release_all();
    /* settings changed while a tap waits */
    reset();
    play_transport(1);
    run(10);
    arp_on(PLAY_ARP_UP, 24, 1, 50, 0);
    down(1, 60);
    up(1);
    arp_on(PLAY_ARP_DOWN, 24, 1, 80, 0);
    CHECK(play_busy());
    run(100);
    CHECK(list(0, 1, 0, on) == 1 && on[0] == 24 && !play_busy() && !sounding);
    down(1, 60);
    up(1);
    arp_off();
    unsigned before = nev;
    run(100);
    CHECK(nev == before && !play_busy());
    /* latched and not yet heard, then latch off */
    arp_on(PLAY_ARP_UP, 24, 1, 50, 1);
    down(1, 60);
    up(1);
    arp_on(PLAY_ARP_UP, 24, 1, 50, 0);
    run(100);
    CHECK(nev == before && !play_busy() && !sounding);    /* latch off drops it */
}

static uint32_t rng = 12345;
static unsigned rnd(unsigned n) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng % n; }

/* Running arp with random presses, releases and taps: never two steps for one
 * grid point, never later than the window, never past the next step. */
static void test_random_grace(void)
{
    static const unsigned swings[] = { 0, 2, 4, 6, 8, 12 };
    for (unsigned round = 0; round < 600; round++) {
        unsigned rate = all_rates[rnd(8)], sw = swings[rnd(6)], pct = 5 + rnd(96);
        reset();
        play_transport(1);
        swing = sw;
        arp_on(PLAY_ARP_UP, rate, 1 + rnd(2), pct, 0);
        int previous = -1;
        unsigned limit = 0;
        for (unsigned i = 0; i < 2000; i++) {
            unsigned what = rnd(10), id = rnd(3);
            if (what == 0) down(id, 60 + id);
            else if (what == 1) up(id);
            else if (what == 2) down(id, 60 + id), up(id);
            unsigned from = nev;
            run(1 + (rnd(4) ? 0 : rnd(rate)));
            for (unsigned k = from; k < nev; k++) {
                unsigned t = (unsigned)ev[k].t;
                if (ev[k].vel) {
                    unsigned s = step_of(t, rate, sw);
                    CHECK((int)s > previous);
                    CHECK(t - step_at(s, rate, sw) <= window_of(rate) + 1);
                    previous = (int)s;
                    limit = step_at(s + 1, rate, sw);
                } else CHECK(t <= limit);
            }
            nev = 0;
        }
        for (unsigned id = 0; id < 3; id++) up(id);
        run(300);
        CHECK(!play_busy() && !sounding);
    }
}

static void test_random(void)
{
    static const unsigned rates[] = { 8, 12, 16, 24, 32, 48, 64, 96 };
    for (unsigned round = 0; round < 300; round++) {
        reset();
        uint8_t held[PLAY_SOURCES][64] = { 0 };
        int latch = 0;
        unsigned keys = round & 1 ? 40 : 6;
        for (unsigned step = 0; step < 3000; step++) {
            unsigned what = rnd(100), s = rnd(PLAY_SOURCES), id = rnd(keys);
            if (what < 20) {
                play_event((enum play_source)s, id, rnd(3), rnd(4) ? 48 + rnd(16) : rnd(128), 1 + rnd(127));
                held[s][id] = 1;
            } else if (what < 40) {
                play_event((enum play_source)s, id, 0, 0, 0);
                held[s][id] = 0;
            } else if (what == 40) play_set_scale(rnd(PLAY_SCALES), rnd(12));
            else if (what == 41) play_set_chord(rnd(PLAY_CHORDS));
            else if (what == 42) {
                latch = rnd(2);
                play_set_arp(&(struct play_arp){ (uint8_t)rnd(2), (uint8_t)rnd(PLAY_ARP_MODES), (uint8_t)rates[rnd(8)],
                                                 (uint8_t)(1 + rnd(4)), (uint8_t)rnd(101), (uint8_t)latch });
            } else if (what == 43) play_set_repeat(rnd(2) ? 0 : rates[rnd(8)], rnd(101));
            else if (what == 44) play_set_drum_tracks(rnd(8));
            else if (what == 45) {
                uint8_t mem[5];
                for (unsigned i = 0; i < 5; i++) mem[i] = (uint8_t)rnd(128);
                play_chord_memory(mem, rnd(6));
            } else if (what == 46) play_transport(rnd(2));
            else if (what == 47) play_pressure((enum play_source)s, id, rnd(128));
            else if (what == 48 && !rnd(10)) {
                play_release_all();
                memset(held, 0, sizeof held);
                CHECK(!sounding && !play_busy());
            } else {
                swing = rnd(13);
                run(1 + rnd(30));
            }
            nev = 0;
            if (!play_busy()) CHECK(!sounding);
        }
        for (unsigned s = 0; s < PLAY_SOURCES; s++)
            for (unsigned id = 0; id < 64; id++)
                if (held[s][id]) play_event((enum play_source)s, id, 0, 0, 0);
        run(400);                           /* pending taps play out */
        if (!latch) CHECK(!play_busy() && !sounding);
        arp_off();
        run(400);
        CHECK(!play_busy() && !sounding);
    }
}

int main(void)
{
    test_direct();
    test_scales();
    test_chords();
    test_arp_modes();
    test_arp_timing();
    test_arp_changes();
    test_latch();
    test_chord_arp();
    test_mode_changes();
    test_repeat();
    test_grace();
    test_taps();
    test_random_grace();
    test_random();
    printf("seqadv play: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
