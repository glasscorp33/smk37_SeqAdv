/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SeqAdv screens, pad colours and button lights (M3). Included by screen.c
 * after seqadv_ui.inc. Drawn in the two passes of screen.c; the text sizes are
 * 14 px for values and names, 7 px only for captions. */
/* One walk of the shown pattern per edit, kept: the pads and the screen ask
 * for these many times a frame, between two MIDI sends. */
static struct { uint32_t revision, where; uint16_t first[16], note[16]; uint8_t locks[16]; uint32_t used[4]; } sq_page_cache;
static void sq_look(void)
{
    unsigned s = sq_seq(), drum = (unsigned)sq_is_drum(), wanted = sq_lane_note(sq.lane);
    uint32_t where = 1U | sq.track << 1 | s << 5 | (uint32_t)sq.page << 9 | drum << 13 | wanted << 14, revision = seq_revision();
    if (sq_page_cache.where == where && sq_page_cache.revision == revision) return;
    sq_page_cache.where = where; sq_page_cache.revision = revision;
    for (unsigned i = 0; i < 16; ++i) { sq_page_cache.first[i] = sq_page_cache.note[i] = SEQ_NIL; sq_page_cache.locks[i] = 0; }
    memset(sq_page_cache.used, 0, sizeof sq_page_cache.used);
    for (unsigned id = seq_first(sq.track, s); id != SEQ_NIL; id = seq_event(id)->next) {
        const struct seq_event *e = seq_event(id);
        unsigned step = e->step & 127U, i = step - sq.page * 16U, shown = e->note < 128 && (!drum || e->note == wanted);
        if (shown) sq_page_cache.used[step / 32U] |= 1U << (step % 32U);
        if (i >= 16) continue;
        if (sq_page_cache.first[i] == SEQ_NIL) sq_page_cache.first[i] = (uint16_t)id;
        if (e->note >= 128) sq_page_cache.locks[i] = 1;
        else if (shown && sq_page_cache.note[i] == SEQ_NIL) sq_page_cache.note[i] = (uint16_t)id;
    }
}
/* ---- What the eight pads x 2 are right now ---- one description for the
 * pad colours, the tiles on the screen and the simulator's pad labels. */
enum { T_OFF, T_DIM, T_ON, T_CURRENT, T_QUEUED, T_PLAYHEAD };
struct sq_tile { char label[6]; uint8_t state; uint32_t rgb; };
static unsigned sq_blink(void) { return fm1_millis() / 250U & 1U; }
static uint32_t sq_track_rgb(unsigned track) { return sq_colours[seq_track(track)->colour & 15U]; }
static void sq_tile_name(struct sq_tile *t, const char *name)
{ unsigned i = 0; for (; i < sizeof t->label - 1 && name[i]; ++i) t->label[i] = name[i]; t->label[i] = 0; }
static unsigned sq_sequence_used(unsigned sq_)
{
    if (seq_free()) return seq_pattern(sq.track, sq_)->count != 0;
    for (unsigned t = 0; t < SEQ_TRACKS; ++t) if (seq_pattern(t, sq_)->count) return 1;
    return 0;
}
static void sq_tile_track(struct sq_tile *t, unsigned track, int mutes)
{
    t->rgb = sq_track_rgb(track); sq_number(t->label, track + 1L, 1);
    if (!mutes) t->state = track == sq.track ? T_CURRENT : T_DIM;
    else t->state = seq_mute_pending(track) ? T_QUEUED : seq_muted(track) ? T_DIM : T_ON;
}
static void sq_tile(unsigned pad, struct sq_tile *t)
{
    unsigned layer = sq_layer(), s = sq_seq(), sound = sq_pad_sound(pad);
    t->label[0] = 0; t->state = T_OFF; t->rgb = sq_track_rgb(sq.track);
    if (sq.view == VIEW_SONG && layer == SQ_NONE) layer = B_SEQ;
    switch (layer) {
    case B_PARA: sq_tile_track(t, pad, 0); return;
    case B_REPEAT:
        if (sq.pads != PADS_TRACK) break;
        t->rgb = pad < 8 ? 0x5fd7ff : 0xff4040;
        if (pad < 8) { char *p = sq_put(t->label, "1/"); p = sq_number(p, 16 / (sq_loops[pad] % 3U ? sq_loops[pad] : sq_loops[pad] * 2 / 3), 1); if (sq_loops[pad] % 3U == 0) sq_put(p, "."); }
        else if (pad == SQ_PAD_FILL) sq_tile_name(t, "FILL");
        else return;
        t->state = sq.performing == pad || (pad == SQ_PAD_FILL && seq_filling()) ? T_CURRENT : T_DIM;
        return;
    case B_SEQ:
        sq_number(t->label, pad + 1L, 1);
        t->rgb = seq_free() ? t->rgb : 0x5fd7ff;
        t->state = pad == s ? T_CURRENT : seq_queued(sq.track) == (int)pad ? T_QUEUED : sq_sequence_used(pad) ? T_ON : T_DIM;
        return;
    case B_PATCH:
        if (sq_is_drum()) { sq_step_note(t->label, sq_lane_note(sound)); t->state = seq_lane_muted(sq.track, sound) ? T_DIM : T_ON; }
        return;
    case B_ARP: if (pad < PLAY_ARP_MODES) { sq_tile_name(t, play_arp_name(pad)); t->state = pad == pr.arp_mode ? T_CURRENT : T_DIM; } return;
    case B_SCALE: if (pad < PLAY_SCALES) { sq_tile_name(t, pad ? play_scale_name(pad) : "OFF"); t->state = pad == (sq.scale_on ? pr.scale : 0U) ? T_CURRENT : T_DIM; } return;
    case B_CHORD: if (pad < PLAY_CHORDS) { sq_tile_name(t, pad ? play_chord_name(pad) : "OFF"); t->state = pad == (sq.chord_on ? pr.chord : 0U) ? T_CURRENT : T_DIM; } return;
    case B_GLOBE:
        if (pad < SQ_PROJECTS) { sq_number(t->label, pad + 1L, 1); t->rgb = 0xffd84a; t->state = pad == pr.slot ? T_CURRENT : store_used(pad) ? T_ON : T_DIM; }
        return;
    default: break;
    }
    if (sq.pads == PADS_STEP) {
        unsigned step = sq.page * 16U + pad;
        if (step >= seq_pattern(sq.track, s)->length) return;
        sq_look();
        unsigned first = sq_page_cache.note[pad];
        if (first != SEQ_NIL) { sq_step_note(t->label, seq_event(first)->note); t->state = T_ON; } else { sq_number(t->label, step + 1L, 1); t->state = T_DIM; }
        if (sq.pads_down & (1U << pad)) t->state = T_CURRENT;
        else if (seq_running() && step == seq_position(sq.track)) t->state = T_PLAYHEAD;
        return;
    }
    if (sq.pads == PADS_PLAY) {
        if (sq.second) { sq_number(t->label, sq_level_velocity(pad), 1); t->state = sound >= 8 ? T_ON : T_DIM; return; }
        sq_step_note(t->label, sq_pad_note(pad));
        t->state = sq_is_drum() && seq_lane_muted(sq.track, sound) ? T_DIM : sq_is_drum() && sound == sq.lane ? T_CURRENT : T_ON;
        return;
    }
    if (pr.pad_layout) sq_tile_track(t, pad, sq.shift);
    else sq_tile_track(t, sq.bank * 8U + pad % 8U, pad >= 8);
}
static uint32_t sq_level(uint32_t rgb, unsigned level)     /* level 0..256 */
{ return (((rgb >> 16 & 255U) * level >> 8) << 16) | (((rgb >> 8 & 255U) * level >> 8) << 8) | ((rgb & 255U) * level >> 8); }
/* Pad colours (app/board/panel.c; sent only on change). */
uint32_t seqadv_pad_color(unsigned pad)
{
    struct sq_tile t;
    if (pad >= SQ_PADS) return 0;
    if (sq.counting) return (uint32_t)sq.count_ticks % SEQ_PPQN > SEQ_PPQN * 3U / 4U ? 0x300404 : 0;     /* count-in flash */
    sq_tile(pad, &t);
    switch (t.state) {
    case T_DIM: return sq.pads == PADS_STEP && sq_layer() == SQ_NONE ? 0x040404 : sq_level(t.rgb, 10);
    case T_ON: return sq_level(t.rgb, 48);
    case T_CURRENT: return sq_level(t.rgb, 110);
    case T_QUEUED: return sq_level(t.rgb, sq_blink() ? 60 : 8);
    case T_PLAYHEAD: return 0x303030;
    default: return 0;
    }
}
void seqadv_pad_label(unsigned pad, char out[8])
{
    struct sq_tile t;
    memset(out, 0, 8);
    if (pad >= SQ_PADS) return;
    sq_tile(pad, &t);
    char *p = sq_put(out, t.label);
    static const char marks[6] = {0, 0, '+', '*', '?', '>'};
    *p = marks[t.state];
}
/* Every button light, by the button's own number: lit = on, or what it holds. */
static uint32_t sq_led_shadow;
uint32_t seqadv_leds(void) { return sq_led_shadow; }
static void sq_leds(void)
{
    uint32_t want = 0;
#define LIT(id, on) want |= (uint32_t)((on) != 0) << (id)
    LIT(B_PLAY, seq_running() || (sq.counting && sq_blink())); LIT(B_REC, sq.rec);
    LIT(B_SEQ, sq.pads == PADS_STEP); LIT(B_PATCH, sq.pads == PADS_PLAY); LIT(B_PARA, sq.pads == PADS_TRACK && sq.view == VIEW_MAIN);
    LIT(B_GLOBE, sq.view != VIEW_MAIN); LIT(B_ARP, sq.arp_on); LIT(B_REPEAT, sq.repeat_on); LIT(B_SCALE, sq.scale_on || seq_transposition());
    LIT(B_CHORD, sq.chord_on); LIT(B_FX, sq.hold == B_FX || seq_can_undo()); LIT(B_OCT_DOWN, sq.octave < 0); LIT(B_OCT_UP, sq.octave > 0);
    if (sq.hold != SQ_NONE) LIT(sq.hold, 1);
#undef LIT
#ifndef FM1_OPEN_WEB
    uint32_t changed = sq.leds == ~0U ? 0x3ffffU : want ^ sq.leds;
    for (unsigned i = B_LEFT; i < B_COUNT; ++i)     /* KNOB BANK and FADER BANK: panel.c */
        if ((changed & (1U << i)) && i != B_BT) smk37_led(i, want >> i & 1U);
#else
    static const uint8_t raw[14] = {B_OCT_DOWN, B_OCT_UP, B_FX, B_SCALE, B_CHORD, B_CHORD, B_PARA, B_GLOBE, B_PATCH, B_RIGHT, B_ARP, B_SEQ, B_PLAY, B_REC};
    for (unsigned i = 0; i < 14; ++i) fm1_led_set(i, want >> raw[i] & 1U);
#endif
    sq.leds = sq_led_shadow = want;
}

