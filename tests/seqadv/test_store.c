/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* Host tests for the SeqAdv project storage (app/seqadv_store.c) on a simulated
 * NOR flash with power cuts and injected errors.
 * Build: cc -std=c11 -O2 -Wall -Wextra -Werror -Iapp tests/seqadv/test_store.c app/seqadv_store.c */
#include "seqadv_store.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned failures, checks;
#define CHECK(cond) do { ++checks; if (!(cond)) { ++failures; \
    if (failures < 40) fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); } } while (0)

enum { SECTORS = STORE_BYTES / STORE_SECTOR, PAY = STORE_SECTOR - 44 };

static uint32_t rng_state = 12345;
static uint32_t rnd(uint32_t n)
{
    rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
    return n ? rng_state % n : rng_state;
}

/* ---- simulated NOR flash ---- */

static uint8_t flash[STORE_BYTES], kept[STORE_KEEP_TO - STORE_KEEP_FROM];
static unsigned long erases[SECTORS], total_ops, violations, not_erased;
static long op_index, cut_at = -1, fail_at = -1;
static unsigned cut_len;                /* bytes of a write that land; for an erase: the variant */
static int dead, read_fails;
static struct { unsigned erase, bytes; } trace[4096];
static unsigned traced;

static int range_ok(uint32_t off, uint32_t n)
{
    int ok = n && n <= STORE_BYTES && off <= STORE_BYTES - n &&
             (off + n <= STORE_KEEP_FROM || off >= STORE_KEEP_TO);
    if (!ok) ++violations;
    return ok;
}
static void check_kept(void)
{
    if (memcmp(flash + STORE_KEEP_FROM, kept, sizeof kept)) ++violations;
}
static int sim_read(uint32_t off, void *data, uint32_t n)
{
    if (!range_ok(off, n) || dead || read_fails) return -1;
    memcpy(data, flash + off, n);
    return 0;
}
static void program(uint32_t off, const uint8_t *d, unsigned n)
{
    for (unsigned i = 0; i < n; ++i) {
        if (d[i] & ~flash[off + i]) ++not_erased;
        flash[off + i] &= d[i];
    }
}
static int sim_write(uint32_t off, const void *data, uint32_t n)
{
    if (!range_ok(off, n) || dead) return -1;
    long op = op_index++;
    ++total_ops;
    if (traced < 4096) { trace[traced].erase = 0; trace[traced++].bytes = n; }
    if (op == cut_at || op == fail_at) {
        program(off, data, cut_len < n ? cut_len : n);
        if (op == cut_at) dead = 1;
        check_kept();
        return -1;
    }
    program(off, data, n);
    check_kept();
    return memcmp(flash + off, data, n) ? -1 : 0;
}
static int sim_erase(uint32_t off)
{
    if (off % STORE_SECTOR) ++violations;
    if (!range_ok(off, STORE_SECTOR) || dead) return -1;
    long op = op_index++;
    ++total_ops;
    ++erases[off / STORE_SECTOR];
    if (traced < 4096) { trace[traced].erase = 1; trace[traced++].bytes = STORE_SECTOR; }
    if (op == cut_at || op == fail_at) {
        uint8_t *s = flash + off;
        switch (cut_len % 4) {
        case 0: for (unsigned i = 0; i < STORE_SECTOR; ++i) s[i] = (uint8_t)rnd(0); break;
        case 1: break;                                      /* nothing happened */
        case 2: memset(s, 0xff, STORE_SECTOR / 2); break;   /* header gone */
        default: memset(s + 1000, 0xff, STORE_SECTOR - 1000); break;    /* header intact */
        }
        if (op == cut_at) dead = 1;
        check_kept();
        return -1;
    }
    memset(flash + off, 0xff, STORE_SECTOR);
    check_kept();
    return 0;
}
static const struct store_flash device = { sim_read, sim_write, sim_erase };

