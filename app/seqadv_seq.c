/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SeqAdv sequencer engine v2. The behaviour is specified in seqadv_seq.h.
 * No allocation, no I/O. */
#include "seqadv_seq.h"
#include <string.h>

/* Build.ps1 compiles new units at -O2; ask the firmware compiler for size here. */
#if defined(__clang__) && !defined(FM1_OPEN_WEB)
#define SEQ_SMALL __attribute__((minsize))
#else
#define SEQ_SMALL
#endif

/* Host measurement of the work done per tick: loop iterations. */
#ifdef SEQ_COUNT_OPS
uint32_t seq_ops;
#define OP() (++seq_ops)
#else
#define OP() ((void)0)
#endif

/*
 * Project stream v1
 * =================
 * Little endian, no padding. Sections follow each other in this order.
 *
 * Header, 16 bytes
 *    0  4  magic "SQPJ"
 *    4  1  version = 1
 *    5  1  flags: bit 0 free mode, bit 1 song mode on, bit 2 song looped (others 0)
 *    6  1  swing setting 0..5
 *    7  1  change mode 0..2 (NOW, BAR, END)
 *    8  1  mute quantise 0..3 (INSTANT, STEP, BEAT, BAR)
 *    9  1  clock ports 0..7
 *   10  1  record grid in ticks: 0 8 12 16 24 32 48
 *   11  1  record strength 0..100
 *   12  1  song length n, 0..64
 *   13  1  0
 *   14  2  pattern record count p, 0..256
 * Current sequence of tracks 0..15: 16 bytes, each 0..15
 * Tracks 0..15, 20 bytes each
 *    0  1  channel 0..15
 *    1  1  ports 0..7 (bit 0 DIN, 1 USB, 2 BLE)
 *    2  1  flags: bit 0 muted, 1 drum, 2 no transpose
 *    3  1  colour 0..15
 *    4  1  pad base note 0..127
 *    5  1  arp (UI data, any value)
 *    6  2  lane mutes
 *    8 12  name: printable ASCII 32..126, padded with 0 (no terminator when 12 long)
 * Scenes 0..15: 16 x 16 bytes, byte [scene][track] = sequence 0..15
 * Song: n x { scene 0..15, repeats 1..99 }
 * Patterns: p records, strictly ascending by (sequence * 16 + track). Patterns
 * that are not listed are empty, 16 steps, rate 24.
 *    0  1  track 0..15
 *    1  1  sequence 0..15
 *    2  1  length 1..128
 *    3  1  rate: 96 64 48 32 24 16 12 8
 *    4  2  event count c
 *    6  c x 6 bytes, sorted by step; within a step all locks, then all notes:
 *            0 step 0..127 (may lie beyond the length: kept, not played)
 *            1 note 0..127, or 128 + slot (slot 0..39) for a lock
 *            2 note: velocity 1..127; lock: value 0..127
 *            3 note: gate code 0..255; lock: 0
 *            4 note: bits 0..5 nudge + 32 (nudge -24..23), bits 6..7 ratchet - 1
 *              lock: tick offset 0..95
 *            5 note: condition 0..117 (SEQ_COND_*); lock: bit 0 REVERT
 *         At most 16 notes per step, each pitch once; at most 64 locks per step,
 *         each (slot, offset) once. All records together hold at most 12288 events.
 * Nothing follows the last record.
 */

#define NIL SEQ_NIL
#define NOTHING (-1000)
enum { RATE_DEFAULT = 24, LENGTH_DEFAULT = 16, MIN_REC_GATE = 12, REC_HELD = 32, REC_MOVES = 8 };
enum { FRESH = 0x80 };

struct head { uint16_t prev, cur, nxt; uint8_t pos, st, sw, sw_next, first; };
struct voice { uint16_t left; uint8_t note, channel, ports, track, velocity, hits, wait, gap, len; };
struct player {
    struct head h, loop;        /* loop: the head at the start of a beat repeat */
    uint32_t origin, loops;
    uint32_t revert[2];         /* slots waiting to go back to their base value */
    uint8_t pos, st;            /* real position (h differs during beat repeat) */
    uint8_t cur, chain_on, chain_first, chain_last;
    int8_t queued;
    uint8_t mute_pending, pre;
};
struct held { uint8_t used, track, sq, step, note; uint32_t start; };
struct move { uint8_t used, track, slot, value; uint16_t id; uint32_t written, moved; };

static struct seq_event pool[SEQ_EVENTS];
static struct seq_pattern pat[SEQ_SEQUENCES][SEQ_TRACKS];
static struct seq_track tracks[SEQ_TRACKS];
static struct player play[SEQ_TRACKS];
static struct voice voice[SEQ_VOICES];
static uint8_t taken[16][16];       /* one bit per (channel, note) owned by a voice */
static uint8_t erase_map[SEQ_TRACKS][16];
static uint8_t scenes[SEQ_SCENES][SEQ_TRACKS];
static struct seq_song_entry song[SEQ_SONG];
static struct held held[REC_HELD];
static struct move moves[REC_MOVES];
static const struct seq_out *out;

static uint16_t free_head, pool_top, free_count, dirty, loop_dirty, erase_all, fresh_tracks;
/* Undo store: a list of header records taken from the pool, one per stored
 * pattern. A header uses the event fields as: next = next header, note =
 * pattern number, velocity/gate = first event, cond = 1 when the gesture
 * changed length/rate, which are then in timing/step. */
static uint16_t undo_first, undo_used, held_tracks;
static uint8_t undo_map[SEQ_SEQUENCES * SEQ_TRACKS / 8];
static uint8_t undo_pending, undo_dead;     /* a new gesture was announced; this one has no undo */
static uint8_t running, free_mode, change_mode, quantise, swing, clock_ports, filling;
static uint8_t song_count, song_pos, song_rep, song_on, song_looped, rec_grid, rec_strength, br_length;
static int8_t song_jump, transpose;
static uint32_t tick, br_anchor, revision, rng = 0x2545f491U;

static const uint8_t swing_ticks[SEQ_SWINGS] = {0, 2, 4, 6, 8, 12};
static const uint8_t swing_percent[SEQ_SWINGS] = {50, 54, 58, 62, 66, 75};
static const uint16_t quantise_ticks[SEQ_MUTE_MODES] = {1, SEQ_STEP_TICKS, SEQ_PPQN, SEQ_BAR_TICKS};

static SEQ_SMALL int clampi(int v, int low, int high) { return v < low ? low : v > high ? high : v; }
static unsigned step_of(unsigned id) { return pool[id].step & 127U; }
static int is_lock(const struct seq_event *e) { return e->note >= 128; }
static int valid(unsigned tr, unsigned sq) { return tr < SEQ_TRACKS && sq < SEQ_SEQUENCES; }
static int rate_ok(unsigned r) { return r == 96 || r == 64 || r == 48 || r == 32 || r == 24 || r == 16 || r == 12 || r == 8; }
static int grid_ok(unsigned g) { return g == 0 || g == 8 || g == 12 || g == 16 || g == 24 || g == 32 || g == 48; }
static struct seq_pattern *playing(unsigned t) { return &pat[play[t].cur][t]; }
static unsigned span_of(const struct seq_pattern *p) { return (unsigned)p->length * p->rate; }

unsigned seq_gate_ticks(unsigned code)
{
    if (code > 255) code = 255;
    return !code ? 1 : code <= 96 ? code : 96U + (code - 96U) * 12U;
}
SEQ_SMALL unsigned seq_gate_code(unsigned ticks)
{
    if (ticks <= 96) return ticks ? ticks : 1;
    unsigned code = ticks > 2004 ? 255 : 96U + (ticks - 96U + 6U) / 12U;
    return code;
}

/* ---- Pool and lists ---- */
static SEQ_SMALL void release_event(unsigned id)
{
    for (unsigned i = 0; i < REC_MOVES; ++i) if (moves[i].id == id) moves[i].id = NIL;
    memset(&pool[id], 0, sizeof pool[id]);
    pool[id].next = free_head; free_head = (uint16_t)id; ++free_count;
}
static SEQ_SMALL void free_chain(unsigned id)
{
    for (unsigned next; id != NIL; id = next) { OP(); next = pool[id].next; release_event(id); }
}
static SEQ_SMALL void free_list(struct seq_pattern *p)
{
    free_chain(p->head);
    p->head = NIL; p->count = 0;
}
static unsigned header_list(unsigned h) { return pool[h].velocity | ((unsigned)pool[h].gate << 8); }
static void set_header_list(unsigned h, unsigned id) { pool[h].velocity = (uint8_t)id; pool[h].gate = (uint8_t)(id >> 8); }
static SEQ_SMALL void drop_undo(void)
{
    for (unsigned h = undo_first, next; h != NIL; h = next) {
        next = pool[h].next;
        free_chain(header_list(h));
        release_event(h);
    }
    undo_first = NIL; undo_used = 0; undo_dead = 1;
    memset(undo_map, 0, sizeof undo_map);
}
/* Make room for n more events, at the cost of the undo copy. */
static SEQ_SMALL int reserve(unsigned n)
{
    if (free_count < n && undo_used) drop_undo();
    return free_count >= n;
}
static SEQ_SMALL unsigned alloc_event(void)
{
    if (!reserve(1)) return NIL;
    unsigned id = free_head;
    if (id == NIL) id = pool_top++;         /* never used yet: no list to build at init */
    else free_head = pool[id].next;
    --free_count;
    return id;
}
static SEQ_SMALL void link_after(struct seq_pattern *p, unsigned prev, unsigned id)
{
    if (prev == NIL) { pool[id].next = p->head; p->head = (uint16_t)id; }
    else { pool[id].next = pool[prev].next; pool[prev].next = (uint16_t)id; }
    ++p->count;
}
static SEQ_SMALL void unlink_after(struct seq_pattern *p, unsigned prev, unsigned id)
{
    if (prev == NIL) p->head = pool[id].next; else pool[prev].next = pool[id].next;
    --p->count;
    release_event(id);
}
/* First event at or after a step; *prev is the one before it. */
static SEQ_SMALL unsigned seek(const struct seq_pattern *p, unsigned step, unsigned *prev)
{
    unsigned id = p->head, before = NIL;
    while (id != NIL && step_of(id) < step) { OP(); before = id; id = pool[id].next; }
    if (prev) *prev = before;
    return id;
}
/* Every change of pattern content goes through here. */
static SEQ_SMALL void touch(unsigned tr, unsigned sq)
{
    ++revision;
    if (play[tr].cur == sq) dirty |= (uint16_t)(1U << tr);
}