/* ---- Screens ---- */
#define SQ_RGB(c) ((uint16_t)((((c) >> 8) & 0xf800U) | (((c) >> 5) & 0x07e0U) | (((c) >> 3) & 0x001fU)))
enum {
    C_HEADER = SQ_RGB(0x15161a), C_WHITE = 0xffff, C_CAPTION = SQ_RGB(0xa8adb5), C_LIGHT = SQ_RGB(0xd8d8d8), C_LINE = SQ_RGB(0x33363c),
    C_EMPTY = SQ_RGB(0x4a4d55), C_FAINT = SQ_RGB(0x7c818a), C_CARD = SQ_RGB(0x23262d), C_YELLOW = SQ_RGB(0xffd84a), C_CYAN = SQ_RGB(0x5fd7ff),
    C_GREEN = SQ_RGB(0x59e36b), C_RED = SQ_RGB(0xff4040), C_SELECT = SQ_RGB(0x2f3d52)
};
static uint16_t sq_565(uint32_t rgb) { return SQ_RGB(rgb); }
static void sq_box(unsigned x, unsigned y, unsigned w, unsigned h, uint16_t c)
{ paint_fill(x, y, w, 1, c); paint_fill(x, y + h - 1, w, 1, c); paint_fill(x, y, 1, h, c); paint_fill(x + w - 1, y, 1, h, c); }
static unsigned sq_width(const char *s, unsigned scale) { return (unsigned)strlen(s) * 6U * scale; }
/* Largest scale (at most max) that fits width; centred. */
static void sq_centre(unsigned x, unsigned y, unsigned w, unsigned h, const char *s, unsigned max, uint16_t c, uint16_t back)
{
    while (max > 1 && sq_width(s, max) - max > w) --max;
    unsigned tw = sq_width(s, max);
    if (tw) tw -= max;
    text(x + (tw < w ? (w - tw) / 2U : 0), y + (7U * max < h ? (h - 7U * max) / 2U : 0), s, max, c, back);
}
/* One signature slot per widget; see paint_changed in screen.c. */
enum { W_BACK, W_PLAY, W_BPM, W_SEQ, W_POS, W_CHIP, W_TITLE = W_CHIP + 8, W_SUB, W_TILE, W_CELL = W_TILE + 16, W_STRIP = W_CELL + 8,
       W_FADER = W_STRIP + 8, W_TOAST = W_FADER + 4, W_HINT, W_ROW, W_COLUMN = W_ROW + 16, W_LINE = W_COLUMN + 16, W_UNDER = W_LINE + 12, W_COUNT };