static void power_on(void)
{
    dead = read_fails = 0; cut_at = fail_at = -1;
    unsigned long before = total_ops;
    CHECK(store_open(&device) == 0);
    CHECK(total_ops == before);         /* opening writes nothing */
    op_index = 0; traced = 0;
}
static void foreign(void)
{
    for (unsigned i = 0; i < STORE_BYTES; ++i) flash[i] = (uint8_t)rnd(0);
    for (unsigned s = 0; s < SECTORS; s += 3) memset(flash + s * STORE_SECTOR, s % 2 ? 0 : 0xff, STORE_SECTOR);
    for (unsigned s = 1; s < SECTORS; s += 7) memcpy(flash + s * STORE_SECTOR, "SQAD\1\1\3\0", 8);
    for (unsigned i = 0; i < sizeof kept; ++i) kept[i] = (uint8_t)(i * 7 + 3);
    memcpy(flash + STORE_KEEP_FROM, kept, sizeof kept);
}

/* ---- model ---- */

struct project { int used; uint32_t seed, size; char name[STORE_NAME + 1]; };
struct record { unsigned size; uint32_t seed; };      /* size 0: none */
struct model { struct project slot[STORE_SLOTS]; struct record settings; };
static struct model model;

static uint8_t content(uint32_t seed, uint32_t i)
{
    uint32_t x = (i + 1) * 2654435761u ^ seed * 40503u;
    return (uint8_t)(x >> 11 ^ x >> 23);
}
static struct { uint32_t seed, size, pos; long fail_from; int extra; } source;
static int source_read(uint8_t *data, unsigned room)
{
    if (source.fail_from >= 0 && source.pos >= (uint32_t)source.fail_from) return -1;
    uint32_t left = source.size + (uint32_t)source.extra - source.pos;
    if (room > left) room = left;
    if (room > 1 && !rnd(8)) room = 1 + rnd(room);
    for (unsigned i = 0; i < room; ++i) data[i] = content(source.seed, source.pos + i);
    source.pos += room;
    return (int)room;
}
static uint8_t sink[STORE_BYTES];
static uint32_t sunk;
static int sink_write(const uint8_t *data, unsigned n)
{
    if (sunk + n > sizeof sink) return -1;
    memcpy(sink + sunk, data, n);
    sunk += n;
    return 0;
}
static struct project make_project(uint32_t size)
{
    struct project p = { 1, rnd(0), size, "" };
    unsigned len = rnd(STORE_NAME + 1);
    for (unsigned i = 0; i < len; ++i) p.name[i] = (char)('A' + rnd(26));
    return p;
}
static int matches(unsigned slot, const struct project *p)
{
    sunk = 0;
    int r = store_load(slot, sink_write);
    if (!p->used) return r == -1 && !store_used(slot) && !store_size(slot) && !*store_name(slot);
    if (r || !store_used(slot) || store_size(slot) != p->size || strcmp(store_name(slot), p->name) || sunk != p->size)
        return 0;
    for (uint32_t i = 0; i < sunk; ++i) if (sink[i] != content(p->seed, i)) return 0;
    return 1;
}
static int settings_match(const struct record *s)
{
    uint8_t data[STORE_SETTINGS];
    int n = store_settings_read(data, sizeof data);
    if (!s->size) return n == -1;
    if (n != (int)s->size) return 0;
    for (unsigned i = 0; i < s->size; ++i) if (data[i] != content(s->seed, i)) return 0;
    return 1;
}
static void verify_all(const struct model *m)
{
    for (unsigned i = 0; i < STORE_SLOTS; ++i) CHECK(matches(i, &m->slot[i]));
    CHECK(settings_match(&m->settings));
}

/* ---- operations ---- */