/* Copy a list, adding `shift` to the steps, after *tail. The caller has reserved the events. */
static SEQ_SMALL void append_copy(struct seq_pattern *to, unsigned *tail, unsigned from, unsigned count, unsigned shift)
{
    for (; count--; from = pool[from].next) {
        unsigned id = alloc_event();
        OP();
        pool[id] = pool[from];
        pool[id].step = (uint8_t)((pool[from].step & 127U) + shift);
        link_after(to, *tail, id);
        *tail = id;
    }
}
static SEQ_SMALL void copy_pattern(struct seq_pattern *to, const struct seq_pattern *from)
{
    unsigned tail = NIL;
    to->head = NIL; to->count = 0; to->length = from->length; to->rate = from->rate;
    append_copy(to, &tail, from->head, from->count, 0);
}
/* Copy on write: called before the first change of a pattern in a gesture. */
static SEQ_SMALL void keep(unsigned tr, unsigned sq)
{
    if (undo_pending) { drop_undo(); undo_pending = 0; undo_dead = 0; }
    unsigned n = sq * SEQ_TRACKS + tr, bit = 1U << (n & 7U);
    if (undo_dead || (undo_map[n >> 3] & bit)) return;
    const struct seq_pattern *p = &pat[sq][tr];
    if (free_count < p->count + 1U) { drop_undo(); return; }
    unsigned h = alloc_event();
    struct seq_pattern copy;
    copy_pattern(&copy, p);
    pool[h].next = undo_first; pool[h].note = (uint8_t)n; pool[h].cond = 0;
    set_header_list(h, copy.head);
    undo_first = (uint16_t)h; undo_used = (uint16_t)(undo_used + p->count + 1U);
    undo_map[n >> 3] |= (uint8_t)bit;
}
/* Called before a copy or a doubling changes length or rate. */
static SEQ_SMALL void keep_shape(unsigned tr, unsigned sq)
{
    keep(tr, sq);
    for (unsigned h = undo_first; h != NIL; h = pool[h].next) {
        struct seq_event *e = &pool[h];
        if (e->note != sq * SEQ_TRACKS + tr) continue;
        if (!e->cond) { e->cond = 1; e->timing = pat[sq][tr].length; e->step = pat[sq][tr].rate; }
        break;
    }
}

/* ---- Outputs and voices ---- */
static SEQ_SMALL void note_message(unsigned status, const struct voice *v, unsigned velocity)
{
    uint8_t m[3] = {(uint8_t)(status | v->channel), v->note, (uint8_t)velocity};
    if (v->ports) out->midi(v->ports, m, 3);
}
static SEQ_SMALL void realtime(uint8_t byte) { if (clock_ports) out->midi(clock_ports, &byte, 1); }
static int voice_used(const struct voice *v) { return v->left || v->hits; }
static SEQ_SMALL void voice_end(struct voice *v)
{
    if (v->left) note_message(0x80, v, 0);
    v->left = 0; v->hits = 0;
    taken[v->channel][v->note >> 3] &= (uint8_t)~(1U << (v->note & 7U));
}
/* note < 0: every note of the track. */
static SEQ_SMALL void release_voices(unsigned t, int note)
{
    for (unsigned i = 0; i < SEQ_VOICES; ++i) {
        struct voice *v = &voice[i];
        if (voice_used(v) && v->track == t && (note < 0 || v->note == note)) voice_end(v);
    }
}
static SEQ_SMALL void release_all(void)
{
    for (unsigned i = 0; i < SEQ_VOICES; ++i)
        if (voice_used(&voice[i])) voice_end(&voice[i]);
}
static SEQ_SMALL void voice_start(unsigned t, unsigned note, unsigned velocity, unsigned gate, unsigned hits, unsigned rate)
{
    unsigned channel = tracks[t].channel, bit = 1U << (note & 7U);
    struct voice *slot = NULL, *shortest = NULL;
    unsigned best = ~0U;
    if (taken[channel][note >> 3] & bit)
        for (unsigned i = 0; i < SEQ_VOICES; ++i) {
            struct voice *v = &voice[i];
            OP();
            if (voice_used(v) && v->note == note && v->channel == channel) voice_end(v);
        }
    for (unsigned i = 0; i < SEQ_VOICES; ++i) {
        struct voice *v = &voice[i];
        OP();
        if (!voice_used(v)) { slot = v; break; }
        unsigned life = v->hits ? (unsigned)(v->hits - 1U) * v->gap + v->wait + v->len : v->left;
        if (life < best) { best = life; shortest = v; }
    }
    if (!slot) { slot = shortest; voice_end(slot); }
    slot->note = (uint8_t)note; slot->channel = (uint8_t)channel; slot->ports = tracks[t].ports;
    slot->track = (uint8_t)t; slot->velocity = (uint8_t)velocity; slot->hits = 0;
    if (hits > 1) {
        unsigned gap = rate / hits;
        if (gate >= gap) gate = gap - 1U;
        if (!gate) gate = 1;
        slot->hits = (uint8_t)(hits - 1U); slot->gap = slot->wait = (uint8_t)gap; slot->len = (uint8_t)gate;
    }
    slot->left = (uint16_t)gate;
    taken[channel][note >> 3] |= (uint8_t)bit;
    note_message(0x90, slot, velocity);
}

/* ---- Lock reverts, recorded movements ---- */
static SEQ_SMALL void send_control(unsigned t, unsigned slot, int value)
{
    if (out->control) out->control(t, slot, value);
}
static SEQ_SMALL void send_reverts(unsigned t, const uint32_t keep[2])
{
    for (unsigned w = 0; w < 2; ++w) {
        uint32_t bits = play[t].revert[w] & ~(keep ? keep[w] : 0U);
        play[t].revert[w] &= ~bits;
        for (unsigned b = 0; bits; ++b, bits >>= 1)
            if (bits & 1U) send_control(t, w * 32U + b, -1);
    }
}
static SEQ_SMALL struct move *find_move(unsigned t, unsigned slot)
{
    for (unsigned i = 0; i < REC_MOVES; ++i)
        if (moves[i].used && moves[i].track == t && moves[i].slot == slot) return &moves[i];
    return NULL;
}
static SEQ_SMALL void end_moves(unsigned t)
{
    for (unsigned i = 0; i < REC_MOVES; ++i) if (moves[i].track == t) moves[i].used = 0;
}

/* ---- Positions and cursors ---- */
static SEQ_SMALL unsigned time_in_pattern(unsigned t, uint32_t time)
{
    int32_t span = (int32_t)span_of(playing(t)), m = (int32_t)(time - play[t].origin) % span;
    return (unsigned)(m < 0 ? m + span : m);
}
static SEQ_SMALL void set_next(const struct seq_pattern *p, struct head *h)
{
    unsigned id = p->head;
    if (h->pos + 1U < p->length) {
        id = h->cur;
        while (id != NIL && step_of(id) <= h->pos) { OP(); id = pool[id].next; }
    }
    h->nxt = (uint16_t)id;
}
/* Walk from the head of the list: only after an edit or a jump. */
static SEQ_SMALL void resync(unsigned t, struct head *h, uint32_t time)
{
    const struct seq_pattern *p = playing(t);
    unsigned m = time_in_pattern(t, time), prev;
    h->pos = (uint8_t)(m / p->rate); h->st = (uint8_t)(m % p->rate);
    h->cur = (uint16_t)seek(p, h->pos, &prev); h->prev = (uint16_t)prev;
    set_next(p, h);
}
static SEQ_SMALL void advance_head(unsigned t, struct head *h)
{
    const struct seq_pattern *p = playing(t);
    if (++h->st < p->rate) return;
    h->st = 0; h->first = 0; h->sw = h->sw_next; h->sw_next = swing_ticks[swing];
    if (h->pos + 1U >= p->length) { h->pos = 0; h->prev = NIL; h->cur = p->head; }
    else {
        ++h->pos;
        while (h->cur != NIL && step_of(h->cur) < h->pos) { OP(); h->prev = h->cur; h->cur = pool[h->cur].next; }
    }
    set_next(p, h);
}
static void arm_head(struct head *h) { h->first = 1; h->sw = h->sw_next = swing_ticks[swing]; }

/* Ticks a step is late, from the swing latched for it. */
static SEQ_SMALL int late(unsigned rate, unsigned step, unsigned sw)
{
    if (!(step & 1U)) return 0;
    return rate == SEQ_STEP_TICKS ? (int)sw : rate == 2 * SEQ_STEP_TICKS ? (int)(2U * sw) : 0;
}

static SEQ_SMALL void clear_fresh(const struct seq_pattern *p)
{
    for (unsigned id = p->head; id != NIL; id = pool[id].next) { OP(); pool[id].step &= 127; }
}

/* A track begins another pattern (or starts its pattern again). */
static SEQ_SMALL void restart_track(unsigned t, unsigned sq, uint32_t origin)
{
    struct player *k = &play[t];
    if (k->cur != sq) {
        send_reverts(t, NULL);
        if (fresh_tracks & (1U << t)) { clear_fresh(playing(t)); fresh_tracks &= (uint16_t)~(1U << t); }
        end_moves(t);
        k->cur = (uint8_t)sq;
    }
    k->origin = origin; k->loops = 0; k->pre = 0; k->queued = -1;
    arm_head(&k->h); arm_head(&k->loop);
    dirty |= (uint16_t)(1U << t);
}

/* Longest pattern with content among those playing; one bar when all are empty. */
static SEQ_SMALL unsigned pass_ticks(void)
{
    unsigned best = 0;
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        const struct seq_pattern *p = playing(t);
        OP();
        if (p->count && span_of(p) > best) best = span_of(p);
    }
    return best ? best : SEQ_BAR_TICKS;
}

static int song_active(void) { return song_on && song_count; }
static unsigned scene_choice(unsigned scene, unsigned t) { return free_mode ? scenes[scene][t] : scene; }