static uint32_t sq_slot[W_COUNT];
static int sq_changed(unsigned widget, uint32_t sig) { return paint_changed(&sq_slot[widget], sig); }
static uint32_t sq_sig(uint32_t seed, const char *s) { return signature(seed + 5381U, s, (unsigned)strlen(s)); }

static const char *const sq_global_names[8] = {"TEMPO", "SWING %", "LENGTH", "STEP RATE", "NOTE LEN", "TIMING", "STRENGTH", "TRANSPOSE"};
static char *sq_signed(char *p, int v) { if (v > 0) *p++ = '+'; return sq_number(p, v, 1); }
static void sq_global_text(unsigned id, char *s)
{
    switch (id) {
    case 0: sq_number(s, (long)seqadv_clock.bpm, 1); break;
    case 1: sq_number(s, (long)seq_swing_percent(seq_swing()), 1); break;
    case 2: sq_number(s, seq_pattern(sq.track, sq_seq())->length, 1); break;
    case 3: sq_rate_name(s, seq_pattern(sq.track, sq_seq())->rate); break;
    case 4: sq_put(sq_number(s, (long)(seq_gate_ticks(pr.gate) * 100U / SEQ_STEP_TICKS), 1), "%"); break;
    case 5: if (seq_record_grid()) sq_rate_name(s, seq_record_grid()); else sq_put(s, "OFF"); break;
    case 6: sq_put(sq_number(s, (long)seq_record_strength(), 1), "%"); break;
    default: sq_signed(s, seq_transposition()); break;
    }
}
static char *sq_cond_name(char *s, unsigned cond)
{
    static const char names[][6] = {"FILL", "!FILL", "1ST", "!1ST", "PRE", "!PRE", "1:2", "2:2", "1:3", "2:3", "3:3", "1:4", "2:4", "3:4", "4:4", "1:8", "8:8"};
    return cond >= SEQ_COND_FILL && cond <= SEQ_COND_LAST ? sq_put(s, names[cond - SEQ_COND_FILL]) : sq_put(s, "-");
}
/* The first note of the step shown on the STEP page. */
static unsigned sq_shown_note(unsigned step)
{
    sq_look();
    return step / 16U == sq.page ? sq_page_cache.note[step % 16U] : SEQ_NIL;
}
/* What each knob does and its value, for the eight cells. Empty name: nothing. bar -1: no bar. */
struct sq_cell { char name[10], value[10]; int bar; unsigned lock; };
static void sq_cell(unsigned i, struct sq_cell *c)
{
    static const char *const arp[5] = {"MODE", "RATE", "OCTAVES", "GATE %", "LATCH"}, *const on[2] = {"OFF", "ON"};
    static const char *const step_names[8] = {"NOTE", "VELOCITY", "LENGTH", "NUDGE", "CHANCE", "CONDITION", "RATCHET", "LOCKS"};
    static const char *const change[SEQ_CHANGE_MODES] = {"NOW", "BAR", "END"};
    unsigned layer = sq_layer();
    c->name[0] = c->value[0] = 0; c->bar = -1; c->lock = 0;
    if (sq.shift && fm1_millis() - sq.shift_since >= SQ_TAP_MS) { sq_put(c->name, sq_global_names[i]); sq_global_text(i, c->value); return; }
    switch (layer) {
    case B_ARP:
        if (i > 4) return;
        sq_put(c->name, arp[i]);
        if (i == 0) sq_put(c->value, play_arp_name(pr.arp_mode)); else if (i == 1) sq_rate_name(c->value, pr.arp_rate);
        else if (i == 4) sq_put(c->value, on[pr.arp_latch]); else sq_number(c->value, i == 2 ? pr.arp_octaves : pr.arp_gate, 1);
        return;
    case B_REPEAT: if (!i) { sq_put(c->name, "RATE"); sq_rate_name(c->value, pr.repeat_rate); } return;
    case B_SCALE: if (!i) { sq_put(c->name, "ROOT"); char *p = sq_note_name(c->value, pr.root); p[-2] = 0; } return;
    case B_GLOBE:
        if (!i) { sq_put(c->name, "FREE"); sq_put(sq_number(c->value, (long)(store_free() / 1024U), 1), "K"); }
        else if (i == 1) { sq_put(c->name, "DELETE"); if (sq.delete_slot) sq_number(c->value, sq.delete_slot, 1); else sq_put(c->value, "-"); }
        return;
    case B_SEQ:
        if (!i) { sq_put(c->name, "TRACKS"); sq_put(c->value, seq_free() ? "FREE" : "LINK"); }
        else if (i == 1) { sq_put(c->name, "CHANGE"); sq_put(c->value, change[seq_change()]); }
        else if (i == 2) { sq_put(c->name, "SONG"); sq_put(c->value, on[seq_song_on()]); }
        return;
    case SQ_NONE: break;
    default: return;
    }
    if (sq.pads == PADS_STEP && !sq.step_page) {
        unsigned step = sq_edit_first(), e = sq_shown_note(step);
        const struct seq_event *ev = seq_event(e);
        sq_put(c->name, i || !sq_is_drum() ? step_names[i] : "SOUND");
        if (i == 7) { 
            long n = 0;
            for (unsigned k = sq_page_cache.first[step % 16U]; k != SEQ_NIL; k = seq_step_next(k)) n += seq_event(k)->note >= 128;
            sq_number(c->value, n, 1); return; }
        if (!i && sq_is_drum()) { sq_step_note(c->value, sq_lane_note(sq.lane)); return; }
        if (!ev) { sq_put(c->value, "-"); return; }
        if (i == 0) sq_step_note(c->value, ev->note);
        else if (i == 1) { sq_number(c->value, ev->velocity, 1); c->bar = ev->velocity; }
        else if (i == 2) sq_put(sq_number(c->value, (long)(seq_gate_ticks(ev->gate) * 100U / seq_pattern(sq.track, sq_seq())->rate), 1), "%");
        else if (i == 3) sq_signed(c->value, seq_event_nudge(e));
        else if (i == 4) { unsigned v = ev->cond > 100 ? 100 : ev->cond; sq_put(sq_number(c->value, v, 1), "%"); c->bar = (int)(v * 127U / 100U); }
        else if (i == 5) sq_cond_name(c->value, ev->cond);
        else { *c->value = 'X'; sq_number(c->value + 1, (long)seq_event_ratchet(e), 1); }
        return;
    }
    unsigned slot = (sq.pads == PADS_STEP ? sq.step_page - 1U : sq.knob_bank) * SQ_KNOBS + i;
    const struct sq_control *m = &pr.map[sq.track][slot];
    int value = m->value;
    memcpy(c->name, m->label, SQ_LABEL); c->name[SQ_LABEL] = 0;
    if (m->cc == SQ_CC_NONE) return;
    if (sq.pads == PADS_STEP) { 
        sq_look();
        for (unsigned e = sq_page_cache.first[sq_edit_first() % 16U]; e != SEQ_NIL && !c->lock; e = seq_step_next(e))
            if (seq_event(e)->note == 128U + slot) { value = seq_event(e)->velocity; c->lock = 1; }
    }
    sq_number(c->value, value, 1); c->bar = value;
}
static void sq_draw_cells(unsigned top, unsigned height)
{
    uint16_t colour = sq_565(sq_track_rgb(sq.track));
    for (unsigned i = 0; i < 8; ++i) {
        struct sq_cell c;
        unsigned x = 1 + (i % 4U) * 60U, y = top + (i / 4U) * (height + 2U);
        sq_cell(i, &c);
        if (!sq_changed(W_CELL + i, sq_sig(sq_sig((uint32_t)c.bar + top * 512U + c.lock * 7919U + ((uint32_t)colour << 16), c.name), c.value))) continue;
        paint_fill(x, y, 58, height, BACK);
        if (!c.name[0]) continue;
        paint_fill(x, y, 58, height, C_CARD);
        text(x + 3, y + 3, c.name, 1, c.lock ? C_YELLOW : C_CAPTION, C_CARD);
        text(x + 3, y + 13, c.value, strlen(c.value) > 4 ? 1 : 2, c.lock ? C_YELLOW : C_WHITE, C_CARD);
        if (c.bar >= 0) { paint_fill(x + 3, y + height - 5, 52, 3, C_LINE); paint_fill(x + 3, y + height - 5, 52U * (unsigned)c.bar / 127U, 3, c.lock ? C_YELLOW : colour); }
    }
}
static void sq_draw_tiles(unsigned top, unsigned height)
{
    for (unsigned i = 0; i < 16; ++i) {
        struct sq_tile t;
        unsigned x = 1 + (i % 8U) * 30U, y = top + (i / 8U) * (height + 2U);
        sq_tile(i, &t);
        unsigned blink = t.state == T_QUEUED && sq_blink();
        unsigned locks = sq.pads == PADS_STEP && sq_layer() == SQ_NONE && t.state && sq_page_cache.locks[i];
        if (!sq_changed(W_TILE + i, sq_sig(t.rgb * 32U + t.state + blink * 8U + locks * 16U + top, t.label))) continue;
        paint_fill(x, y, 28, height, BACK);
        if (t.state == T_OFF) { paint_fill(x + 12, y + height / 2U - 1, 4, 2, C_LINE); continue; }
        unsigned filled = t.state == T_ON || t.state == T_CURRENT || blink;
        uint16_t fill = t.state == T_PLAYHEAD ? C_WHITE : filled ? sq_565(t.state == T_CURRENT ? t.rgb : sq_level(t.rgb, 190)) : BACK;
        paint_fill(x, y, 28, height, fill);
        if (!filled && t.state != T_PLAYHEAD) sq_box(x, y, 28, height, t.state == T_QUEUED ? sq_565(t.rgb) : C_EMPTY);
        if (t.state == T_CURRENT) { sq_box(x, y, 28, height, C_WHITE); sq_box(x + 1, y + 1, 26, height - 2, C_WHITE); }
        sq_centre(x + 2, y, 24, height, t.label, 2, filled || t.state == T_PLAYHEAD ? BACK : sq.pads == PADS_STEP && sq_layer() == SQ_NONE ? C_FAINT : C_LIGHT, fill);
        if (locks) paint_fill(x + 21, y + 3, 4, 4, C_YELLOW);
    }
}
static void sq_draw_header(void)
{
    unsigned running = (unsigned)seq_running();
    char s[20], *p;
    if (sq_changed(W_PLAY, running | (unsigned)sq.rec << 1 | (unsigned)sq.counting << 2)) {
        paint_fill(0, 0, 36, 22, C_HEADER);
        if (running || sq.counting) for (unsigned r = 0; r < 13; ++r) paint_fill(4, 4 + r, (r < 7 ? r : 12 - r) * 3 / 2 + 1, 1, sq.counting ? C_YELLOW : C_GREEN);
        else paint_fill(4, 6, 10, 10, C_LIGHT);
        if (sq.rec) { static const uint8_t w[11] = {5, 7, 9, 11, 11, 11, 11, 11, 9, 7, 5}; for (unsigned r = 0; r < 11; ++r) paint_fill(26U - w[r] / 2U, 5 + r, w[r], 1, C_RED); }
    }
    if (sq_changed(W_BPM, seqadv_clock.bpm)) { paint_fill(36, 0, 44, 22, C_HEADER); sq_number(s, (long)seqadv_clock.bpm, 1); text(38, 4, s, 2, C_WHITE, C_HEADER); }
    int queued = seq_queued(sq.track);
    unsigned song = (unsigned)seq_song_on();
    p = sq_put(s, song ? "SONG" : "S"); p = sq_number(p, song ? seq_song_position() + 1L : sq_seq() + 1L, 1);
    if (queued >= 0 && !song) { *p++ = sq_blink() ? '>' : ' '; p = sq_number(p, queued + 1, 1); }
    if (sq_changed(W_SEQ, sq_sig((uint32_t)queued + song * 64U, s))) { paint_fill(80, 0, 82, 22, C_HEADER); text(84, 4, s, 2, queued >= 0 ? C_YELLOW : song ? C_GREEN : C_CYAN, C_HEADER); }
    uint32_t ticks = seq_ticks();
    p = s;
    if (sq.counting) { *p++ = '-'; p = sq_number(p, (sq.count_ticks + SEQ_PPQN - 1) / SEQ_PPQN, 1); }
    else { p = sq_number(p, (long)(ticks / SEQ_BAR_TICKS % 999U) + 1, 1); *p++ = '.'; p = sq_number(p, (long)(ticks % SEQ_BAR_TICKS / SEQ_PPQN) + 1, 1); }
    if (sq_changed(W_POS, sq_sig(sq.shift, s))) {
        paint_fill(162, 0, 78, 22, C_HEADER);
        if (sq.shift) text(176, 4, "SHIFT", 2, C_YELLOW, C_HEADER); else text(236U - sq_width(s, 2), 4, s, 2, C_WHITE, C_HEADER);
    }
    for (unsigned i = 0; i < 8; ++i) {
        unsigned t = sq.bank * 8U + i, x = 1 + i * 30U, muted = (unsigned)seq_muted(t), pending = (unsigned)seq_mute_pending(t);
        unsigned outline = pending ? !muted ^ sq_blink() : muted, active = running && !muted && seq_track_sounding(t);
        if (!sq_changed(W_CHIP + i, t | outline << 5 | (t == sq.track) << 6 | active << 7 | (unsigned)seq_track(t)->colour << 8)) continue;
        uint16_t c = sq_565(sq_track_rgb(t)), fill = outline ? BACK : active ? c : sq_565(sq_level(sq_track_rgb(t), 100));
        sq_number(s, t + 1L, 1);
        paint_fill(x, 24, 28, 22, BACK); paint_fill(x, 24, 28, 18, fill);
        if (outline) sq_box(x, 24, 28, 18, c);
        sq_centre(x, 24, 28, 18, s, 2, outline ? C_FAINT : active ? BACK : C_WHITE, fill);
        if (t == sq.track) paint_fill(x, 43, 28, 3, C_WHITE);
    }
}
/* The overview replaces the knob cells when asked for (PARA again) or when
 * the track has no controls to show. */
