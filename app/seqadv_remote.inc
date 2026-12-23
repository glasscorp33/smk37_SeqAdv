/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SeqAdv editor protocol v1, device side. docs/seqadv/M3-editor-protocol.md.
 * The browser page is web/editor/index.html.
 *
 * Included at the end of screen.c, after seqadv_ui.inc and seqadv_screens.inc.
 * app/transfer.c hands over the F0 7D 'S' 'Q' frames (seqadv_remote_receive,
 * which only copies) and calls seqadv_remote_poll on every control pass.
 *
 * One frame at a time: decode, apply at most RM_PASS_EVENTS events or one
 * frame's bytes, reply. MIDI that is due goes out before and between the work.
 * Flash is only written through the normal save (the current work, before a
 * project is replaced) and only while stopped.
 *
 * While a project is read or written, and while a pattern is written, saving
 * is held back (sq.store_ok = 0): a save would restart the engine's stream in
 * the middle of a transfer, or store a half-written project. */

enum { RM_FRAME_MAX = 600, RM_DATA_MAX = 512, RM_REPLY_DATA = 96, RM_REPLY_MAX = 128,
       RM_CHUNK = RM_REPLY_DATA - 5, RM_PASS_EVENTS = 64, RM_IDLE_MS = 3000, RM_REPEAT_MS = 8000 };
enum { RM_HELLO = 1, RM_READ = 2, RM_WRITE = 3 };
enum { RM_INSTRUMENT = 1, RM_PATTERN = 2, RM_PROJECT = 3 };
enum { RM_OK, RM_INVALID, RM_BUSY, RM_NO_ROOM, RM_SEQUENCE };
enum { RM_NOTHING, RM_PENDING = 255 };      /* also: "no status yet, come again" */
enum { RM_PATTERN_HEAD = 4, RM_EVENT = 7, RM_PATTERN_EVENTS = SEQ_STEPS * (SEQ_STEP_NOTES + SEQ_STEP_LOCKS),
       RM_INSTRUMENT_HEAD = SEQ_NAME + 1 + 6, RM_CONTROL = SQ_LABEL + 2,
       RM_INSTRUMENT_BYTES = RM_INSTRUMENT_HEAD + SQ_CONTROLS * RM_CONTROL,
       RM_STREAM_MIN = 16 + SEQ_TRACKS + SEQ_TRACKS * (8 + SEQ_NAME) + SEQ_SCENES * SEQ_TRACKS,
       RM_STREAM_MAX = RM_STREAM_MIN + 2 * SEQ_SONG + 6 * SEQ_SEQUENCES * SEQ_TRACKS + 6 * SEQ_EVENTS };

static struct {
    /* the frame being handled; its data is unpacked in place */
    uint8_t rx[RM_FRAME_MAX];
    volatile uint16_t rx_length;
    uint8_t rx_port, decoded, cmd, token, work;
    uint16_t data_length, at;               /* at: how far a WRITE's bytes are used up */
    uint32_t hash;
    /* the last reply, kept so that a repeated request is answered again, not applied twice */
    uint8_t reply[RM_REPLY_MAX];
    uint8_t reply_length, reply_port, reply_pending;
    uint32_t reply_at, done_hash, done_at;
    /* the transfer in progress */
    uint8_t kind /* RM_READ, RM_WRITE or 0 */, object, a, b, held, held_store, backup;
    uint32_t total, next, touched, revision, check;
    /* pattern: event cursor (read), events so far (write) */
    uint16_t id, index, count, old_count;
    uint8_t length, rate, fill, last_step, last_note_step, started;
    uint8_t carry[RM_EVENT];
    uint8_t stage[RM_INSTRUMENT_BYTES];     /* one instrument */
} rm;
_Static_assert(sizeof rm < 3072, "editor protocol RAM");

/* fm1_app_sysex context: copy only. */
void seqadv_remote_receive(const uint8_t *m, size_t n, unsigned port)
{
    if (!m || n < 9 || n > RM_FRAME_MAX || rm.rx_length) return;
    memcpy(rm.rx, m, n);
    rm.rx_port = (uint8_t)port; rm.decoded = 0;
    rm.rx_length = (uint16_t)n;
    fm1_control_request();
}