static int run_save(unsigned slot, const struct project *p)
{
    struct store_stream st = { p->size, source_read };
    source.seed = p->seed; source.size = p->size; source.pos = 0; source.fail_from = -1; source.extra = 0;
    int r = store_save_begin(slot, p->name, &st);
    if (r) return r;
    do {
        unsigned long before = total_ops;
        unsigned t = traced;
        r = store_save_step();
        /* one erase, or one sector's payload and header */
        if (total_ops - before > 1 && t < 4096) for (unsigned i = t; i < traced; ++i) CHECK(!trace[i].erase);
        CHECK(total_ops - before <= PAY / 256 + 2);
    } while (r == 1);
    CHECK(!store_saving());
    return r;
}
static int run_settings(const struct record *s)
{
    uint8_t data[STORE_SETTINGS];
    for (unsigned i = 0; i < s->size; ++i) data[i] = content(s->seed, i);
    return store_settings_write(data, s->size);
}
static void must_save(unsigned slot, uint32_t size)
{
    struct project p = make_project(size);
    CHECK(run_save(slot, &p) == 0);
    model.slot[slot] = p;
    CHECK(matches(slot, &p));
}
static void must_delete(unsigned slot)
{
    CHECK(store_delete(slot) == 0);
    memset(&model.slot[slot], 0, sizeof model.slot[slot]);
    CHECK(matches(slot, &model.slot[slot]));
}
static void must_settings(unsigned size)
{
    struct record s = { size, rnd(0) };
    CHECK(run_settings(&s) == 0);
    model.settings = s;
    CHECK(settings_match(&s));
}
static void fresh(void)
{
    foreign();
    memset(&model, 0, sizeof model);
    power_on();
}

/* ---- tests ---- */

static void test_basics(void)
{
    fresh();
    CHECK(store_ready());
    verify_all(&model);
    CHECK(store_free() == 127u * PAY);
    static const uint32_t sizes[] = { 0, 1, PAY - 1, PAY, PAY + 1, 3 * PAY, 100 * 1024 };
    for (unsigned i = 0; i < sizeof sizes / sizeof *sizes; ++i) must_save(i, sizes[i]);
    must_settings(1);
    must_settings(STORE_SETTINGS);
    power_on();
    verify_all(&model);
    must_delete(3);
    must_delete(3);
    must_delete(15);
    power_on();
    verify_all(&model);

    struct project p = make_project(10000);
    struct store_stream st = { p.size, source_read };
    CHECK(store_save_begin(STORE_SLOTS, "x", &st) == -1);
    CHECK(store_delete(STORE_SLOTS) == -1);
    CHECK(store_load(STORE_SLOTS, sink_write) == -1);
    CHECK(store_settings_write("a", 0) == -1);
    CHECK(store_settings_write(flash, STORE_SETTINGS + 1) == -1);
    CHECK(store_save_step() == -1);
    st.size = 0xffffffffu;
    CHECK(store_save_begin(0, "x", &st) == -2);
    uint8_t small[4];
    CHECK(store_settings_read(small, sizeof small) == 4 && small[3] == content(model.settings.seed, 3));

    /* During a save: old data readable, delete refused, settings allowed, cancel. */
    st.size = p.size;
    for (unsigned steps = 0; steps < 6; ++steps) {
        source.seed = p.seed; source.size = p.size; source.pos = 0; source.fail_from = -1; source.extra = 0;
        CHECK(store_save_begin(6, p.name, &st) == 0);
        CHECK(store_saving());
        CHECK(store_save_begin(5, p.name, &st) == -1);
        for (unsigned i = 0; i < steps; ++i) CHECK(store_save_step() == 1);
        CHECK(store_delete(6) == -1);
        must_settings(20 + steps);
        CHECK(matches(6, &model.slot[6]));
        store_save_cancel();
        CHECK(!store_saving() && store_save_step() == -1);
        verify_all(&model);
    }
    power_on();
    verify_all(&model);

    /* Stream errors, too short, too long. */
    for (unsigned kind = 0; kind < 3; ++kind) {
        source.seed = p.seed; source.size = p.size; source.pos = 0;
        source.fail_from = kind ? -1 : 5000;
        source.extra = kind == 1 ? -1 : kind == 2 ? 1 : 0;
        CHECK(store_save_begin(6, p.name, &st) == 0);
        int r;
        while ((r = store_save_step()) == 1) {}
        CHECK(r < 0 && !store_saving());
        verify_all(&model);
        power_on();
        verify_all(&model);
    }

    /* A refusing sink. */
    sunk = sizeof sink;
    CHECK(store_load(6, sink_write) == -3);

    /* Damaged payload: nothing is handed out. */
    for (unsigned s = 0; s < SECTORS; ++s) {
        uint8_t *b = flash + s * STORE_SECTOR;
        if (s * STORE_SECTOR >= STORE_KEEP_FROM && s * STORE_SECTOR < STORE_KEEP_TO) continue;
        if (!memcmp(b, "SQAD", 4) && b[5] == 1 && b[6] == 1) b[100] ^= 1;    /* slot 1: size 1 */
    }
    sunk = 0;
    CHECK(store_load(1, sink_write) == 0);              /* byte 100 is beyond its payload */
    for (unsigned s = 0; s < SECTORS; ++s) {
        uint8_t *b = flash + s * STORE_SECTOR;
        if (s * STORE_SECTOR >= STORE_KEEP_FROM && s * STORE_SECTOR < STORE_KEEP_TO) continue;
        if (!memcmp(b, "SQAD", 4) && b[5] == 1 && b[6] == 1) b[44] ^= 1;
    }
    sunk = 0;
    CHECK(store_load(1, sink_write) == -2 && sunk == 0);

    /* Unreadable flash: everything fails, nothing is written. */
    read_fails = 1;
    unsigned long before = total_ops;
    CHECK(store_open(&device) == -1);
    CHECK(!store_ready() && !store_used(0) && !store_free() && !*store_name(0) && !store_size(0));
    CHECK(store_save_begin(0, "x", &st) == -1 && store_delete(0) == -1);
    CHECK(store_settings_write("a", 1) == -1 && store_settings_read(small, 4) == -1);
    CHECK(total_ops == before);
}