static int sq_overview(void) { return sq.pads == PADS_TRACK && (sq.second || pr.template_id[sq.track] == SQ_TEMPLATE_NONE); }
static void sq_draw_overview(void)
{
    for (unsigned i = 0; i < 8; ++i) {
        unsigned t = sq.bank * 8U + i, s = seq_current(t), length = seq_pattern(t, s)->length, here = seq_running() ? seq_position(t) : 999U;
        unsigned page = here < 128U ? here / 16U : 0, y = 80 + i * 15U, muted = (unsigned)seq_muted(t);
        uint32_t rgb = sq_track_rgb(t);
        static uint32_t masks[8][4], known[8], revision;
        if (revision != seq_revision()) { revision = seq_revision(); memset(known, 0, sizeof known); }
        if (known[i] != (1U | t << 1 | s << 5)) { known[i] = 1U | t << 1 | s << 5; seq_used(t, s, -1, masks[i]); }
        const uint32_t *mask = masks[i];
        unsigned used = mask[page / 2U] >> (page % 2U * 16U) & 0xffffU, in = length - page * 16U;
        if (in > 16) in = 16;
        char name[9]; memcpy(name, seq_track(t)->name, 8); name[8] = 0;
        if (!sq_changed(W_ROW + i, sq_sig((used | here << 16) * 31U + in * 7U + muted * 3U + (t == sq.track) + rgb, name))) continue;
        paint_fill(0, y, 240, 15, BACK);
        text(1, y + 4, name, 1, t == sq.track ? C_WHITE : muted ? C_EMPTY : C_CAPTION, BACK);
        for (unsigned k = 0; k < in; ++k) {
            unsigned on = used >> k & 1U;
            uint16_t c = page * 16U + k == here ? C_WHITE : on ? sq_565(sq_level(rgb, muted ? 70 : 230)) : k / 4U % 2U ? sq_565(0x2a2d34) : sq_565(0x1d2026);
            paint_fill(52 + k * 11U + k / 4U * 3U, y + 1, 10, 12, c);
        }
    }
}
/* Title line: the track, or what the held button offers. */
static void sq_draw_title(void)
{
    static const char *const views[3][2] = {{"KNOBS", "ALL TRACKS"}, {"STEPS", "ROLL"}, {"PLAY", "16 LEVELS"}};
    unsigned layer = sq_layer(), held = 1;
    char s[24], sub[44], *p;
    uint16_t c = sq_565(sq_track_rgb(sq.track));
    const char *hint = "";
    switch (layer) {
    case B_PARA: sq_put(s, "SELECT TRACK"); hint = "KEYS 1-16: MIDI CHANNEL"; break;
    case B_SEQ: {
        unsigned first, last;
        if (seq_chained(sq.track, &first, &last)) { p = sq_put(s, "CHAIN "); p = sq_number(p, first + 1L, 1); *p++ = '-'; sq_number(p, last + 1L, 1); }
        else sq_put(s, seq_free() ? "TRACK SEQUENCE" : "SEQUENCES");
        hint = "TWO PADS: CHAIN   SHIFT: COPY"; break; }
    case B_PATCH: sq_put(s, sq_is_drum() ? "MUTE SOUNDS" : "NOT A DRUM TRACK"); break;
    case B_ARP: sq_put(s, "ARPEGGIATOR"); hint = "KEYS: PRINTED FUNCTIONS"; break;
    case B_REPEAT: if (sq.pads == PADS_TRACK) { sq_put(s, "LOOP AND FILL"); hint = "HOLD A PAD   RATE KEYS: NOTE REPEAT"; } else { sq_put(s, "NOTE REPEAT"); hint = "RATE KEYS OR K1"; } break;
    case B_SCALE: p = sq_put(s, "TRANSPOSE "); sq_signed(p, seq_transposition()); hint = "KEYS: TRANSPOSE   PADS: SCALE"; break;
    case B_CHORD: sq_put(s, "CHORD"); hint = "MEM: LAST CHORD PLAYED"; break;
    case B_FX: sq_put(s, "ERASE"); hint = "TOUCH A PAD, KEY OR KNOB"; break;
    case B_GLOBE: sq_put(s, "PROJECTS"); hint = "PAD: OPEN   SHIFT + PAD: SAVE HERE"; break;
    default: held = 0; break;
    }
    if (!held) {
        const struct seq_track *t = seq_track(sq.track);
        p = sq_number(s, sq.track + 1L, 1); *p++ = ' '; sq_put(p, t->name);
        if (sq.view == VIEW_SONG) sq_put(s, "SONG");
        else if (sq.view == VIEW_MENU) sq_put(s, "MENU");
        p = sq_put(sub, sq.view == VIEW_MAIN ? views[sq.pads][sq.second | (unsigned)sq_overview()] : sq.view == VIEW_MENU ? "K1 CHOOSE  K2 CHANGE" : seq_free() ? "TAP PADS: ADD SCENE  SHIFT: STORE IT" : "TAP PADS TO ADD SEQUENCES");
        if (sq.view == VIEW_MAIN) {
            if (sq.pads == PADS_STEP) {
                p = sq_put(p, sq.second ? "  PAGE " : " PAGE "); p = sq_number(p, sq.page + 1L, 1); p = sq_put(p, "/"); p = sq_number(p, (seq_pattern(sq.track, sq_seq())->length + 15L) / 16L, 1);
                p = sq_put(p, "  STEP "); p = sq_number(p, sq_edit_first() + 1L, 1);
                if (sq.step_page) { p = sq_put(p, "  BANK "); sq_number(p, sq.step_page, 1); }
            } else {
                if (!sq_overview()) p = sq_put(p, "  "), p = sq_put(p, sq_templates[pr.template_id[sq.track]].bank[sq.knob_bank]);
                p = sq_put(p, "  CH "); p = sq_number(p, t->channel + 1L, 1);
                if (sq.octave) { p = sq_put(p, "  OCT "); sq_signed(p, sq.octave); }
            }
        }
        hint = sub;
    }
    if (sq_changed(W_TITLE, sq_sig(sq.track | held << 8 | (uint32_t)c << 12, s))) {
        paint_fill(0, 48, 240, 18, BACK);
        paint_fill(0, 48, 4, 16, held ? C_YELLOW : c);
        text(8, 49, s, 2, held ? C_YELLOW : C_WHITE, BACK);
    }
    if (sq_changed(W_SUB, sq_sig(0, hint))) { paint_fill(0, 66, 240, 11, BACK); text(8, 67, hint, 1, C_CAPTION, BACK); }
}
/* The whole sequence as a strip: 128 steps, page frame, playhead. */
static void sq_draw_strip(unsigned y)
{
    unsigned s = sq_seq(), length = seq_pattern(sq.track, s)->length, here = seq_running() ? seq_position(sq.track) : 999U;
    sq_look();
    const uint32_t *mask = sq_page_cache.used;
    uint16_t c = sq_565(sq_track_rgb(sq.track));
    for (unsigned p = 0; p < 8; ++p) {
        unsigned used = mask[p / 2U] >> (p % 2U * 16U) & 0xffffU, x = 1 + p * 30U, mark = here / 16U == p ? here % 16U : 31U;
        unsigned in = length > p * 16U ? length - p * 16U : 0;
        if (in > 16) in = 16;
        if (!sq_changed(W_STRIP + p, (used | mark << 16 | in << 21 | (uint32_t)(p == sq.page) << 26) + y + c * 131U)) continue;
        paint_fill(x, y, 30, 14, BACK);
        if (!in) continue;
        sq_box(x, y, 28, 14, p == sq.page ? C_WHITE : C_LINE);
        for (unsigned i = 0; i < in; ++i) {
            unsigned px = x + 2 + i * 3U / 2U;
            if (i == mark) paint_fill(px, y + 1, 1, 12, C_WHITE);
            else if (used & (1U << i)) paint_fill(px, y + 3, 1, 8, c); else paint_fill(px, y + 9, 1, 2, C_EMPTY);
        }
    }
}
/* Second STEP view. Drum: 16 sounds x 16 steps. Melodic: piano roll, 16
 * pitches around what the page holds. Each row is one widget. */