/* ---- Changes due at a boundary ---- */
static SEQ_SMALL unsigned chain_next(const struct player *k)
{
    int first = k->chain_first, last = k->chain_last, cur = k->cur;
    if (cur == last || cur < (first < last ? first : last) || cur > (first < last ? last : first)) return (unsigned)first;
    return (unsigned)(first < last ? cur + 1 : cur - 1);
}
/* The sequence track t changes to at tick `at` (> tick - 1), or -1. */
static SEQ_SMALL int change_at(unsigned t, uint32_t at, unsigned pass)
{
    const struct player *k = &play[t];
    uint32_t since = at - k->origin;
    int chained = k->chain_on && k->chain_first != k->chain_last;
    if (k->queued >= 0 && !k->chain_on && change_mode != SEQ_CHANGE_END)
        return at % (change_mode == SEQ_CHANGE_NOW ? SEQ_STEP_TICKS : SEQ_BAR_TICKS) == 0 ? k->queued : -1;
    if (k->queued < 0 && !chained) return -1;
    unsigned span = free_mode ? span_of(playing(t)) : pass;
    if (!since || since % span) return -1;
    return k->queued >= 0 ? k->queued : (int)chain_next(k);
}
/* Is the old pattern gone before tick `at` is reached? Early notes of its next step must then stay silent. */
static SEQ_SMALL int leaves_by(unsigned t, uint32_t at)
{
    const struct player *k = &play[t];
    if (song_active()) {
        unsigned pass = pass_ticks();
        uint32_t end = k->origin + ((tick - k->origin) / pass + 1U) * pass;
        return end <= at && (song_jump >= 0 || (song_pos < song_count && song_rep + 1U >= song[song_pos].repeats));
    }
    if (k->queued < 0 && !k->chain_on) return 0;
    unsigned pass = pass_ticks();
    for (uint32_t x = tick + 1U; x <= at; ++x) { OP(); if (change_at(t, x, pass) >= 0) return 1; }
    return 0;
}
static SEQ_SMALL void apply_entry(unsigned pos)
{
    song_pos = (uint8_t)pos; song_rep = 0; song_jump = -1;
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) restart_track(t, scene_choice(song[pos].scene, t), tick);
}
static SEQ_SMALL void apply_mute(unsigned t, int muted)
{
    play[t].mute_pending = 0;
    if (muted) { tracks[t].flags |= SEQ_FLAG_MUTED; release_voices(t, -1); }
    else tracks[t].flags &= (uint8_t)~SEQ_FLAG_MUTED;
}
static void apply_pending_mutes(void)
{
    for (unsigned t = 0; t < SEQ_TRACKS; ++t)
        if (play[t].mute_pending) apply_mute(t, !(tracks[t].flags & SEQ_FLAG_MUTED));
}
/* Returns 0 when the song ended and the transport stopped. */
static SEQ_SMALL int boundaries(void)
{
    if (tick % quantise_ticks[quantise] == 0) apply_pending_mutes();
    if (song_active()) {
        uint32_t since = tick - play[0].origin;
        if (!since || since % pass_ticks()) return 1;
        if (song_jump >= 0) apply_entry((unsigned)song_jump < song_count ? (unsigned)song_jump : 0U);
        else {
            unsigned next = song_pos;
            if (next < song_count) {
                if (++song_rep < song[next].repeats) return 1;
                ++next;
            }
            if (next >= song_count) {
                if (!song_looped) { song_pos = 0; seq_stop(); return 0; }
                next = 0;
            }
            apply_entry(next);
        }
        return 1;
    }
    int8_t to[SEQ_TRACKS];
    unsigned any = 0, pass = 0;
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        to[t] = -1; OP();
        if (play[t].queued < 0 && !play[t].chain_on) continue;
        if (!pass) pass = pass_ticks();
        to[t] = (int8_t)change_at(t, tick, pass);
        any |= to[t] >= 0;
    }
    if (!any) return 1;
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        if (to[t] < 0) continue;
        int now = play[t].queued >= 0 && !play[t].chain_on && change_mode == SEQ_CHANGE_NOW;
        restart_track(t, (unsigned)to[t], now ? tick - tick % SEQ_BAR_TICKS : tick);
    }
    return 1;
}

/* ---- The tick ---- */
static unsigned br_ticks(void) { return br_length * (unsigned)SEQ_STEP_TICKS; }
static uint32_t head_time(void) { return br_length ? br_anchor - br_ticks() + (tick - br_anchor) % br_ticks() : tick; }
static SEQ_SMALL void refresh_cursors(void)
{
    int jump = br_length && (tick - br_anchor) % br_ticks() == 0;
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        struct player *k = &play[t];
        unsigned bit = 1U << t;
        if (dirty & bit) {
            unsigned m = time_in_pattern(t, tick), rate = playing(t)->rate;
            k->pos = (uint8_t)(m / rate); k->st = (uint8_t)(m % rate);
            resync(t, &k->h, head_time());
        }
        if (br_length && ((dirty | loop_dirty) & bit)) resync(t, &k->loop, br_anchor - br_ticks());
        if (jump) { k->h = k->loop; arm_head(&k->h); }
    }
    dirty = 0; loop_dirty = 0;
}
/* Remove an event under the cursor while playing (erase, control overdub). */
static SEQ_SMALL void cut(unsigned t, unsigned prev, unsigned id)
{
    struct head *h = &play[t].h;
    unsigned next = pool[id].next;
    keep(t, play[t].cur);
    if (h->cur == id) h->cur = (uint16_t)next;
    if (h->nxt == id) h->nxt = (uint16_t)next;
    unlink_after(playing(t), prev, id);
    loop_dirty |= (uint16_t)(1U << t);
    ++revision;
}
static SEQ_SMALL void run_locks(unsigned t)
{
    struct player *k = &play[t];
    struct head *h = &k->h;
    unsigned rate = playing(t)->rate;
    if (!h->st && (k->revert[0] | k->revert[1])) {
        uint32_t keep[2] = {0, 0};
        for (unsigned id = h->cur; id != NIL && step_of(id) == h->pos && is_lock(&pool[id]); id = pool[id].next) {
            unsigned slot = pool[id].note - 128U;
            OP(); keep[slot >> 5] |= 1UL << (slot & 31U);
        }
        send_reverts(t, keep);
    }
    for (unsigned id = h->cur, prev = h->prev, next; id != NIL; id = next) {
        const struct seq_event *e = &pool[id];
        if (step_of(id) != h->pos || !is_lock(e)) break;
        OP();
        next = e->next;
        int at = e->timing + (e->cond & 1U ? late(rate, h->pos, h->sw) : 0);
        if (at >= (int)rate) at = (int)rate - 1;
        if (at != h->st) { prev = id; continue; }
        unsigned slot = e->note - 128U, value = e->velocity, revert = e->cond & 1U;
        struct move *m = find_move(t, slot);
        int live = 0;
        if (m) {
            if (m->id == id) live = 1;          /* just recorded: the control already shows it */
            else if (!br_length) { cut(t, prev, id); continue; }
        }
        prev = id;
        if (revert) k->revert[slot >> 5] |= 1UL << (slot & 31U);
        else k->revert[slot >> 5] &= ~(1UL << (slot & 31U));
        if (!live) send_control(t, slot, (int)value);
    }
}
static int erasing(unsigned t, unsigned note)
{
    return (erase_all & (1U << t)) || (erase_map[t][note >> 3] & (1U << (note & 7U)));
}
static int lane_silent(unsigned t, unsigned note)
{
    const struct seq_track *k = &tracks[t];
    unsigned lane = note - k->pad_base;
    return (k->flags & SEQ_FLAG_DRUM) && lane < 16 && (k->lane_mutes & (1U << lane));
}
static SEQ_SMALL int condition(unsigned t, unsigned cond, uint32_t loops)
{
    static const uint8_t of[] = {2, 2, 3, 3, 3, 4, 4, 4, 4, 8, 8}, nth[] = {0, 1, 0, 1, 2, 0, 1, 2, 3, 0, 7};
    struct player *k = &play[t];
    int ok;
    if (cond == SEQ_COND_ALWAYS) return 1;
    if (cond < SEQ_COND_ALWAYS) {
        rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
        ok = rng % 100U < cond;
    }
    else if (cond == SEQ_COND_FILL) ok = filling;
    else if (cond == SEQ_COND_NOT_FILL) ok = !filling;
    else if (cond == SEQ_COND_FIRST) ok = !loops;
    else if (cond == SEQ_COND_NOT_FIRST) ok = loops != 0;
    else if (cond == SEQ_COND_PRE) ok = k->pre;
    else if (cond == SEQ_COND_NOT_PRE) ok = !k->pre;
    else ok = loops % of[cond - SEQ_COND_1_2] == nth[cond - SEQ_COND_1_2];
    k->pre = (uint8_t)ok;
    return ok;
}
static SEQ_SMALL void fire(unsigned t, struct seq_event *e, uint32_t loops)
{
    if (e->step & FRESH) { e->step &= 127; return; }
    if (held_tracks & (1U << t))            /* the key is still down: the player is sounding it */
        for (unsigned i = 0; i < REC_HELD; ++i) {
            const struct held *h = &held[i];
            OP();
            if (h->used && h->track == t && h->note == e->note && h->step == step_of((unsigned)(e - pool)) &&
                h->sq == play[t].cur) return;
        }
    /* Muted notes are still judged, so that PRE goes on as if heard. */
    if (!condition(t, e->cond, loops)) return;
    if ((tracks[t].flags & SEQ_FLAG_MUTED) || lane_silent(t, e->note)) return;
    int note = e->note;
    if (!(tracks[t].flags & (SEQ_FLAG_DRUM | SEQ_FLAG_NO_TRANSPOSE))) {
        note += transpose;
        while (note > 127) note -= 12;
        while (note < 0) note += 12;
    }
    voice_start(t, (unsigned)note, e->velocity, seq_gate_ticks(e->gate), (e->timing >> 6) + 1U, playing(t)->rate);
}
static SEQ_SMALL void run_notes(unsigned t)
{
    struct head *h = &play[t].h;
    const struct seq_pattern *p = playing(t);
    int rate = p->rate, offset = late(p->rate, h->pos, h->sw);
    for (unsigned id = h->cur, prev = h->prev, next; id != NIL && step_of(id) == h->pos; id = next) {
        struct seq_event *e = &pool[id];
        OP();
        next = e->next;
        if (is_lock(e)) { prev = id; continue; }
        int at = clampi(offset + (int)(e->timing & 63U) - 32, -rate, rate - 1);
        if (at < 0 && h->first) at = 0;         /* nothing before the start of playback */
        if (at <= (int)h->st && erasing(t, e->note)) { cut(t, prev, id); continue; }
        prev = id;
        if (at == h->st) fire(t, e, play[t].loops);
    }
    /* Notes of the next step that are nudged ahead of it. */
    unsigned step = h->pos + 1U < p->length ? h->pos + 1U : 0U;
    int gone = -1;
    offset = late(p->rate, step, h->sw_next);
    for (unsigned id = h->nxt; id != NIL && step_of(id) == step; id = pool[id].next) {
        struct seq_event *e = &pool[id];
        OP();
        if (is_lock(e)) continue;
        int at = clampi(offset + (int)(e->timing & 63U) - 32, -rate, rate - 1);
        if (at >= 0 || rate + at != h->st || erasing(t, e->note)) continue;
        if (gone < 0) {
            unsigned left = (unsigned)(rate - h->st);
            gone = br_length ? (tick - br_anchor) % br_ticks() + left >= br_ticks() : leaves_by(t, tick + left);
        }
        if (!gone) fire(t, e, play[t].loops + !step);
    }
}
SEQ_SMALL void seq_tick(void)
{
    if (!running || !boundaries()) return;
    refresh_cursors();
    for (unsigned i = 0; i < SEQ_VOICES; ++i) {
        struct voice *v = &voice[i];
        OP();
        if (v->hits && v->wait) --v->wait;
        if (v->left && !--v->left) {
            note_message(0x80, v, 0);
            if (!v->hits) taken[v->channel][v->note >> 3] &= (uint8_t)~(1U << (v->note & 7U));
        }
    }
    if (tick % 4U == 0) realtime(0xf8);
    for (unsigned i = 0; i < REC_MOVES; ++i)
        if (moves[i].used && tick - moves[i].moved >= SEQ_PPQN) moves[i].used = 0;
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) run_locks(t);
    for (unsigned i = 0; i < SEQ_VOICES; ++i) {      /* further ratchet hits */
        struct voice *v = &voice[i];
        OP();
        if (!v->hits || v->wait) continue;
        v->left = v->len; --v->hits; v->wait = v->gap;
        note_message(0x90, v, v->velocity);
    }
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) run_notes(t);
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        struct player *k = &play[t];
        const struct seq_pattern *p = playing(t);
        if (++k->st >= p->rate) {
            k->st = 0;
            if (k->pos + 1U >= p->length) { k->pos = 0; ++k->loops; }
            else ++k->pos;
        }
        advance_head(t, &k->h);
    }
    ++tick;
}