static uint32_t rm_u32(const uint8_t *p)
{ return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void rm_put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void rm_put32(uint8_t *p, uint32_t v) { rm_put16(p, v); rm_put16(p + 2, v >> 16); }

/* ---- Holding back saves ---- */
static void rm_hold(void)
{
    if (rm.held) return;
    rm.held = 1; rm.held_store = sq.store_ok; sq.store_ok = 0; sq.store_held = 1;
}
static void rm_release(void)
{
    if (!rm.held) return;
    rm.held = 0; sq.store_ok = rm.held_store; sq.store_held = 0;
    sq.dirty_since = fm1_millis();
}

/* The shown pattern may have become shorter. */
static void rm_fix_view(void)
{
    unsigned length = seq_pattern(sq.track, sq_seq())->length;
    if (sq.page * 16U >= length || sq.step >= length) { sq.page = 0; sq.step = 0; }
    sq.pads_down = 0;
}

/* ---- Ending a transfer ---- */
/* The half-written pattern goes back to what it was. */
static void rm_pattern_restore(void)
{
    const struct seq_pattern *p = seq_pattern(rm.a, rm.b);
    /* Only when it is still ours: if it was undone or edited on the panel
     * meanwhile, a second undo would bring the half-written one back. */
    if (p->count == rm.index && p->length == rm.length && p->rate == rm.rate) {
        if (seq_can_undo() && seq_undo_events() == rm.old_count + 1U) (void)seq_undo();     /* one more for the pattern itself */
        seq_undo_forget();
    }
    rm_fix_view();
}
/* The work saved before a project write comes back. */
static void rm_project_restore(void)
{
    rm_release();
    int r = sq_load(SQ_WORK_SLOT);
    sq_toast("EDITOR", r ? "LOAD FAILED" : "KEPT OLD", -1);
}
static void rm_end(void) { rm.kind = 0; rm.started = 0; rm_release(); }
static void rm_abort(void)
{
    if (rm.kind == RM_WRITE && rm.started) {
        rm.started = 0;
        if (rm.object == RM_PATTERN) rm_pattern_restore();
        else if (rm.object == RM_PROJECT) rm_project_restore();
    }
    rm.backup = 0;
    rm.done_hash = 0;
    rm_end();
}

/* The player touched the panel while a pattern is arriving: the player wins.
 * The old pattern comes back first, so the edit and its undo stand on it; the
 * page gets a sequence error for the rest and says so. */
static void sq_editor_yield(void)
{
    if (rm.kind != RM_WRITE || rm.object != RM_PATTERN || !rm.started) return;
    rm_abort();
    rm.work = 0; rm.at = 0;
}

/* ---- Instrument ---- */
static void rm_instrument_read(unsigned t)
{
    const struct seq_track *k = seq_track(t);
    uint8_t *p = rm.stage;
    memset(p, 0, sizeof rm.stage);
    for (unsigned i = 0; i < SEQ_NAME && k->name[i]; ++i) p[i] = (uint8_t)k->name[i];
    p += SEQ_NAME + 1;
    *p++ = k->channel; *p++ = k->ports; *p++ = k->flags; *p++ = k->colour; *p++ = k->pad_base; *p++ = pr.template_id[t];
    for (unsigned c = 0; c < SQ_CONTROLS; ++c, p += RM_CONTROL) {
        memcpy(p, pr.map[t][c].label, SQ_LABEL);
        p[SQ_LABEL] = pr.map[t][c].cc; p[SQ_LABEL + 1] = pr.map[t][c].value;
    }
}
/* Printable ASCII, then only zeros. */
static int rm_text_ok(const uint8_t *s, unsigned n)
{
    unsigned ended = 0;
    for (unsigned i = 0; i < n; ++i) {
        if (!s[i]) ended = 1;
        else if (ended || s[i] < ' ' || s[i] > '~') return 0;
    }
    return 1;
}
static unsigned rm_instrument_apply(unsigned t)
{
    const uint8_t *p = rm.stage, *f = p + SEQ_NAME + 1;
    if (!rm_text_ok(p, SEQ_NAME) || p[SEQ_NAME] || f[0] > 15 || f[1] > SEQ_PORTS_ALL || f[2] > 7 ||
        f[3] > 15 || f[4] > 127 || f[5] >= SQ_TEMPLATES) return RM_INVALID;
    const uint8_t *c = p + RM_INSTRUMENT_HEAD;
    for (unsigned i = 0; i < SQ_CONTROLS; ++i, c += RM_CONTROL)
        if (!rm_text_ok(c, SQ_LABEL) || (c[SQ_LABEL] > 127 && c[SQ_LABEL] != SQ_CC_NONE) || c[SQ_LABEL + 1] > 127)
            return RM_INVALID;
    const struct seq_track *k = seq_track(t);
    int drum = (f[2] & SEQ_FLAG_DRUM) != 0;
    /* Held notes must end where they started. */
    if (k->channel != f[0] || k->ports != f[1] || drum != ((k->flags & SEQ_FLAG_DRUM) != 0)) sq_all_off();
    char name[SEQ_NAME + 1];
    memcpy(name, p, SEQ_NAME + 1);
    seq_set_name(t, name);
    seq_set_channel(t, f[0]);
    seq_set_ports(t, f[1]);
    seq_set_drum(t, drum);                  /* the muted bit is live state: left alone */
    seq_set_transposed(t, !(f[2] & SEQ_FLAG_NO_TRANSPOSE));
    seq_set_colour(t, f[3]);
    seq_set_pad_base(t, f[4]);
    pr.template_id[t] = f[5];
    c = p + RM_INSTRUMENT_HEAD;
    for (unsigned i = 0; i < SQ_CONTROLS; ++i, c += RM_CONTROL) {
        memcpy(pr.map[t][i].label, c, SQ_LABEL);
        pr.map[t][i].cc = c[SQ_LABEL]; pr.map[t][i].value = c[SQ_LABEL + 1];
    }
    sq_apply();
    if (sq.track == t) { sq.fader_live = 0; sq.lane = 0; }
    sq_toast("EDITOR", "INSTRUMENT", -1);
    return RM_OK;
}

/* ---- Pattern ---- */
static uint8_t rm_pattern_byte(uint32_t at)
{
    const struct seq_pattern *p = seq_pattern(rm.a, rm.b);
    if (at < RM_PATTERN_HEAD) {
        uint8_t head[RM_PATTERN_HEAD] = {p->length, p->rate, (uint8_t)p->count, (uint8_t)(p->count >> 8)};
        return head[at];
    }
    unsigned k = (unsigned)(at - RM_PATTERN_HEAD) / RM_EVENT, field = (unsigned)(at - RM_PATTERN_HEAD) % RM_EVENT;
    while (rm.index < k && rm.id != SEQ_NIL) { rm.id = seq_event(rm.id)->next; ++rm.index; }
    const struct seq_event *e = seq_event(rm.id);
    if (!e) return 0;
    switch (field) {
    case 0: return e->step & 127U;
    case 1: return e->note;
    case 2: return e->velocity;
    case 3: return e->gate;
    case 4: return e->timing;
    case 5: return e->cond;
    default: return 0;
    }
}
static int rm_rate_ok(unsigned rate)
{
    unsigned i = 0;
    while (i < 8 && sq_rates[i] != rate) ++i;
    return i < 8;
}
/* rm.carry holds one event. Events come sorted by step, a step's locks first. */
static unsigned rm_pattern_event(void)
{
    const uint8_t *e = rm.carry;
    unsigned t = rm.a, s = rm.b, step = e[0], note = e[1];
    if (step > 127 || note >= 128 + SEQ_SLOTS || e[6]) return RM_INVALID;
    if (rm.index && step < rm.last_step) return RM_INVALID;
    if (note < 128) {
        if (!e[2] || e[2] > 127 || (e[4] & 63) < 8 || (e[4] & 63) > 55 || e[5] > SEQ_COND_LAST) return RM_INVALID;
        if (seq_find(t, s, step, note) != SEQ_NIL) return RM_INVALID;
        unsigned id = seq_note_add(t, s, step, note, e[2], seq_gate_ticks(e[3]));
        if (id == SEQ_NIL) return seq_free_events() ? RM_INVALID : RM_NO_ROOM;     /* 17th note of a step */
        seq_note_change(t, s, id, -1000, -1000, (int)(e[4] & 63U) - 32, (int)(e[4] >> 6) + 1, e[5]);
        rm.last_note_step = (uint8_t)step;
    } else {
        unsigned locks = 0, slot = note - 128U, revert = e[5];
        if (e[2] > 127 || e[3] || e[4] > 95 || revert > 1 || rm.last_note_step == step) return RM_INVALID;
        for (unsigned id = seq_step_first(t, s, step); id != SEQ_NIL; id = seq_step_next(id), ++locks) {
            const struct seq_event *other = seq_event(id);
            /* Once per (slot, offset), and a REVERT lock comes first of its slot. */
            if (other->note == note && (revert || other->timing == e[4])) return RM_INVALID;
        }
        if (locks >= SEQ_STEP_LOCKS) return RM_INVALID;
        if (seq_lock_set(t, s, step, slot, e[2], e[4], (int)revert) == SEQ_NIL) return RM_NO_ROOM;
    }
    rm.last_step = (uint8_t)step;
    ++rm.index;
    return RM_OK;
}
/* Returns RM_PENDING while bytes of this frame are left for the next pass. */
static unsigned rm_pattern_write(const uint8_t *data, unsigned bytes)
{
    unsigned events = 0, status = RM_OK;
    /* A lock may sit beyond the rate's ticks (the rate was changed later):
     * add at 96 ticks, set the real rate before any tick can run. */
    (void)seq_set_rate(rm.a, rm.b, 96);
    while (rm.at < bytes) {
        rm.carry[rm.fill++] = data[rm.at++];
        if (rm.fill < RM_EVENT) continue;
        rm.fill = 0;
        status = rm_pattern_event();
        if (status) break;
        if (!(++events & 1U)) {
            (void)seq_set_rate(rm.a, rm.b, rm.rate);
            sq_service();
            (void)seq_set_rate(rm.a, rm.b, 96);
        }
        if (events >= RM_PASS_EVENTS && rm.at < bytes) { status = RM_PENDING; break; }
    }
    (void)seq_set_rate(rm.a, rm.b, rm.rate);
    return status;
}
/* First frame of a pattern write: check the header, make the undo copy, empty it. */
static unsigned rm_pattern_begin(const uint8_t *data, unsigned bytes)
{
    if (bytes < RM_PATTERN_HEAD) return RM_INVALID;
    unsigned length = data[0], rate = data[1], count = data[2] | data[3] << 8;
    if (!length || length > SEQ_STEPS || !rm_rate_ok(rate) || count > RM_PATTERN_EVENTS || count > SEQ_EVENTS ||
        rm.total != RM_PATTERN_HEAD + (uint32_t)count * RM_EVENT) return RM_INVALID;
    if (sq.rec && sq_playing()) return RM_BUSY;     /* the take owns the undo store */
    rm.old_count = seq_pattern(rm.a, rm.b)->count;
    /* Room for the new content and for the old one as undo copy. */
    if (seq_free_events() + seq_undo_events() < (count > rm.old_count ? count : rm.old_count) + 1U) return RM_NO_ROOM;
    seq_undo_begin(); seq_undo_shape(rm.a, rm.b);
    seq_pattern_clear(rm.a, rm.b);
    seq_set_length(rm.a, rm.b, length);
    (void)seq_set_rate(rm.a, rm.b, rate);
    rm.length = (uint8_t)length; rm.rate = (uint8_t)rate; rm.count = (uint16_t)count;
    rm.index = 0; rm.fill = 0; rm.last_step = 0; rm.last_note_step = 255;
    rm.started = 1;
    rm_hold();
    rm.at = RM_PATTERN_HEAD;
    return RM_OK;
}

/* ---- Project ---- */
/* Before anything is replaced: the current work goes to the work slot.
 * sq_save_poll runs the slices. RM_PENDING until it is there. */
static unsigned rm_backup(void)
{
    if (sq_playing() || sq.follow) return RM_BUSY;
    if (sq.saving || sq.want_slot != SQ_NONE) return seqadv_clock.running ? RM_BUSY : RM_PENDING;
    if (rm.backup) {
        rm.backup = 0;
        return sq.work_revision == seq_revision() && sq.work_check == sq_project_check() ? RM_OK : RM_BUSY;
    }
    if (!sq.store_ok) return RM_NO_ROOM;        /* nothing to come back to */
    sq_all_off(); seqadv_clock.running = 0;
    sq.run_check = sq_project_check(); sq.run_revision = seq_revision();
    sq_stream_at = 0; seq_save_begin();
    struct store_stream stream = {(uint32_t)sizeof pr + seq_save_size(), sq_stream_read};
    if (store_save_begin(SQ_WORK_SLOT, "PROJECT WORK", &stream)) return RM_NO_ROOM;
    sq.saving = 1; sq.save_slot = SQ_WORK_SLOT; rm.backup = 1;
    return RM_PENDING;
}
static unsigned rm_project_write(const uint8_t *data, unsigned bytes)
{
    /* The loader must be the only one who changes the engine. */
    if (sq_playing()) return RM_BUSY;
    if (seq_revision() != rm.revision) return RM_SEQUENCE;
    if (!rm.next && bytes && data[0] != SQ_PROJECT_VERSION) return RM_INVALID;
    int r = sq_stream_write(data, bytes);
    (void)sq_project_valid();               /* bring what has arrived into range at once */
    if (r) return RM_INVALID;
    rm.revision = seq_revision();
    return RM_OK;
}
static unsigned rm_project_finish(void)
{
    if (seq_load_end() || sq_load_at != sizeof pr || !sq_project_valid()) return RM_INVALID;
    rm.started = 0;
    rm_release();
    sq_tempo(pr.bpm_low | pr.bpm_high << 8);
    sq_apply(); sq_apply_sense(); sq_track_reset();
    sq.work_revision = sq.kept_revision = ~seq_revision();    /* autosave stores the new work */
    sq.dirty = 0;
    sq_toast("EDITOR", "PROJECT", -1);
    return RM_OK;
}

/* ---- Requests ---- reply data goes to `out`, *n bytes after the status. */
static unsigned rm_hello(uint8_t *out, unsigned *n)
{
    out[0] = 1; out[1] = SEQ_TRACKS; out[2] = SEQ_SEQUENCES; out[3] = SEQ_STEPS; out[4] = SQ_CONTROLS;
    rm_put16(out + 5, (unsigned)sizeof pr);
    out[7] = (uint8_t)sq_playing(); out[8] = pr.slot;
    rm_put16(out + 9, seq_free_events());
    rm_put32(out + 11, seq_revision());
    *n = 15;
    return RM_OK;
}
static unsigned rm_read(const uint8_t *d, unsigned bytes, uint8_t *out, unsigned *n)
{
    if (bytes != 7) return RM_INVALID;
    unsigned object = d[0], a = d[1], b = d[2];
    uint32_t offset = rm_u32(d + 3);
    if (object < RM_INSTRUMENT || object > RM_PROJECT || a >= (object == RM_PROJECT ? 1U : (unsigned)SEQ_TRACKS) ||
        b >= (object == RM_PATTERN ? (unsigned)SEQ_SEQUENCES : 1U)) return RM_INVALID;
    if (!offset) {
        rm_abort();
        if (object == RM_PROJECT) {
            if (sq.saving) return seqadv_clock.running ? RM_BUSY : RM_PENDING;
            rm_hold();
            seq_save_begin();
            rm.total = (uint32_t)sizeof pr + seq_save_size();
            sq_stream_at = 0;
        } else if (object == RM_PATTERN) {
            rm.total = RM_PATTERN_HEAD + (uint32_t)seq_pattern(a, b)->count * RM_EVENT;
            rm.id = (uint16_t)seq_first(a, b); rm.index = 0;
        } else {
            rm_instrument_read(a);
            rm.total = RM_INSTRUMENT_BYTES;
        }
        rm.kind = RM_READ; rm.object = (uint8_t)object; rm.a = (uint8_t)a; rm.b = (uint8_t)b; rm.next = 0;
        rm.revision = seq_revision(); rm.check = sq_project_check();
    } else if (rm.kind != RM_READ || rm.object != object || rm.a != a || rm.b != b || offset != rm.next) {
        if (rm.kind == RM_READ) rm_end();
        return RM_SEQUENCE;
    }
    /* Edited since the first part: what was sent no longer fits the rest. */
    if (object != RM_INSTRUMENT && (seq_revision() != rm.revision || (object == RM_PROJECT && sq_project_check() != rm.check))) {
        rm_end();
        return RM_SEQUENCE;
    }
    unsigned count = rm.total - rm.next < RM_CHUNK ? (unsigned)(rm.total - rm.next) : RM_CHUNK;
    rm_put32(out, rm.total);
    if (object == RM_PROJECT) {
        for (unsigned got = 0; got < count;) {
            int r = sq_stream_read(out + 4 + got, count - got);
            if (r <= 0) { rm_end(); return RM_SEQUENCE; }
            got += (unsigned)r;
        }
    } else for (unsigned i = 0; i < count; ++i)
        out[4 + i] = object == RM_PATTERN ? rm_pattern_byte(rm.next + i) : rm.stage[rm.next + i];
    rm.next += count;
    *n = 4 + count;
    if (rm.next >= rm.total) rm_end();
    return RM_OK;
}
static unsigned rm_write(const uint8_t *d, unsigned bytes, uint8_t *out, unsigned *n)
{
    if (bytes < 11) return RM_INVALID;
    unsigned object = d[0], a = d[1], b = d[2];
    uint32_t total = rm_u32(d + 3), offset = rm_u32(d + 7);
    const uint8_t *data = d + 11;
    unsigned size = bytes - 11, status;
    if (object < RM_INSTRUMENT || object > RM_PROJECT || a >= (object == RM_PROJECT ? 1U : (unsigned)SEQ_TRACKS) ||
        b >= (object == RM_PATTERN ? (unsigned)SEQ_SEQUENCES : 1U) || !size || offset >= total || size > total - offset ||
        (object == RM_INSTRUMENT && total != RM_INSTRUMENT_BYTES) ||
        (object == RM_PATTERN && total > RM_PATTERN_HEAD + (uint32_t)RM_PATTERN_EVENTS * RM_EVENT) ||
        (object == RM_PROJECT && (total < sizeof pr + RM_STREAM_MIN || total > sizeof pr + RM_STREAM_MAX))) {
        if (rm.kind == RM_WRITE) rm_abort();
        return RM_INVALID;
    }
    if (!offset && !rm.work) {                  /* a new write */
        if (!rm.backup) rm_abort();
        if (object == RM_PROJECT) {
            status = rm_backup();
            if (status == RM_PENDING) return status;
            rm.backup = 0;
            if (status) return status;
        } else if (sq.saving) return seqadv_clock.running ? RM_BUSY : RM_PENDING;
        rm.kind = RM_WRITE; rm.object = (uint8_t)object; rm.a = (uint8_t)a; rm.b = (uint8_t)b;
        rm.total = total; rm.next = 0; rm.at = 0; rm.started = 0;
        if (object == RM_PATTERN) {
            status = rm_pattern_begin(data, size);
            if (status) { rm_end(); return status; }
        } else if (object == RM_PROJECT) {
            sq_stop(); sq_all_off(); seqadv_clock.running = 0;
            rm_hold();
            sq_load_at = 0; seq_load_begin();
            rm.revision = seq_revision();
            rm.started = 1;
            sq_toast("EDITOR", "LOADING", -1);
        }
    } else if (!rm.work && (rm.kind != RM_WRITE || rm.object != object || rm.a != a || rm.b != b || rm.total != total ||
                            offset != rm.next)) {
        if (rm.kind == RM_WRITE) rm_abort();
        return RM_SEQUENCE;
    }
    rm.work = 1;
    if (object == RM_INSTRUMENT) {
        memcpy(rm.stage + offset, data, size);
        status = RM_OK;
    } else if (object == RM_PATTERN) status = rm_pattern_write(data, size);
    else status = rm_project_write(data, size);
    if (status == RM_PENDING) return status;
    rm.work = 0; rm.at = 0;
    if (!status) {
        rm.next += size;
        if (rm.next == rm.total) {
            if (object == RM_INSTRUMENT) status = rm_instrument_apply(a);
            else if (object == RM_PROJECT) status = rm_project_finish();
            else if (rm.index != rm.count || rm.fill) status = RM_INVALID;
            else rm_fix_view();
            if (!status) rm_end();
        }
    }
    if (status) { rm_abort(); return status; }
    rm_put32(out, offset + size);
    *n = 4;
    return RM_OK;
}

/* ---- Frames ---- */
static int rm_decode(void)
{
    uint8_t *m = rm.rx;
    unsigned n = rm.rx_length, sum = 0;
    if (m[0] != 0xf0 || m[1] != 0x7d || m[2] != 'S' || m[3] != 'Q' || m[4] != 1 || m[n - 1] != 0xf7) return 0;
    for (unsigned i = 1; i + 1 < n; ++i) { if (m[i] > 127) return 0; sum += m[i]; }
    if (sum & 127U) return 0;
    unsigned packed = n - 9, size = packed * 7U / 8U;
    if (size > RM_DATA_MAX) return 0;
    rm.hash = signature(5381U, m, n);
    rm.cmd = m[5]; rm.token = m[6];
    uint32_t value = 0;
    unsigned bits = 0, out = 0;
    for (unsigned i = 7; i < 7 + packed; ++i) {     /* out stays behind i: in place */
        value |= (uint32_t)m[i] << bits; bits += 7;
        if (bits >= 8) { m[out++] = (uint8_t)value; value >>= 8; bits -= 8; }
    }
    if (value || bits >= 7) return 0;
    rm.data_length = (uint16_t)out;
    return 1;
}
static void rm_send(uint32_t now)
{
    int r = fm1_midi_send_port(rm.reply_port, rm.reply, rm.reply_length);
    rm.reply_pending = r == -2 && now - rm.reply_at <= 2000U;
}
static void rm_reply(const uint8_t *data, unsigned count, uint32_t now)
{
    uint8_t *r = rm.reply;
    r[0] = 0xf0; r[1] = 0x7d; r[2] = 'S'; r[3] = 'Q'; r[4] = 1; r[5] = (uint8_t)((rm.cmd | 64U) & 127U); r[6] = rm.token;
    unsigned at = 7, value = 0, bits = 0, sum = 0;
    for (unsigned i = 0; i < count; ++i) {
        value |= (unsigned)data[i] << bits; bits += 8;
        while (bits >= 7) { r[at++] = value & 127U; value >>= 7; bits -= 7; }
    }
    if (bits) r[at++] = value & 127U;
    for (unsigned i = 1; i < at; ++i) sum += r[i];
    r[at++] = (uint8_t)((0U - sum) & 127U);
    r[at++] = 0xf7;
    rm.reply_length = (uint8_t)at; rm.reply_port = rm.rx_port; rm.reply_at = now;
    rm_send(now);
}

void seqadv_remote_poll(void)
{
    if (!sq.active) return;
    uint32_t now = fm1_millis();
    if (rm.held) sq.dirty_since = now;
    /* PLAY during a project write: the old work comes back before it is heard. */
    if (rm.kind == RM_WRITE && rm.object == RM_PROJECT && rm.started && sq_playing()) rm_abort();
    if (rm.reply_pending) { rm_send(now); if (rm.reply_pending) return; }
    if (!rm.rx_length) {
        /* A transfer that stopped half way is undone. */
        if (rm.kind && now - rm.touched >= RM_IDLE_MS) rm_abort();
        return;
    }
    sq_service();                           /* timing path first */
    if (!rm.decoded) {
        if (!rm_decode()) { rm.rx_length = 0; return; }     /* damaged: no answer */
        rm.decoded = 1; rm.work = 0;
        /* The same request again (its reply was lost): answer, do not apply twice. */
        if (rm.hash == rm.done_hash && rm.data_length >= 7 &&
            ((rm.cmd == RM_WRITE && now - rm.done_at < RM_REPEAT_MS) || (rm.cmd == RM_READ && rm_u32(rm.rx + 3)))) {
            rm.rx_length = 0; rm.reply_port = rm.rx_port; rm.reply_at = now;
            rm_send(now);
            return;
        }
    }
    uint8_t data[RM_REPLY_DATA];
    unsigned n = 0, status;
    if (rm.cmd != RM_HELLO) rm.touched = now;     /* HELLO does not keep a transfer alive */
    if (rm.cmd == RM_HELLO) status = rm.data_length ? RM_INVALID : rm_hello(data + 1, &n);
    else if (rm.cmd == RM_READ) status = rm_read(rm.rx, rm.data_length, data + 1, &n);
    else if (rm.cmd == RM_WRITE) status = rm_write(rm.rx, rm.data_length, data + 1, &n);
    else status = RM_INVALID;
    sq_service();
    if (status == RM_PENDING) { if (rm.work) fm1_control_request(); return; }
    data[0] = (uint8_t)status;
    rm.done_hash = status ? 0 : rm.hash;
    rm.done_at = now;
    rm.rx_length = 0;
    rm_reply(data, status ? 1 : n + 1, now);
}