static void sq_draw_roll(void)
{
    unsigned tr = sq.track, s = sq_seq(), drum = (unsigned)sq_is_drum(), length = seq_pattern(tr, s)->length, rate = seq_pattern(tr, s)->rate;
    unsigned first = sq.page * 16U, here = seq_running() ? seq_position(tr) : 999U, low = 127, high = 0;
    static uint8_t cell[16][16];            /* 0 empty, else velocity; 255 = held on */
    static uint8_t bottom[SEQ_TRACKS];
    if (!paint_rendering) {                 /* pass 1 collects, pass 2 draws the same picture */
        memset(cell, 0, sizeof cell); sq_look();
        for (unsigned step = 0; step < 16; ++step)
            for (unsigned e = sq_page_cache.first[step]; e != SEQ_NIL; e = seq_step_next(e)) {
                unsigned n = seq_event(e)->note;
                if (n < 128) { if (n < low) low = n; if (n > high) high = n; }
            }
        if (drum) bottom[tr] = seq_track(tr)->pad_base;
        else {
            if (low > high) low = high = sq.last[0];
            if (!bottom[tr]) bottom[tr] = (uint8_t)sq_clamp((int)(low + high) / 2 - 7, 1, 112);
            if (high > bottom[tr] + 15U) bottom[tr] = (uint8_t)(high - 15U);
            if (low < bottom[tr]) bottom[tr] = (uint8_t)(low ? low : 1U);
        }
        for (unsigned step = 0; step < 16; ++step)
            for (unsigned e = sq_page_cache.first[step]; e != SEQ_NIL; e = seq_step_next(e)) {
                const struct seq_event *ev = seq_event(e);
                if (ev->note >= 128 || ev->note < bottom[tr] || ev->note > bottom[tr] + 15U) continue;
                unsigned row = ev->note - bottom[tr], span = drum ? 1U : (seq_gate_ticks(ev->gate) + rate - 1U) / rate;
                cell[row][step] = ev->velocity;
                for (unsigned k = 1; k < span && step + k < 16; ++k) if (!cell[row][step + k]) cell[row][step + k] = 255;
            }
    }
    uint32_t rgb = sq_track_rgb(tr);
    for (unsigned row = 0; row < 16; ++row) {
        unsigned y = 80 + (15U - row) * 9U, note = bottom[tr] + row, black = !drum && (0x54aU >> (note % 12U) & 1U), selected = drum && row == sq.lane;
        if (!sq_changed(W_ROW + row, signature(note | black << 8 | selected << 9 | length << 10 | (here - first < 16U ? here - first + 1U : 0U) << 18 | (uint32_t)sq.page << 24 | (unsigned)seq_lane_muted(tr, row) << 28, cell[row], 16) + rgb)) continue;
        paint_fill(0, y, 240, 9, BACK);
        char name[8]; sq_step_note(name, note);
        if (drum || note % 12U == 0 || cell[row][0]) text(1, y + 1, name, 1, selected ? C_WHITE : drum && seq_lane_muted(tr, row) ? C_EMPTY : C_CAPTION, BACK);
        for (unsigned i = 0; i < 16; ++i) {
            unsigned x = 28 + i * 13U + i / 4U;
            if (first + i >= length) continue;
            uint16_t c = sq_565(first + i == here ? 0x70747cU : black ? 0x16181cU : i / 4U % 2U ? 0x2a2d34U : 0x22252bU);
            if (cell[row][i] == 255) { paint_fill(x - 1, y + 1, 13, 7, sq_565(sq_level(rgb, 110))); continue; }
            if (cell[row][i]) c = first + i == here ? C_WHITE : sq_565(sq_level(rgb, 110U + cell[row][i]));
            paint_fill(x, y + 1, 12, 7, c);
        }
    }
}
static const char *const sq_vel_names[VEL_CURVES] = {"SOFT", "LINEAR", "HARD", "FIXED"};
static void sq_menu_text(unsigned item, char *name, char *v)
{
    static const char *const names[M_COUNT + 1] = {"TRACKS", "SEQ CHANGE", "MUTES", "COUNT IN", "CLICK", "KEY TOUCH", "KEY FIXED", "PAD TOUCH", "PAD FIXED",
        "PAD SENSE", "PRESSURE", "KEY LOCK", "FADERS", "TRANSPOSE", "TRACK PADS", "CLOCK IN", "CLOCK DIN", "CLOCK USB", "CLOCK BLE",
        "DEVICE", "TYPE", "OUTPUT", "FOLLOW TRN", "PAD 1 NOTE", "COLOUR", "EDIT SONG"};
    static const char *const change[] = {"NOW", "NEXT BAR", "AT END"}, *const mute[] = {"NOW", "NEXT STEP", "NEXT BEAT", "NEXT BAR"};
    static const char *const ports[8] = {"OFF", "DIN", "USB", "DIN+USB", "BLE", "DIN+BLE", "USB+BLE", "ALL"};
    static const char *const devices[SQ_TEMPLATES] = {"GENERIC", "S-1", "P-6 GRAN", "NOTES"};
    const struct seq_track *t = seq_track(sq.track);
    sq_put(name, names[item]); *v = 0;
    switch (item) {
    case M_SYSTEM: sq_put(v, seq_free() ? "FREE" : "LINKED"); break;
    case M_CHANGE: sq_put(v, change[seq_change()]); break;
    case M_MUTE: sq_put(v, mute[seq_mute_quantise()]); break;
    case M_COUNT_IN: if (pr.count_in) sq_put(sq_number(v, pr.count_in, 1), pr.count_in > 1 ? " BARS" : " BAR"); else sq_put(v, "OFF"); break;
    case M_CLICK: case M_KEY_LOCK: { unsigned n = item == M_CLICK ? pr.click : pr.key_lock; if (n) sq_number(sq_put(v, "TRACK "), n, 1); else sq_put(v, "OFF"); break; }
    case M_KEY_VEL: sq_put(v, sq_vel_names[pr.key_curve]); break;
    case M_PAD_VEL: sq_put(v, sq_vel_names[pr.pad_curve]); break;
    case M_KEY_FIX: sq_number(v, pr.key_fixed, 1); break;
    case M_PAD_FIX: sq_number(v, pr.pad_fixed, 1); break;
    case M_PAD_SENSE: sq_number(v, pr.pad_sense, 1); break;
    case M_PRESSURE: sq_put(v, pr.pressure ? "SEND" : "OFF"); break;
    case M_FADERS: sq_put(v, pr.fader_jump ? "JUMP" : "PICK UP"); break;
    case M_TRANSPOSE: sq_put(v, pr.transpose_latch ? "STAYS" : "WHILE HELD"); break;
    case M_LAYOUT: sq_put(v, pr.pad_layout ? "16 SELECT" : "8 + 8 MUTE"); break;
    case M_CLOCK_IN: sq_put(v, pr.clock_in == 1 ? "USB" : pr.clock_in ? "BLUETOOTH" : "INTERNAL"); break;
    case M_CLOCK_DIN: case M_CLOCK_USB: case M_CLOCK_BLE: sq_put(v, seq_clock_ports() >> (item - M_CLOCK_DIN) & 1U ? "ON" : "OFF"); break;
    case M_INSTRUMENT: sq_put(v, devices[pr.template_id[sq.track]]); break;
    case M_TYPE: sq_put(v, t->flags & SEQ_FLAG_DRUM ? "DRUM" : "MELODIC"); break;
    case M_PORTS: sq_put(v, ports[t->ports & 7U]); break;
    case M_FOLLOW: sq_put(v, t->flags & SEQ_FLAG_NO_TRANSPOSE ? "NO" : "YES"); break;
    case M_PAD_BASE: sq_number(v, t->pad_base, 1); break;
    case M_COLOUR: sq_number(v, t->colour + 1L, 1); break;
    default: sq_put(v, "K2"); break;
    }
}
static void sq_draw_lines(void)             /* menu and song: 8 large rows */
{
    unsigned menu = sq.view == VIEW_MENU, at = menu ? sq.menu : sq.song, n = menu ? M_COUNT + 1U : seq_song_length();
    unsigned top = at < 4 || n <= 8 ? 0 : at + 4 > n ? n - 8U : at - 4U;
    for (unsigned i = 0; i < 8; ++i) {
        unsigned item = top + i, selected = item == at && item < n;
        char name[20] = "", v[20] = "", *p;
        if (item < n) {
            if (menu) sq_menu_text(item, name, v);
            else {
                p = sq_number(name, item + 1L, 2); p = sq_put(p, seq_song_on() && seq_song_position() == item ? seq_free() ? "> SCENE " : "> SEQ " : seq_free() ? "  SCENE " : "  SEQ "); sq_number(p, seq_song_entry(item)->scene + 1L, 1);
                *v = 'X'; sq_number(v + 1, seq_song_entry(item)->repeats, 1);
            }
        } else if (!menu && !n && i == 1) sq_put(name, "TAP A PAD");
        unsigned y = 80 + i * 17U, track = menu && item >= M_INSTRUMENT && item < M_COUNT;
        if (!sq_changed(W_LINE + i, sq_sig(sq_sig(selected | sq.view << 1 | track << 4, name), v))) continue;
        uint16_t back = selected ? C_SELECT : BACK;
        paint_fill(0, y, 240, 17, back);
        text(2, y + 2, name, 2, track ? C_CYAN : C_LIGHT, back);
        unsigned w = sq_width(v, 2), wide = w > 112U;
        text(238U - (wide ? w / 2U : w), y + (wide ? 5 : 2), v, wide ? 1 : 2, C_WHITE, back);
    }
    char s[44];
    if (menu) { char *p = sq_put(s, "BLUE: TRACK "); sq_number(p, sq.track + 1L, 1); }
    else { char *p = sq_put(s, "K3 X  K4< DEL  K5 LOOP "); p = sq_put(p, seq_song_looped() ? "ON" : "OFF"); p = sq_put(p, "  K6 SONG "); sq_put(p, seq_song_on() ? "ON" : "OFF"); }
    if (sq_changed(W_HINT, sq_sig(sq.view, s))) { paint_fill(0, 218, 240, 22, BACK); text(2, 224, s, 1, C_CAPTION, BACK); }
}
static void sq_draw_faders(void)
{
    for (unsigned i = 0; i < SQ_FADERS; ++i) {
        const struct sq_control *m = &pr.map[sq.track][SQ_SLOT_FADER + i];
        unsigned x = 1 + i * 60U, live = pr.fader_jump || (sq.fader_live >> i & 1U);
        char label[SQ_LABEL + 1]; memcpy(label, m->label, SQ_LABEL); label[SQ_LABEL] = 0;
        uint16_t c = sq_565(sq_track_rgb(sq.track));
        if (!sq_changed(W_FADER + i, sq_sig(m->value | live << 8 | (unsigned)sq.fader_at[i] << 9 | (uint32_t)c << 16, label))) continue;
        paint_fill(x, 176, 58, 22, BACK);
        text(x + 3, 177, label, 1, C_CAPTION, BACK);
        paint_fill(x + 3, 188, 52, 6, C_LINE);
        if (m->cc == SQ_CC_NONE) continue;
        paint_fill(x + 3, 188, 52U * m->value / 127U, 6, c);
        if (!live) paint_fill(x + 3 + 50U * sq.fader_at[i] / 127U, 186, 2, 10, C_WHITE);     /* where the fader stands */
    }
}
/* Bottom card: the control just touched, else the state that is easy to forget. */
static void sq_draw_card(void)
{
    char s[128] = "", *p = s;                /* all of it together: 115 characters */
    if (!sq.toast_until) {
        if (sq.store_full) p = sq_put(p, "NOT STORED: DELETE A PROJECT  ");
        if (sq.saving) p = sq_put(p, "SAVING  "); else if (sq.want_slot != SQ_NONE) p = sq_put(p, "SAVE AFTER STOP  ");
        if (sq.follow == 1) p = sq_put(p, "WAITING FOR CLOCK  ");
        if (seq_transposition()) { p = sq_put(p, "TRN "); p = sq_signed(p, seq_transposition()); p = sq_put(p, "  "); }
        if (sq.arp_on) { p = sq_put(p, "ARP "); p = sq_put(p, play_arp_name(pr.arp_mode)); p = sq_put(p, "  "); }
        if (sq.repeat_on) { p = sq_put(p, "RPT "); p = sq_rate_name(p, pr.repeat_rate); p = sq_put(p, "  "); }
        if (sq.scale_on) { p = sq_put(p, "SCL "); p = sq_put(p, play_scale_name(pr.scale)); p = sq_put(p, "  "); }
        if (sq.chord_on) { p = sq_put(p, "CHD "); p = sq_put(p, play_chord_name(pr.chord)); }
        s[38] = 0;
    }
    if (!sq_changed(W_TOAST, sq.toast_until ? sq_sig(sq_sig((uint32_t)sq.toast_bar + 1U, sq.toast_name), sq.toast_value) : sq_sig(77, s))) return;
    if (!sq.toast_until) { paint_fill(0, 228, 240, 12, BACK); text(4, 230, s, 1, C_YELLOW, BACK); return; }
    paint_fill(0, 202, 240, 38, C_CARD);
    text(6, 206, sq.toast_name, strlen(sq.toast_name) > 9 ? 1 : 2, C_CAPTION, C_CARD);
    unsigned scale = strlen(sq.toast_value) > 6 ? 2 : 3;
    text(236U - sq_width(sq.toast_value, scale), scale == 3 ? 206 : 210, sq.toast_value, scale, C_WHITE, C_CARD);
    if (sq.toast_bar >= 0) { paint_fill(6, 231, 228, 5, C_LINE); paint_fill(6, 231, 228U * (unsigned)sq.toast_bar / 127U, 5, sq_565(sq_track_rgb(sq.track))); }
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
        if (!sq_changed(W_LINE + line, sq_sig(0, lines[line]))) continue;
        unsigned y = 4 + line * 20U;
        uint16_t c = line == 0 ? C_CYAN : line == (sq.diag_page ? 1U : 10U) ? C_FAINT : C_LIGHT;
        paint_fill(0, y, 240, 14, BACK);
        text(0, y, lines[line], 2, c, BACK);
    }
}
/* The whole frame, in both passes of the band renderer (screen.c). */
static void sq_draw(void)
{
    static unsigned layout;
    if (!paint_rendering) {                 /* decided once per frame */
        unsigned layer = sq_layer(), globals = sq.shift && fm1_millis() - sq.shift_since >= SQ_TAP_MS;
        layout = sq.view == VIEW_DIAG ? 1U : layer != SQ_NONE && (layer != B_REPEAT || sq.pads == PADS_TRACK) ? 2U : globals ? 3U : sq.view != VIEW_MAIN ? 3U + sq.view :
                 sq.pads == PADS_STEP ? sq.second ? 6U : 7U : sq.pads == PADS_PLAY ? 8U : sq_overview() ? 10U : 9U;
    }
    if (sq_changed(W_BACK, layout)) paint_fill(0, 0, FM1_SCREEN_WIDTH, FM1_SCREEN_HEIGHT, BACK);
    if (layout == 1) { sq_draw_diag_screen(); return; }
    if (sq_changed(W_UNDER, sq.toast_until != 0)) paint_fill(0, 200, 240, 40, BACK);     /* the card came or went */
    sq_draw_header(); sq_draw_title();
    switch (layout) {
    case 2: sq_draw_tiles(80, 30); sq_draw_cells(146, 37); break;
    case 3: sq_draw_cells(84, 40); break;
    case 4: case 5: sq_draw_lines(); if (!sq.toast_until) return; break;
    case 6: sq_draw_roll(); break;
    case 7: sq_draw_tiles(79, 24); sq_draw_strip(132); sq_draw_cells(149, 36); break;
    case 8: sq_draw_tiles(79, 30); if (pr.template_id[sq.track] == SQ_TEMPLATE_NONE) sq_draw_strip(150); else sq_draw_cells(145, 36); break;
    case 10: sq_draw_overview(); break;
    default: sq_draw_cells(80, 44); sq_draw_faders(); break;
    }
    if (layout != 2 || sq.toast_until) sq_draw_card();
}