/* ---- Setup and transport ---- */
void seq_set_out(const struct seq_out *o) { out = o; }
void seq_seed(uint32_t seed) { rng = seed ? seed : 0x2545f491U; }

static SEQ_SMALL void rewind_all(void)
{
    tick = 0; br_length = 0; dirty = 0xffff; loop_dirty = 0;
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        struct player *k = &play[t];
        k->origin = 0; k->loops = 0; k->pre = 0; k->pos = 0; k->st = 0;
        arm_head(&k->h); arm_head(&k->loop);
    }
}

SEQ_SMALL void seq_init(void)
{
    static const char names[8][SEQ_NAME + 1] = {
        "S-1 #1", "S-1 #2", "T-8 DRUMS", "T-8 BASS", "P-6 PADS", "P-6 GRAN", "FM-1", "SPARE"};
    /* MIDI channels (1-based): T-8 rhythm 10 and P-6 sample pads 11 are the
     * units' defaults; the others are free to set on the units. */
    static const uint8_t channels[SEQ_TRACKS] = {1, 2, 10, 3, 11, 4, 5, 6, 7, 8, 9, 12, 13, 14, 15, 16};
    if (running) seq_stop();
    if (out) release_all();
    memset(tracks, 0, sizeof tracks); memset(voice, 0, sizeof voice); memset(taken, 0, sizeof taken);
    memset(play, 0, sizeof play); memset(held, 0, sizeof held); memset(moves, 0, sizeof moves);
    memset(erase_map, 0, sizeof erase_map); memset(song, 0, sizeof song);
    free_head = NIL; pool_top = 0; free_count = SEQ_EVENTS; held_tracks = 0;
    undo_first = NIL; undo_used = 0; undo_pending = 1; undo_dead = 0; memset(undo_map, 0, sizeof undo_map); erase_all = 0; fresh_tracks = 0;
    for (unsigned s = 0; s < SEQ_SEQUENCES; ++s)
        for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
            struct seq_pattern *p = &pat[s][t];
            p->head = NIL; p->count = 0; p->length = LENGTH_DEFAULT; p->rate = RATE_DEFAULT;
        }
    for (unsigned s = 0; s < SEQ_SCENES; ++s) memset(scenes[s], (int)s, SEQ_TRACKS);
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        struct seq_track *k = &tracks[t];
        k->channel = (uint8_t)(channels[t] - 1U); k->ports = SEQ_PORT_DIN | SEQ_PORT_USB;
        k->colour = (uint8_t)t; k->pad_base = 36;
        if (t < 8) memcpy(k->name, names[t], sizeof k->name);
        else { memcpy(k->name, "TRACK ", 6); k->name[6] = (char)('0' + (t + 1) / 10); k->name[7] = (char)('0' + (t + 1) % 10); }
        play[t].queued = -1;
    }
    tracks[2].flags = tracks[4].flags = SEQ_FLAG_DRUM;
    tracks[4].pad_base = 48;            /* P-6: notes 48.. select the sample pads */
    running = 0; free_mode = 0; change_mode = SEQ_CHANGE_END; quantise = SEQ_MUTE_INSTANT; swing = 0;
    clock_ports = SEQ_PORT_DIN | SEQ_PORT_USB; filling = 0; transpose = 0;
    song_count = song_pos = song_rep = song_on = song_looped = 0; song_jump = -1;
    rec_grid = SEQ_STEP_TICKS; rec_strength = 100;
    ++revision;
    rewind_all();
}

static void finish_held(struct held *h);

/* What belongs to the run that ends (called while `tick` is still its time). */
static SEQ_SMALL void end_run(void)
{
    for (unsigned i = 0; i < REC_HELD; ++i) if (held[i].used) finish_held(&held[i]);
    memset(moves, 0, sizeof moves);
    if (fresh_tracks)
        for (unsigned i = 0; i < SEQ_EVENTS; ++i) { OP(); pool[i].step &= 127; }
    fresh_tracks = 0; song_jump = -1; song_rep = 0;
    release_all();
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) send_reverts(t, NULL);
}

SEQ_SMALL void seq_start(void)
{
    end_run();
    rewind_all();
    running = 1;
    if (song_active()) apply_entry(song_pos < song_count ? song_pos : 0U);
    else for (unsigned t = 0; t < SEQ_TRACKS; ++t) if (play[t].chain_on) restart_track(t, play[t].chain_first, 0);
    realtime(0xfa);
}
SEQ_SMALL void seq_stop(void)
{
    int was = running;
    end_run();
    memset(erase_map, 0, sizeof erase_map); erase_all = 0;
    running = 0;
    /* Queued changes take effect now: there is no grid any more. */
    apply_pending_mutes();
    for (unsigned t = 0; t < SEQ_TRACKS; ++t)
        if (play[t].queued >= 0) { play[t].cur = (uint8_t)play[t].queued; play[t].queued = -1; }
    if (was) realtime(0xfc);
    rewind_all();
}
int seq_running(void) { return running; }
uint32_t seq_ticks(void) { return running ? tick : 0; }
static unsigned real_time(unsigned t)
{
    if (!(dirty & (1U << t))) return play[t].pos * (unsigned)playing(t)->rate + play[t].st;
    return time_in_pattern(t, tick);
}
unsigned seq_position(unsigned t) { return running && t < SEQ_TRACKS ? real_time(t) / playing(t)->rate : 0; }
unsigned seq_position_tick(unsigned t) { return running && t < SEQ_TRACKS ? real_time(t) % playing(t)->rate : 0; }
unsigned seq_loops(unsigned t) { return running && t < SEQ_TRACKS ? play[t].loops : 0; }
SEQ_SMALL unsigned seq_sounding(void)
{
    unsigned n = 0;
    for (unsigned i = 0; i < SEQ_VOICES; ++i) n += voice_used(&voice[i]) != 0;
    return n;
}
SEQ_SMALL unsigned seq_track_sounding(unsigned t)
{
    unsigned n = 0;
    for (unsigned i = 0; i < SEQ_VOICES; ++i) n += voice_used(&voice[i]) && voice[i].track == t;
    return n;
}
void seq_release_track(unsigned t) { if (t < SEQ_TRACKS) release_voices(t, -1); }
uint32_t seq_revision(void) { return revision; }

/* ---- Which sequence plays ---- */
SEQ_SMALL void seq_set_free(int on)
{
    uint8_t mode = on != 0;
    if (mode == free_mode) return;
    free_mode = mode; ++revision;
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) { play[t].chain_on = 0; play[t].queued = -1; }
    if (mode) return;
    /* Back to linked: everybody joins track 1, on a common bar grid. */
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        if (running) restart_track(t, play[0].cur, tick - tick % SEQ_BAR_TICKS);
        else play[t].cur = play[0].cur;
    }
}
int seq_free(void) { return free_mode; }
void seq_set_change(unsigned mode) { if (mode < SEQ_CHANGE_MODES) { change_mode = (uint8_t)mode; ++revision; } }
unsigned seq_change(void) { return change_mode; }
static void leave_song(void) { if (song_on) { song_on = 0; song_jump = -1; } }
SEQ_SMALL void seq_select(unsigned tr, unsigned sq)
{
    if (!valid(tr, sq)) return;
    leave_song();
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        struct player *k = &play[t];
        if (free_mode && t != tr) continue;
        k->chain_on = 0;
        if (!running) { k->cur = (uint8_t)sq; k->queued = -1; }
        else k->queued = (int8_t)(sq == k->cur ? -1 : (int)sq);
    }
    ++revision;
}
unsigned seq_current(unsigned t) { return t < SEQ_TRACKS ? play[t].cur : 0; }
int seq_queued(unsigned t) { return t < SEQ_TRACKS ? play[t].queued : -1; }
SEQ_SMALL void seq_chain(unsigned tr, unsigned first, unsigned last)
{
    if (!valid(tr, first) || last >= SEQ_SEQUENCES) return;
    seq_select(tr, first);
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
        if (free_mode && t != tr) continue;
        play[t].chain_on = 1; play[t].chain_first = (uint8_t)first; play[t].chain_last = (uint8_t)last;
    }
}
SEQ_SMALL int seq_chained(unsigned tr, unsigned *first, unsigned *last)
{
    if (tr >= SEQ_TRACKS) return 0;
    const struct player *k = &play[free_mode ? tr : 0];
    if (!k->chain_on) return 0;
    if (first) *first = k->chain_first;
    if (last) *last = k->chain_last;
    return 1;
}