/* Cut power at every class of position in one operation. */
enum op { OP_SAVE, OP_DELETE, OP_SETTINGS };
static uint8_t snapshot[STORE_BYTES];
static unsigned long cuts;

static int apply(enum op op, unsigned slot, const struct project *p, const struct record *s)
{
    return op == OP_SAVE ? run_save(slot, p) : op == OP_DELETE ? store_delete(slot) : run_settings(s);
}
static void cut_everywhere(enum op op, unsigned slot, uint32_t size)
{
    struct model before = model, after = model;
    struct project p = make_project(size);
    struct record s = { 100, rnd(0) };
    if (op == OP_SAVE) after.slot[slot] = p;
    else if (op == OP_DELETE) memset(&after.slot[slot], 0, sizeof after.slot[slot]);
    else after.settings = s;

    memcpy(snapshot, flash, sizeof flash);
    power_on();
    CHECK(apply(op, slot, &p, &s) == 0);
    verify_all(&after);
    static struct { unsigned erase, bytes; } list[4096];
    unsigned n = traced;
    memcpy(list, trace, n * sizeof *list);
    CHECK(n > 0);

    for (unsigned at = 0; at < n; ++at) {
        unsigned len = list[at].bytes;
        unsigned lengths[64], count = 0;
        if (list[at].erase) for (unsigned v = 0; v < 4; ++v) lengths[count++] = v;
        else if (len == 44) for (unsigned v = 0; v <= 44; ++v) lengths[count++] = v;
        else {
            lengths[count++] = 0; lengths[count++] = 1; lengths[count++] = len / 2;
            lengths[count++] = len - 1; lengths[count++] = len;
        }
        for (unsigned k = 0; k < count; ++k) {
            /* Power cut, then once the same spot as a mere I/O error. */
            for (unsigned power = 0; power < 2; ++power) {
                if (!power && len != 44 && !list[at].erase && k != 2) continue;
                if (!power && len == 44 && k % 11) continue;
                memcpy(flash, snapshot, sizeof flash);
                power_on();
                if (power) cut_at = at; else fail_at = at;
                cut_len = lengths[k];
                int r = apply(op, slot, &p, &s);
                ++cuts;
                if (power) power_on();
                else fail_at = -1;
                int is_new = op == OP_SETTINGS ? settings_match(&after.settings) : matches(slot, &after.slot[slot]);
                const struct model *now = is_new ? &after : &before;
                if (!power) CHECK((r == 0) == is_new);
                verify_all(now);
                /* It must stay that way while the sectors around get reused. */
                if (at + 3 >= n || !(k % 16)) {
                    model = *now;
                    unsigned other = (slot + 1) % STORE_SLOTS;
                    for (unsigned j = 0; j < 3; ++j) if (store_free() > 3u * PAY) must_save(other, 2 * PAY + j);
                    must_settings(7);
                    power_on();
                    verify_all(&model);
                }
            }
        }
    }
    memcpy(flash, snapshot, sizeof flash);
    model = before;
    power_on();
    CHECK(apply(op, slot, &p, &s) == 0);
    model = after;
    verify_all(&model);
}
static void test_cuts(void)
{
    fresh();
    cut_everywhere(OP_SAVE, 0, 2 * PAY + 100);          /* first save into foreign flash */
    cut_everywhere(OP_SETTINGS, 0, 0);
    cut_everywhere(OP_SETTINGS, 0, 0);
    cut_everywhere(OP_SAVE, 0, PAY + 7);                /* overwrite */
    cut_everywhere(OP_SAVE, 1, 0);
    cut_everywhere(OP_DELETE, 0, 0);                    /* older versions still in flash */
    cut_everywhere(OP_SAVE, 0, 300);                    /* over a tombstone */
    cut_everywhere(OP_DELETE, 0, 0);

    fresh();                                            /* nearly full: old sectors are reused */
    must_settings(10);
    for (unsigned i = 0; i < 7; ++i) must_save(i, 14 * PAY);
    must_save(7, 14 * PAY);
    must_save(2, 2 * PAY);
    must_delete(3);
    cut_everywhere(OP_SAVE, 4, 14 * PAY - 5);
    cut_everywhere(OP_DELETE, 5, 0);
    /* Reusing old sectors can release tombstones, so fill until it holds. */
    for (unsigned i = 8; i < STORE_SLOTS && store_free() > 2 * PAY; i += i == 8 ? 2 : 1)
        must_save(i, store_free() - 2 * PAY);
    CHECK(store_free() == 2 * PAY);
    cut_everywhere(OP_SAVE, 9, 2 * PAY);                /* takes the very last free room */
    CHECK(store_free() == 0);
    cut_everywhere(OP_DELETE, 9, 0);
    cut_everywhere(OP_SETTINGS, 0, 0);
}