/* Called from groove_screen_control after the panel has been read. */
static void sq_frame(void)
{
    uint32_t now = fm1_millis();
    if (sq.toast_until && (int32_t)(now - sq.toast_until) >= 0) sq.toast_until = 0;
    if (now - sq.window_start >= 1000U) {
        sq.window_start = now;
        if (sq.late_count) {
            sq.shown_late_min = sq.late_min / 24U; sq.shown_late_max = sq.late_max / 24U;
            sq.shown_late_avg = sq.late_sum / sq.late_count / 24U;
            sq.late_min = ~0U; sq.late_max = sq.late_sum = sq.late_count = 0;
        }
    }
    if (sq.repeat_key != SQ_NONE) {         /* TEMPO+/- held with SHIFT: repeat */
        if (!sq.shift) sq.repeat_key = SQ_NONE;
        else if ((int32_t)(now - sq.repeat_at) >= 0) {
            sq_tempo((int)seqadv_clock.bpm + (sq.repeat_key == KEY_TEMPO_UP ? 1 : -1));
            sq_toast_number("TEMPO", (int)seqadv_clock.bpm, -1);
            sq.repeat_at = now + 60U;
        }
    }
    if (sq.counting) sq_toast_number("COUNT IN", (int)(sq.count_ticks + SEQ_PPQN - 1) / SEQ_PPQN, -1);
    sq_view_clamp();
    sq_clock_follow();
    sq_save_poll(now);
    sq_leds();
    sq_draw();                              /* pass 1: mark what changed */
    sq_service();
    (void)paint_flush(sq_draw, 2);          /* pass 2: one band per free LCD DMA */
}