/* ---- Scenes and song ---- */
SEQ_SMALL void seq_scene_store(unsigned scene)
{
    if (scene >= SEQ_SCENES) return;
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) scenes[scene][t] = play[t].cur;
    ++revision;
}
unsigned seq_scene_get(unsigned scene, unsigned tr) { return scene < SEQ_SCENES && tr < SEQ_TRACKS ? scenes[scene][tr] : 0; }
void seq_scene_set(unsigned scene, unsigned tr, unsigned sq)
{
    if (scene >= SEQ_SCENES || !valid(tr, sq)) return;
    scenes[scene][tr] = (uint8_t)sq; ++revision;
}
unsigned seq_song_length(void) { return song_count; }
const struct seq_song_entry *seq_song_entry(unsigned i) { return i < song_count ? &song[i] : NULL; }
SEQ_SMALL void seq_song_change(unsigned i, unsigned scene, unsigned repeats)
{
    if (i >= song_count) return;
    song[i].scene = (uint8_t)(scene < SEQ_SCENES ? scene : SEQ_SCENES - 1);
    song[i].repeats = (uint8_t)clampi((int)(repeats > 99 ? 99 : repeats), 1, 99);
    ++revision;
}
SEQ_SMALL int seq_song_insert(unsigned i, unsigned scene, unsigned repeats)
{
    if (song_count >= SEQ_SONG) return -1;
    if (i > song_count) i = song_count;
    for (unsigned n = song_count; n > i; --n) song[n] = song[n - 1];
    if (song_count && i <= song_pos) ++song_pos;
    ++song_count;
    seq_song_change(i, scene, repeats);
    if (running && song_on && song_count == 1) song_jump = 0;
    return 0;
}
SEQ_SMALL void seq_song_remove(unsigned i)
{
    if (i >= song_count) return;
    for (unsigned n = i; n + 1 < song_count; ++n) song[n] = song[n + 1];
    --song_count;
    if (i < song_pos) --song_pos;
    else if (i == song_pos) {
        song_rep = 0;
        if (!running && song_pos >= song_count) song_pos = 0;
    }
    ++revision;
}
SEQ_SMALL void seq_song_mode(int on)
{
    if (song_on == (on != 0)) return;
    song_on = on != 0; song_jump = -1; ++revision;
    if (!song_on) return;
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) { play[t].chain_on = 0; play[t].queued = -1; }
    if (running) song_jump = (int8_t)(song_pos < song_count ? song_pos : 0);
}
int seq_song_on(void) { return song_on; }
void seq_song_loop(int on) { song_looped = on != 0; ++revision; }
int seq_song_looped(void) { return song_looped; }
unsigned seq_song_position(void) { return song_pos; }
void seq_song_seek(unsigned i)
{
    if (i >= song_count) return;
    if (running && song_on) song_jump = (int8_t)i;
    else { song_pos = (uint8_t)i; song_rep = 0; }
}

/* ---- Tracks ---- */
const struct seq_track *seq_track(unsigned t) { return t < SEQ_TRACKS ? &tracks[t] : NULL; }
void seq_set_channel(unsigned t, unsigned channel)
{
    if (t >= SEQ_TRACKS) return;
    if (tracks[t].channel != (channel & 15U)) release_voices(t, -1);
    tracks[t].channel = (uint8_t)(channel & 15U); ++revision;
}
void seq_set_ports(unsigned t, unsigned ports)
{
    if (t >= SEQ_TRACKS) return;
    if (tracks[t].ports != (ports & SEQ_PORTS_ALL)) release_voices(t, -1);
    tracks[t].ports = (uint8_t)(ports & SEQ_PORTS_ALL); ++revision;
}
static SEQ_SMALL void release_muted_lanes(unsigned t)
{
    for (unsigned i = 0; i < SEQ_VOICES; ++i)
        if (voice_used(&voice[i]) && voice[i].track == t && lane_silent(t, voice[i].note)) voice_end(&voice[i]);
    ++revision;
}
static SEQ_SMALL void set_flag(unsigned t, unsigned flag, int on)
{
    tracks[t].flags = (uint8_t)(on ? tracks[t].flags | flag : tracks[t].flags & ~flag);
}
void seq_set_drum(unsigned t, int drum)
{
    if (t >= SEQ_TRACKS) return;
    set_flag(t, SEQ_FLAG_DRUM, drum); release_muted_lanes(t);
}
void seq_set_transposed(unsigned t, int follows)
{
    if (t >= SEQ_TRACKS) return;
    set_flag(t, SEQ_FLAG_NO_TRANSPOSE, !follows); ++revision;
}
SEQ_SMALL void seq_set_name(unsigned t, const char *name)
{
    if (t >= SEQ_TRACKS || !name) return;
    unsigned n = 0;
    for (; n < SEQ_NAME && name[n]; ++n) tracks[t].name[n] = name[n] >= ' ' && name[n] <= '~' ? name[n] : '_';
    memset(tracks[t].name + n, 0, sizeof tracks[t].name - n);
    ++revision;
}
void seq_set_colour(unsigned t, unsigned colour) { if (t < SEQ_TRACKS) { tracks[t].colour = (uint8_t)(colour & 15U); ++revision; } }
void seq_set_pad_base(unsigned t, unsigned note)
{
    if (t >= SEQ_TRACKS) return;
    tracks[t].pad_base = (uint8_t)(note < 127 ? note : 127); release_muted_lanes(t);
}
void seq_set_arp(unsigned t, unsigned value) { if (t < SEQ_TRACKS) { tracks[t].arp = (uint8_t)value; ++revision; } }
SEQ_SMALL void seq_mute(unsigned t, int muted)
{
    if (t >= SEQ_TRACKS) return;
    int now = (tracks[t].flags & SEQ_FLAG_MUTED) != 0;
    muted = muted != 0;
    ++revision;
    if (!running || quantise == SEQ_MUTE_INSTANT) apply_mute(t, muted);
    else play[t].mute_pending = (uint8_t)(muted != now);
}
int seq_muted(unsigned t) { return t < SEQ_TRACKS && (tracks[t].flags & SEQ_FLAG_MUTED); }
int seq_mute_pending(unsigned t) { return t < SEQ_TRACKS && play[t].mute_pending; }
void seq_set_mute_quantise(unsigned mode) { quantise = (uint8_t)(mode < SEQ_MUTE_MODES ? mode : SEQ_MUTE_INSTANT); ++revision; }
unsigned seq_mute_quantise(void) { return quantise; }
void seq_lane_mute(unsigned t, unsigned lane, int muted)
{
    if (t >= SEQ_TRACKS || lane >= 16) return;
    unsigned m = tracks[t].lane_mutes;
    tracks[t].lane_mutes = (uint16_t)(muted ? m | (1U << lane) : m & ~(1U << lane));
    release_muted_lanes(t);
}
int seq_lane_muted(unsigned t, unsigned lane) { return t < SEQ_TRACKS && lane < 16 && (tracks[t].lane_mutes & (1U << lane)); }
void seq_transpose(int semitones) { transpose = (int8_t)clampi(semitones, -36, 36); }
int seq_transposition(void) { return transpose; }
void seq_fill(int on) { filling = on != 0; }
int seq_filling(void) { return filling; }
SEQ_SMALL void seq_beat_repeat(unsigned sixteenths)
{
    if (sixteenths > 16) sixteenths = 16;
    if (!running || sixteenths == br_length) return;
    if (!br_length) br_anchor = tick;
    br_length = (uint8_t)sixteenths;
    dirty = 0xffff;                     /* the next tick places the heads */
    if (!br_length)
        for (unsigned t = 0; t < SEQ_TRACKS; ++t) { arm_head(&play[t].h); play[t].h.first = 0; }
}
unsigned seq_beat_repeating(void) { return br_length; }

/* ---- Groove and clock ---- */
void seq_set_swing(unsigned setting) { swing = (uint8_t)(setting < SEQ_SWINGS ? setting : SEQ_SWINGS - 1); ++revision; }
unsigned seq_swing(void) { return swing; }
unsigned seq_swing_percent(unsigned setting) { return swing_percent[setting < SEQ_SWINGS ? setting : SEQ_SWINGS - 1]; }
void seq_set_clock_ports(unsigned ports) { clock_ports = (uint8_t)(ports & SEQ_PORTS_ALL); ++revision; }
unsigned seq_clock_ports(void) { return clock_ports; }

/* ---- Patterns and editing ---- */
const struct seq_pattern *seq_pattern(unsigned t, unsigned sq) { return valid(t, sq) ? &pat[sq][t] : NULL; }
void seq_set_length(unsigned t, unsigned sq, unsigned length)
{
    if (!valid(t, sq)) return;
    pat[sq][t].length = (uint8_t)(length < 1 ? 1 : length > SEQ_STEPS ? SEQ_STEPS : length);
    touch(t, sq);
}
SEQ_SMALL int seq_set_rate(unsigned t, unsigned sq, unsigned ticks)
{
    if (!valid(t, sq) || !rate_ok(ticks)) return -1;
    pat[sq][t].rate = (uint8_t)ticks;
    touch(t, sq);
    return 0;
}
const struct seq_event *seq_event(unsigned id) { return id < SEQ_EVENTS ? &pool[id] : NULL; }
unsigned seq_first(unsigned t, unsigned sq) { return valid(t, sq) ? pat[sq][t].head : NIL; }
SEQ_SMALL unsigned seq_step_first(unsigned t, unsigned sq, unsigned step)
{
    if (!valid(t, sq) || step >= SEQ_STEPS) return NIL;
    unsigned id = seek(&pat[sq][t], step, NULL);
    return id != NIL && step_of(id) == step ? id : NIL;
}
unsigned seq_step_next(unsigned id)
{
    if (id >= SEQ_EVENTS) return NIL;
    unsigned next = pool[id].next;
    return next != NIL && step_of(next) == step_of(id) ? next : NIL;
}
static SEQ_SMALL unsigned count_step(unsigned t, unsigned sq, unsigned step, int locks)
{
    unsigned n = 0;
    for (unsigned id = seq_step_first(t, sq, step); id != NIL; id = seq_step_next(id)) n += is_lock(&pool[id]) == locks;
    return n;
}
unsigned seq_step_notes(unsigned t, unsigned sq, unsigned step) { return count_step(t, sq, step, 0); }
unsigned seq_step_locks(unsigned t, unsigned sq, unsigned step) { return count_step(t, sq, step, 1); }
SEQ_SMALL unsigned seq_find(unsigned t, unsigned sq, unsigned step, unsigned note)
{
    for (unsigned id = seq_step_first(t, sq, step); id != NIL; id = seq_step_next(id))
        if (pool[id].note == note) return id;
    return NIL;
}
unsigned seq_free_events(void) { return free_count; }