static void test_full(void)
{
    fresh();
    unsigned n = 0;
    while (n < STORE_SLOTS && store_free() >= 100 * 1024) must_save(n++, 100 * 1024);
    CHECK(n == 4);
    struct project p = make_project(100 * 1024);
    unsigned long before = total_ops;
    CHECK(run_save(n, &p) == -2);
    CHECK(run_save(0, &p) == -2);                       /* the old one has to stay beside the new */
    CHECK(total_ops == before);
    verify_all(&model);
    must_save(n, store_free());                         /* exactly the rest */
    CHECK(store_free() == 0);                           /* two spares left: settings and a delete */
    must_settings(30);
    CHECK(store_free() == 0);
    p = make_project(1);
    CHECK(run_save(10, &p) == -2 && run_save(0, &p) == -2);
    for (unsigned i = 0; i < 300; ++i) must_settings(1 + i % 200);
    power_on();
    verify_all(&model);
    for (unsigned i = 0; i <= n; ++i) must_delete(i);
    power_on();
    verify_all(&model);
    CHECK(store_free() >= 120u * PAY);
    must_save(0, 100 * 1024);

    /* Sixteen slots, filled to the brim, then delete and save again, often. */
    fresh();
    for (unsigned i = 0; i < 15; ++i) must_save(i, 8 * PAY);
    must_save(15, store_free());
    must_settings(8);
    CHECK(store_free() == 0);
    for (unsigned round = 0; round < 300; ++round) {
        unsigned slot = rnd(STORE_SLOTS);
        must_delete(slot);
        must_settings(1 + rnd(STORE_SETTINGS));
        CHECK(store_free() >= (round ? 0 : 1u));
        if (store_free()) must_save(slot, rnd(store_free() + 1) % (8 * PAY));
        if (round % 25 == 0) { power_on(); verify_all(&model); }
    }
    verify_all(&model);
}