/* Add or replace a note; nothing happens when it is there exactly so. */
static SEQ_SMALL unsigned note_put(unsigned t, unsigned sq, unsigned step, unsigned note, unsigned velocity, unsigned gate, unsigned timing)
{
    struct seq_pattern *p = &pat[sq][t];
    unsigned prev, notes = 0, id = seek(p, step, &prev);
    for (; id != NIL && step_of(id) == step; prev = id, id = pool[id].next) {
        if (pool[id].note == note) break;
        notes += !is_lock(&pool[id]);
    }
    if (id != NIL && step_of(id) == step) {
        const struct seq_event *e = &pool[id];
        if (e->velocity == velocity && e->gate == gate && e->timing == timing && e->cond == SEQ_COND_ALWAYS) return id;
        keep(t, sq);
    } else {
        if (notes >= SEQ_STEP_NOTES || (!free_count && !undo_used)) return NIL;
        keep(t, sq);
        id = alloc_event();
        link_after(p, prev, id);
    }
    struct seq_event *e = &pool[id];
    e->step = (uint8_t)step; e->note = (uint8_t)note; e->velocity = (uint8_t)velocity;
    e->gate = (uint8_t)gate; e->timing = (uint8_t)timing; e->cond = SEQ_COND_ALWAYS;
    touch(t, sq);
    return id;
}
SEQ_SMALL unsigned seq_note_add(unsigned t, unsigned sq, unsigned step, unsigned note, unsigned velocity, unsigned gate_ticks)
{
    if (!valid(t, sq) || step >= SEQ_STEPS || note > 127) return NIL;
    return note_put(t, sq, step, note, velocity < 1 ? 1 : velocity > 127 ? 127 : velocity, seq_gate_code(gate_ticks), 32);
}
/* The event before id in the pattern, or -1 when id is not in it. */
static SEQ_SMALL int before(const struct seq_pattern *p, unsigned id)
{
    for (unsigned at = p->head, prev = NIL; at != NIL; prev = at, at = pool[at].next)
        if (at == id) return (int)prev;
    return -1;
}
SEQ_SMALL void seq_note_change(unsigned t, unsigned sq, unsigned id, int velocity, int gate_ticks, int nudge, int ratchet, int cond)
{
    if (!valid(t, sq) || before(&pat[sq][t], id) < 0 || is_lock(&pool[id])) return;
    struct seq_event e = pool[id];
    if (velocity != NOTHING) e.velocity = (uint8_t)clampi(velocity, 1, 127);
    if (gate_ticks != NOTHING) e.gate = (uint8_t)seq_gate_code((unsigned)clampi(gate_ticks, 1, 2004));
    if (nudge != NOTHING) e.timing = (uint8_t)((e.timing & 0xc0) | (clampi(nudge, -24, 23) + 32));
    if (ratchet != NOTHING) e.timing = (uint8_t)((e.timing & 0x3f) | ((clampi(ratchet, 1, 4) - 1) << 6));
    if (cond != NOTHING) e.cond = (uint8_t)clampi(cond, 0, SEQ_COND_LAST);
    if (!memcmp(&e, &pool[id], sizeof e)) return;
    keep(t, sq);
    pool[id] = e;
    touch(t, sq);
}
int seq_event_nudge(unsigned id)
{
    if (id >= SEQ_EVENTS) return 0;
    return is_lock(&pool[id]) ? pool[id].timing : (int)(pool[id].timing & 63U) - 32;
}
unsigned seq_event_ratchet(unsigned id)
{ return id < SEQ_EVENTS && !is_lock(&pool[id]) ? (pool[id].timing >> 6) + 1U : 1U; }

SEQ_SMALL unsigned seq_lock_set(unsigned t, unsigned sq, unsigned step, unsigned slot, unsigned value, unsigned offset, int revert)
{
    if (!valid(t, sq) || step >= SEQ_STEPS || slot >= SEQ_SLOTS) return NIL;
    struct seq_pattern *p = &pat[sq][t];
    if (offset >= p->rate) offset = p->rate - 1U;
    if (value > 127) value = 127;
    revert = revert != 0;
    unsigned prev, after, locks = 0, others = 0, found = NIL, id = seek(p, step, &prev);
    for (unsigned at = id; at != NIL && step_of(at) == step && is_lock(&pool[at]); at = pool[at].next) {
        ++locks;
        if (pool[at].note != 128 + slot) continue;
        if (found == NIL && pool[at].timing == offset) found = at; else ++others;
    }
    if (found != NIL) {
        if (pool[found].velocity == value && pool[found].cond == revert && !(revert && others)) return found;
    } else if (!(revert && others) && (locks >= SEQ_STEP_LOCKS || (!free_count && !undo_used))) return NIL;
    keep(t, sq);
    after = prev;
    for (unsigned next; id != NIL && step_of(id) == step && is_lock(&pool[id]); id = next) {
        const struct seq_event *e = &pool[id];
        next = e->next;
        /* A REVERT lock replaces the slot's other locks. */
        if (e->note == 128 + slot && id != found && revert) { unlink_after(p, prev, id); continue; }
        prev = id;
        if (e->timing <= offset) after = id;
    }
    if (found == NIL) {
        if ((found = alloc_event()) == NIL) return NIL;
        link_after(p, after, found);
    }
    struct seq_event *e = &pool[found];
    e->step = (uint8_t)step; e->note = (uint8_t)(128 + slot); e->velocity = (uint8_t)value;
    e->gate = 0; e->timing = (uint8_t)offset; e->cond = (uint8_t)revert;
    touch(t, sq);
    return found;
}
SEQ_SMALL int seq_lock_get(unsigned t, unsigned sq, unsigned step, unsigned slot)
{
    unsigned id = slot < SEQ_SLOTS ? seq_find(t, sq, step, 128 + slot) : NIL;
    return id == NIL ? -1 : pool[id].velocity;
}

/* Remove the matching events: a step (or -1), a note byte (or -1: all notes, -2: all events), one id. */
static SEQ_SMALL void remove_where(unsigned t, unsigned sq, int step, int note, unsigned only)
{
    struct seq_pattern *p = &pat[sq][t];
    unsigned removed = 0;
    for (unsigned id = p->head, prev = NIL, next; id != NIL; id = next) {
        const struct seq_event *e = &pool[id];
        next = e->next;
        if ((only != NIL && id != only) || (step >= 0 && (int)step_of(id) != step) ||
            (note >= 0 && e->note != note) || (note == -1 && is_lock(e))) { prev = id; continue; }
        keep(t, sq);
        unlink_after(p, prev, id); ++removed;
    }
    if (removed) touch(t, sq);
}
void seq_remove(unsigned t, unsigned sq, unsigned id) { if (valid(t, sq) && id != NIL) remove_where(t, sq, -1, -2, id); }
void seq_step_clear(unsigned t, unsigned sq, unsigned step)
{ if (valid(t, sq) && step < SEQ_STEPS) remove_where(t, sq, (int)step, -2, NIL); }
void seq_lane_clear(unsigned t, unsigned sq, unsigned note)
{ if (valid(t, sq) && note < 128) remove_where(t, sq, -1, (int)note, NIL); }
void seq_lock_clear(unsigned t, unsigned sq, unsigned slot)
{ if (valid(t, sq) && slot < SEQ_SLOTS) remove_where(t, sq, -1, (int)(128 + slot), NIL); }
void seq_pattern_clear(unsigned t, unsigned sq)
{
    if (!valid(t, sq) || !pat[sq][t].count) return;
    keep(t, sq);
    free_list(&pat[sq][t]);
    touch(t, sq);
}

static SEQ_SMALL int same_pattern(const struct seq_pattern *a, const struct seq_pattern *b)
{
    if (a->count != b->count || a->length != b->length || a->rate != b->rate) return 0;
    for (unsigned i = a->head, k = b->head; i != NIL; i = pool[i].next, k = pool[k].next) {
        const struct seq_event *x = &pool[i], *y = &pool[k];
        OP();
        if ((x->step & 127) != (y->step & 127) || x->note != y->note || x->velocity != y->velocity ||
            x->gate != y->gate || x->timing != y->timing || x->cond != y->cond) return 0;
    }
    return 1;
}
/* Copy n neighbouring patterns, all or nothing. */
static SEQ_SMALL int copy_range(unsigned t, unsigned sq, unsigned to_t, unsigned to_sq, unsigned n)
{
    unsigned need = 0, have = 0, differ = 0;
    for (unsigned i = 0; i < n; ++i) {
        if (same_pattern(&pat[sq][t + i], &pat[to_sq][to_t + i])) continue;
        differ |= 1U << i;
        need += pat[sq][t + i].count; have += pat[to_sq][to_t + i].count;
    }
    if (free_count + undo_used + have < need) return -1;
    for (unsigned i = 0; i < n; ++i) {
        const struct seq_pattern *from = &pat[sq][t + i], *to = &pat[to_sq][to_t + i];
        if (!(differ & (1U << i))) continue;
        if (from->length != to->length || from->rate != to->rate) keep_shape(to_t + i, to_sq);
        else keep(to_t + i, to_sq);
    }
    if (free_count + have < need) (void)reserve(need - have);
    for (unsigned i = 0; i < n; ++i) if (differ & (1U << i)) free_list(&pat[to_sq][to_t + i]);
    for (unsigned i = 0; i < n; ++i) {
        if (!(differ & (1U << i))) continue;
        copy_pattern(&pat[to_sq][to_t + i], &pat[sq][t + i]);
        touch(to_t + i, to_sq);
    }
    return 0;
}
int seq_pattern_copy(unsigned t, unsigned sq, unsigned to_t, unsigned to_sq)
{
    if (!valid(t, sq) || !valid(to_t, to_sq)) return -1;
    return t == to_t && sq == to_sq ? 0 : copy_range(t, sq, to_t, to_sq, 1);
}
int seq_sequence_copy(unsigned sq, unsigned to_sq)
{
    if (sq >= SEQ_SEQUENCES || to_sq >= SEQ_SEQUENCES) return -1;
    return sq == to_sq ? 0 : copy_range(0, sq, 0, to_sq, SEQ_TRACKS);
}
void seq_sequence_clear(unsigned sq) { for (unsigned t = 0; t < SEQ_TRACKS; ++t) seq_pattern_clear(t, sq); }
SEQ_SMALL int seq_pattern_double(unsigned t, unsigned sq)
{
    if (!valid(t, sq)) return -1;
    struct seq_pattern *p = &pat[sq][t];
    unsigned length = p->length, need = 0, hidden = 0;
    if (length * 2 > SEQ_STEPS) return -1;
    for (unsigned id = p->head; id != NIL; id = pool[id].next) {
        need += step_of(id) < length;
        hidden += step_of(id) >= length && step_of(id) < 2 * length;
    }
    if (free_count + undo_used + hidden < need) return -1;
    keep_shape(t, sq);
    for (unsigned s = length; s < 2 * length; ++s) remove_where(t, sq, (int)s, -2, NIL);
    (void)reserve(need);
    unsigned tail;
    (void)seek(p, length, &tail);
    append_copy(p, &tail, p->head, need, length);
    p->length = (uint8_t)(2 * length);
    touch(t, sq);
    return 0;
}
SEQ_SMALL void seq_used(unsigned t, unsigned sq, int note, uint32_t mask[4])
{
    mask[0] = mask[1] = mask[2] = mask[3] = 0;
    if (!valid(t, sq)) return;
    for (unsigned id = pat[sq][t].head; id != NIL; id = pool[id].next)
        if (!is_lock(&pool[id]) && (note < 0 || pool[id].note == note))
            mask[step_of(id) >> 5] |= 1UL << (step_of(id) & 31U);
}

/* ---- Undo ---- */
void seq_undo_begin(void) { undo_pending = 1; }
void seq_undo_forget(void) { drop_undo(); undo_pending = 1; }
void seq_undo_shape(unsigned t, unsigned sq) { if (valid(t, sq)) keep_shape(t, sq); }
static void finish_held(struct held *h);
SEQ_SMALL int seq_undo(void)
{
    if (undo_first == NIL) return -1;
    /* What is being recorded ends here; its lock ids go into the store. */
    for (unsigned i = 0; i < REC_HELD; ++i) if (held[i].used) finish_held(&held[i]);
    memset(moves, 0, sizeof moves);
    for (unsigned h = undo_first; h != NIL; h = pool[h].next) {
        unsigned t = pool[h].note % SEQ_TRACKS, sq = pool[h].note / SEQ_TRACKS, count = 0;
        struct seq_pattern *p = &pat[sq][t], out_of = *p;
        p->head = (uint16_t)header_list(h);
        for (unsigned id = p->head; id != NIL; id = pool[id].next) { OP(); ++count; }
        p->count = (uint16_t)count;
        set_header_list(h, out_of.head);
        clear_fresh(&out_of);
        undo_used = (uint16_t)(undo_used + out_of.count - count);
        if (pool[h].cond) {
            p->length = pool[h].timing; p->rate = pool[h].step;
            pool[h].timing = out_of.length; pool[h].step = out_of.rate;
        }
        touch(t, sq);
    }
    undo_pending = 1;
    return 0;
}
int seq_can_undo(void) { return undo_first != NIL; }
unsigned seq_undo_events(void) { return undo_used; }

/* ---- Recording ---- */
void seq_set_record_grid(unsigned ticks, unsigned strength)
{
    rec_grid = (uint8_t)(grid_ok(ticks) ? ticks : 0);
    rec_strength = (uint8_t)(strength > 100 ? 100 : strength);
    ++revision;
}
unsigned seq_record_grid(void) { return rec_grid; }
unsigned seq_record_strength(void) { return rec_strength; }

/* The release belongs to the gesture that recorded the note: it never starts
 * or fills an undo group. */
static SEQ_SMALL void finish_held(struct held *h)
{
    h->used = 0;
    held_tracks = 0;
    for (unsigned i = 0; i < REC_HELD; ++i) if (held[i].used) held_tracks |= (uint16_t)(1U << held[i].track);
    unsigned id = seq_find(h->track, h->sq, h->step, h->note);
    if (id == NIL) return;
    unsigned cap = span_of(&pat[h->sq][h->track]) - 1U, ticks = tick - h->start;
    if (ticks < MIN_REC_GATE) ticks = MIN_REC_GATE;
    if (ticks > cap) ticks = cap;
    unsigned code = seq_gate_code(ticks);
    if (seq_gate_ticks(code) > cap) --code;
    if (pool[id].gate == code) return;
    pool[id].gate = (uint8_t)code;
    touch(h->track, h->sq);
}
SEQ_SMALL unsigned seq_record_on(unsigned t, unsigned note, unsigned velocity)
{
    if (!running || t >= SEQ_TRACKS || note > 127) return NIL;
    unsigned sq = play[t].cur;
    const struct seq_pattern *p = &pat[sq][t];
    int rate = p->rate, length = p->length, span = rate * length, sw = swing_ticks[swing];
    int now = (int)time_in_pattern(t, tick), target = now;
    if (rec_grid) {
        int grid = rec_grid, base = now / grid * grid, best = 0, distance = 0x7fffffff;
        for (int at = base - grid; at <= base + grid; at += grid) {
            if (at < 0) continue;
            int point = at > span ? span : at;
            if (point < span && !(point % rate)) point += late((unsigned)rate, (unsigned)(point / rate), (unsigned)sw);
            int d = point < now ? now - point : point - now;
            if (d < distance) { distance = d; best = point; }
        }
        target = now + (best - now) * (int)rec_strength / 100;
    }
    /* Express the time as step + nudge: the closest representable one. */
    int step = 0, nudge = 0, fire_at = 0, error = 0x7fffffff;
    for (int s = target / rate - 1; s <= target / rate + 1; ++s) {
        if (s < 0) continue;
        int offset = late((unsigned)rate, (unsigned)(s % length), (unsigned)sw), base = s * rate + offset;
        int high = rate - 1 - offset < 23 ? rate - 1 - offset : 23;
        int n = clampi(target - base, -rate - offset > -24 ? -rate - offset : -24, high);
        int miss = target - base - n;
        int e = (miss < 0 ? -miss : miss) * 256 + (n < 0 ? -n : n);
        if (e < error) { error = e; step = s % length; nudge = n; fire_at = base + n; }
    }
    unsigned id = note_put(t, sq, (unsigned)step, note, velocity < 1 ? 1 : velocity > 127 ? 127 : velocity,
                           seq_gate_code((unsigned)rate), (unsigned)(nudge + 32));
    if (id == NIL) return NIL;
    pool[id].step &= 127;
    if (fire_at >= now) { pool[id].step |= FRESH; fresh_tracks |= (uint16_t)(1U << t); }
    struct held *slot = NULL;
    for (unsigned i = 0; i < REC_HELD; ++i) {
        if (held[i].used && held[i].track == t && held[i].note == note) { slot = &held[i]; break; }
        if (!held[i].used && !slot) slot = &held[i];
    }
    if (slot) {
        slot->used = 1; slot->track = (uint8_t)t; slot->sq = (uint8_t)sq; slot->step = (uint8_t)step;
        slot->note = (uint8_t)note; slot->start = tick;
        held_tracks |= (uint16_t)(1U << t);
    }
    return id;
}
void seq_record_off(unsigned t, unsigned note)
{
    for (unsigned i = 0; i < REC_HELD; ++i)
        if (held[i].used && held[i].track == t && held[i].note == note) finish_held(&held[i]);
}
SEQ_SMALL void seq_record_control(unsigned t, unsigned slot, unsigned value)
{
    if (!running || t >= SEQ_TRACKS || slot >= SEQ_SLOTS) return;
    if (value > 127) value = 127;
    struct move *m = find_move(t, slot);
    if (m && m->value == value) return;
    if (m && m->id != NIL && tick - m->written < 6) {
        /* Too soon for another lock: the last one takes the newer value. */
        keep(t, play[t].cur);
        pool[m->id].velocity = m->value = (uint8_t)value; m->moved = tick;
        ++revision;
        return;
    }
    if (!m) {
        m = &moves[0];
        for (unsigned i = 0; i < REC_MOVES; ++i) {
            if (!moves[i].used) { m = &moves[i]; break; }
            if (moves[i].moved < m->moved) m = &moves[i];
        }
        m->used = 0;
    }
    unsigned sq = play[t].cur, rate = pat[sq][t].rate, at = time_in_pattern(t, tick);
    unsigned id = seq_lock_set(t, sq, at / rate, slot, value, at % rate, 0);
    if (id == NIL) return;
    m->used = 1; m->track = (uint8_t)t; m->slot = (uint8_t)slot; m->value = (uint8_t)value;
    m->id = (uint16_t)id; m->written = m->moved = tick;
}
void seq_record_control_end(unsigned t, unsigned slot)
{
    struct move *m = find_move(t, slot);
    if (m) m->used = 0;
}
SEQ_SMALL void seq_erase(unsigned t, int note, int on)
{
    if (t >= SEQ_TRACKS || note > 127) return;
    if (note < 0) {
        if (on) erase_all |= (uint16_t)(1U << t);
        else { erase_all &= (uint16_t)~(1U << t); memset(erase_map[t], 0, sizeof erase_map[t]); }
    } else if (on) erase_map[t][note >> 3] |= (uint8_t)(1U << (note & 7));
    else erase_map[t][note >> 3] &= (uint8_t)~(1U << (note & 7));
}

/* ---- Project stream v1 (layout at the top of this file) ---- */
enum { IO_HEADER, IO_CURRENT, IO_TRACK, IO_SCENE, IO_SONG, IO_PATTERN, IO_EVENT, IO_DONE, IO_FAILED };
enum { HEADER_BYTES = 16, TRACK_BYTES = 8 + SEQ_NAME, PATTERN_BYTES = 6, EVENT_BYTES = 6, IO_BUF = 20 };
static struct {
    uint32_t revision;
    uint16_t index, id, left, patterns;     /* left: events of the current pattern */
    int16_t last;                           /* load: last pattern number */
    uint8_t phase, fill, size, loading;
    uint8_t buf[IO_BUF];
} io;