static uint32_t random_size(void)
{
    unsigned k = rnd(100);
    return k < 45 ? rnd(PAY * 2) : k < 70 ? rnd(8 * PAY) : 1 + rnd(100 * 1024);
}
static void test_random(void)
{
    unsigned done[3] = { 0 }, full = 0, failed = 0, cut = 0;
    fresh();
    for (unsigned round = 0; round < 5000; ++round) {
        enum op op = rnd(10) < 6 ? OP_SAVE : rnd(2) ? OP_DELETE : OP_SETTINGS;
        unsigned slot = rnd(STORE_SLOTS), inject = rnd(10);
        struct model after = model;
        struct project p = make_project(random_size());
        struct record s = { 1 + rnd(STORE_SETTINGS), rnd(0) };
        if (op == OP_SAVE) after.slot[slot] = p;
        else if (op == OP_DELETE) memset(&after.slot[slot], 0, sizeof after.slot[slot]);
        else after.settings = s;

        op_index = 0; traced = 0;
        long span = op == OP_SAVE ? 1 + (long)(p.size / PAY + 1) * 19 : 3;
        if (inject == 0) cut_at = (long)rnd((uint32_t)span);
        else if (inject == 1) fail_at = (long)rnd((uint32_t)span);
        cut_len = rnd(4) ? rnd(300) : rnd(46);
        int r = apply(op, slot, &p, &s);
        int power_lost = dead;
        if (power_lost) { ++cut; power_on(); }
        cut_at = fail_at = -1;

        int is_new;
        if (op == OP_SETTINGS) is_new = settings_match(&after.settings);
        else is_new = matches(slot, &after.slot[slot]);
        if (!power_lost) CHECK((r == 0) == is_new);
        if (r == -2) ++full;
        else if (r) ++failed;
        if (is_new) { model = after; ++done[op]; }
        CHECK(op == OP_SETTINGS ? settings_match(&model.settings) : matches(slot, &model.slot[slot]));
        if (power_lost || round % 40 == 0) verify_all(&model);
        if (round % 97 == 0) { power_on(); verify_all(&model); }
    }
    verify_all(&model);
    printf("random: %u saves, %u deletes, %u settings, %u no room, %u failed, %u power cuts\n",
           done[0], done[1], done[2], full, failed, cut);
}

static void wear_report(const char *what)
{
    unsigned long lo = ~0ul, hi = 0, sum = 0;
    unsigned n = 0, idle = 0;
    for (unsigned s = 0; s < SECTORS; ++s) {
        if (s * STORE_SECTOR >= STORE_KEEP_FROM && s * STORE_SECTOR < STORE_KEEP_TO) { CHECK(!erases[s]); continue; }
        if (!erases[s] || erases[s] == 1) { ++idle; continue; }      /* pinned by a static project */
        if (erases[s] < lo) lo = erases[s];
        if (erases[s] > hi) hi = erases[s];
        sum += erases[s];
        ++n;
    }
    printf("wear (%s): %u sectors rotate, erases min %lu / mean %lu / max %lu; %u pinned\n",
           what, n, lo, n ? sum / n : 0, hi, idle);
    CHECK(n && hi <= lo + lo / 4 + 4);
}
static void test_wear(void)
{
    fresh();
    memset(erases, 0, sizeof erases);
    for (unsigned i = 0; i < 20000; ++i) must_settings(64);
    wear_report("settings only");

    fresh();
    for (unsigned i = 0; i < 4; ++i) must_save(i, 10 * PAY);        /* static */
    memset(erases, 0, sizeof erases);
    for (unsigned i = 0; i < 3000; ++i) {
        must_save(4 + i % 3, 1000 + rnd(2 * PAY));
        must_settings(32);
        if (i % 200 == 0) power_on();                               /* the ring position survives */
    }
    verify_all(&model);
    wear_report("4 static projects, 3 busy, reopening");
}

int main(void)
{
    test_basics();
    test_cuts();
    printf("cuts: %lu interrupted operations\n", cuts);
    test_full();
    test_random();
    test_wear();
    CHECK(violations == 0);
    CHECK(not_erased == 0);
    CHECK(!memcmp(flash + STORE_KEEP_FROM, kept, sizeof kept));
    printf("seqadv store: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