static int listed(const struct seq_pattern *p) { return p->count || p->length != LENGTH_DEFAULT || p->rate != RATE_DEFAULT; }
static struct seq_pattern *numbered(unsigned n) { return &pat[n >> 4][n & 15U]; }
static unsigned listed_count(unsigned *events)
{
    unsigned n = 0;
    *events = 0;
    for (unsigned i = 0; i < SEQ_SEQUENCES * SEQ_TRACKS; ++i)
        if (listed(numbered(i))) { ++n; *events += numbered(i)->count; }
    return n;
}
static void put16(uint8_t *b, unsigned v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static unsigned get16(const uint8_t *b) { return b[0] | ((unsigned)b[1] << 8); }

SEQ_SMALL uint32_t seq_save_size(void)
{
    unsigned events, patterns = listed_count(&events);
    return HEADER_BYTES + SEQ_TRACKS + SEQ_TRACKS * TRACK_BYTES + SEQ_SCENES * SEQ_TRACKS + 2U * song_count +
           PATTERN_BYTES * patterns + EVENT_BYTES * events;
}
SEQ_SMALL void seq_save_begin(void)
{
    unsigned events;
    memset(&io, 0, sizeof io);
    io.patterns = (uint16_t)listed_count(&events);
    io.revision = revision;
    io.phase = IO_HEADER;
}
/* Fill buf with the next record; 0 when there is none. */
static SEQ_SMALL int save_record(void)
{
    uint8_t *b = io.buf;
    memset(b, 0, sizeof io.buf);
    if (io.phase == IO_HEADER) {
        memcpy(b, "SQPJ", 4);
        b[4] = 1; b[5] = (uint8_t)(free_mode | (song_on << 1) | (song_looped << 2));
        b[6] = swing; b[7] = change_mode; b[8] = quantise; b[9] = clock_ports;
        b[10] = rec_grid; b[11] = rec_strength; b[12] = song_count;
        put16(b + 14, io.patterns);
        io.size = HEADER_BYTES; io.phase = IO_CURRENT;
    } else if (io.phase == IO_CURRENT) {
        for (unsigned t = 0; t < SEQ_TRACKS; ++t) b[t] = play[t].cur;
        io.size = SEQ_TRACKS; io.phase = IO_TRACK;
    } else if (io.phase == IO_TRACK) {
        const struct seq_track *k = &tracks[io.index];
        b[0] = k->channel; b[1] = k->ports; b[2] = k->flags; b[3] = k->colour; b[4] = k->pad_base; b[5] = k->arp;
        put16(b + 6, k->lane_mutes);
        memcpy(b + 8, k->name, SEQ_NAME);
        io.size = TRACK_BYTES;
        if (++io.index == SEQ_TRACKS) { io.index = 0; io.phase = IO_SCENE; }
    } else if (io.phase == IO_SCENE) {
        memcpy(b, scenes[io.index], SEQ_TRACKS);
        io.size = SEQ_TRACKS;
        if (++io.index == SEQ_SCENES) { io.index = 0; io.phase = song_count ? IO_SONG : IO_PATTERN; }
    } else if (io.phase == IO_SONG) {
        b[0] = song[io.index].scene; b[1] = song[io.index].repeats;
        io.size = 2;
        if (++io.index >= song_count) { io.index = 0; io.phase = IO_PATTERN; }
    } else if (io.phase == IO_EVENT) {
        const struct seq_event *e = &pool[io.id];
        b[0] = e->step & 127; b[1] = e->note; b[2] = e->velocity; b[3] = e->gate; b[4] = e->timing; b[5] = e->cond;
        io.size = EVENT_BYTES; io.id = e->next;
        if (!--io.left) io.phase = IO_PATTERN;
    } else {
        while (io.index < SEQ_SEQUENCES * SEQ_TRACKS && !listed(numbered(io.index))) ++io.index;
        if (io.index >= SEQ_SEQUENCES * SEQ_TRACKS) return 0;
        const struct seq_pattern *p = numbered(io.index);
        b[0] = io.index & 15; b[1] = (uint8_t)(io.index >> 4); b[2] = p->length; b[3] = p->rate;
        put16(b + 4, p->count);
        io.size = PATTERN_BYTES; io.id = p->head; io.left = p->count;
        if (io.left) io.phase = IO_EVENT;
        ++io.index;
    }
    return 1;
}
SEQ_SMALL int seq_save_read(uint8_t *data, unsigned room)
{
    unsigned n = 0;
    if (io.revision != revision) return -1;
    while (n < room) {
        if (io.fill == io.size) {
            io.fill = 0; io.size = 0;
            if (!save_record()) break;
        }
        data[n++] = io.buf[io.fill++];
    }
    return (int)n;
}

SEQ_SMALL void seq_load_begin(void)
{
    if (running) seq_stop();
    seq_init();
    memset(&io, 0, sizeof io);
    io.phase = IO_HEADER; io.size = HEADER_BYTES; io.last = -1; io.loading = 1;
}
static SEQ_SMALL int load_event(const uint8_t *b)
{
    struct seq_pattern *p = numbered((unsigned)io.last);
    unsigned step = b[0], note = b[1], notes = 0, locks = 0;
    if (step > 127 || note >= 128 + SEQ_SLOTS) return -1;
    if (note < 128) {
        if (!b[2] || b[2] > 127 || (b[4] & 63) < 8 || (b[4] & 63) > 55 || b[5] > SEQ_COND_LAST) return -1;
    } else if (b[2] > 127 || b[3] || b[4] > 95 || b[5] > 1) return -1;
    /* io.id is the last event, io.index the first one of its step. */
    if (p->count && step < step_of(io.id)) return -1;
    if (!p->count || step > step_of(io.id)) io.index = NIL;
    for (unsigned id = io.index; id != NIL; id = pool[id].next) {
        const struct seq_event *e = &pool[id];
        if (is_lock(e)) ++locks; else ++notes;
        if (e->note == note && (note < 128 || e->timing == b[4])) return -1;
    }
    if (note < 128 ? notes >= SEQ_STEP_NOTES : notes || locks >= SEQ_STEP_LOCKS) return -1;
    unsigned id = alloc_event();
    if (id == NIL) return -1;
    struct seq_event *e = &pool[id];
    e->step = (uint8_t)step; e->note = (uint8_t)note; e->velocity = b[2]; e->gate = b[3]; e->timing = b[4]; e->cond = b[5];
    link_after(p, p->count ? io.id : NIL, id);
    io.id = (uint16_t)id;
    if (io.index == NIL) io.index = (uint16_t)id;
    return 0;
}
static void next_pattern_or_end(void)
{
    io.phase = io.patterns ? IO_PATTERN : IO_DONE;
    io.size = io.patterns ? PATTERN_BYTES : 0;
}
/* One complete record in buf. */
static SEQ_SMALL int load_record(void)
{
    const uint8_t *b = io.buf;
    if (io.phase == IO_HEADER) {
        if (memcmp(b, "SQPJ", 4) || b[4] != 1 || b[5] > 7 || b[6] >= SEQ_SWINGS || b[7] >= SEQ_CHANGE_MODES ||
            b[8] >= SEQ_MUTE_MODES || b[9] > SEQ_PORTS_ALL || !grid_ok(b[10]) || b[11] > 100 || b[12] > SEQ_SONG ||
            b[13] || get16(b + 14) > SEQ_SEQUENCES * SEQ_TRACKS) return -1;
        free_mode = b[5] & 1; song_on = (b[5] >> 1) & 1; song_looped = (b[5] >> 2) & 1;
        swing = b[6]; change_mode = b[7]; quantise = b[8]; clock_ports = b[9];
        rec_grid = b[10]; rec_strength = b[11]; song_count = b[12];
        io.patterns = (uint16_t)get16(b + 14);
        io.phase = IO_CURRENT; io.size = SEQ_TRACKS;
    } else if (io.phase == IO_CURRENT) {
        for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
            if (b[t] >= SEQ_SEQUENCES) return -1;
            play[t].cur = b[t];
        }
        io.phase = IO_TRACK; io.size = TRACK_BYTES;
    } else if (io.phase == IO_TRACK) {
        struct seq_track *k = &tracks[io.index];
        if (b[0] > 15 || b[1] > SEQ_PORTS_ALL || b[2] > 7 || b[3] > 15 || b[4] > 127) return -1;
        for (unsigned i = 0, ended = 0; i < SEQ_NAME; ++i) {
            unsigned c = b[8 + i];
            if (!c) ended = 1;
            else if (ended || c < ' ' || c > '~') return -1;
        }
        k->channel = b[0]; k->ports = b[1]; k->flags = b[2]; k->colour = b[3]; k->pad_base = b[4]; k->arp = b[5];
        k->lane_mutes = (uint16_t)get16(b + 6);
        memcpy(k->name, b + 8, SEQ_NAME); k->name[SEQ_NAME] = 0;
        if (++io.index == SEQ_TRACKS) { io.index = 0; io.phase = IO_SCENE; io.size = SEQ_TRACKS; }
    } else if (io.phase == IO_SCENE) {
        for (unsigned t = 0; t < SEQ_TRACKS; ++t) {
            if (b[t] >= SEQ_SEQUENCES) return -1;
            scenes[io.index][t] = b[t];
        }
        if (++io.index == SEQ_SCENES) {
            io.index = 0;
            if (song_count) { io.phase = IO_SONG; io.size = 2; } else next_pattern_or_end();
        }
    } else if (io.phase == IO_SONG) {
        if (b[0] >= SEQ_SCENES || !b[1] || b[1] > 99) return -1;
        song[io.index].scene = b[0]; song[io.index].repeats = b[1];
        if (++io.index >= song_count) next_pattern_or_end();
    } else if (io.phase == IO_PATTERN) {
        int n = b[1] * 16 + b[0];
        if (b[0] >= SEQ_TRACKS || b[1] >= SEQ_SEQUENCES || n <= io.last || !b[2] || b[2] > SEQ_STEPS ||
            !rate_ok(b[3]) || get16(b + 4) > free_count) return -1;
        struct seq_pattern *p = numbered((unsigned)n);
        p->length = b[2]; p->rate = b[3];
        io.last = (int16_t)n; io.left = (uint16_t)get16(b + 4); --io.patterns;
        if (io.left) { io.phase = IO_EVENT; io.size = EVENT_BYTES; io.index = NIL; }
        else next_pattern_or_end();
    } else {
        if (load_event(b)) return -1;
        if (!--io.left) next_pattern_or_end();
    }
    return 0;
}
static SEQ_SMALL int load_fail(void)
{
    seq_init();
    io.phase = IO_FAILED; io.size = 0;
    return -1;
}
SEQ_SMALL int seq_load_write(const uint8_t *data, unsigned bytes)
{
    if (!io.loading || io.phase == IO_FAILED) return -1;
    for (unsigned i = 0; i < bytes; ++i) {
        if (io.phase == IO_DONE) return load_fail();    /* trailing bytes */
        io.buf[io.fill++] = data[i];
        if (io.fill < io.size) continue;
        io.fill = 0;
        if (load_record()) return load_fail();
    }
    return 0;
}
SEQ_SMALL int seq_load_end(void)
{
    if (!io.loading) return -1;
    io.loading = 0;
    if (io.phase != IO_DONE) return load_fail();
    ++revision;
    dirty = 0xffff;
    return 0;
}
