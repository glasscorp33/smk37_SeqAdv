/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* KoalaPad: the SMK-37 Elite as a plain MIDI controller for Koala Sampler
 * (iPad), on the SeqAdv dedicated base (M1.5). No sequencer, no clock.
 *
 * Koala triggers its pads from MIDI notes only (CC cannot trigger a pad).
 * With "Use MIDI mapping" off, Koala listens on one channel and plays pad
 * 1 of bank A from its "MIDI Note Offset", the next pads from the next
 * notes (16 pads x banks A-D = 64 notes). So:
 *   pads  -> plain note on / note off on the PAD channel (default 1),
 *            base note (default 36) + bank x 16 + pad; no aftertouch stream
 *   keys  -> notes on the KEY channel (default 2), for Koala's keyboard mode
 *   knobs, faders, buttons -> CCs for Koala's MIDI learn
 *
 * Included at the end of screen.c (5x7 font, band buffer). Control task
 * only. Settings live in RAM (defaults at power-on); see docs/koala/.
 *
 * Names kept from SeqAdv for the shared plumbing: sq_boot, sq_frame,
 * sq_service, sq_phase (screen.c), seqadv_clock and seqadv_phase (polled by
 * app/board/scan.c, never running here), seqadv_active (simulator). */
#include "seqadv_clock.h"
struct seqadv_clock seqadv_clock;           /* stays stopped: scan.c poll returns at once */
volatile uint8_t seqadv_phase;
int seqadv_active(void) { return 1; }

/* Raw control IDs as delivered by smk37_control_event (verified on the
 * Elite 2026-11-28, docs/seqadv/M2-design.md section 2). */
enum { KP_BTN_KNOB_BANK = 0, KP_BTN_FADER_BANK = 1, KP_BTN_LEFT = 2, KP_BTN_RIGHT = 3,
       KP_BTN_OCT_DOWN = 4, KP_BTN_OCT_UP = 5, KP_BTN_GLOBE = 10, KP_BTN_BT = 11,
       KP_BTN_PLAY = 16, KP_BUTTONS = 18,
       KP_KEYS = 37, KP_PADS = 16, KP_KNOBS = 8, KP_FADERS = 4,
       KP_WHEEL_PITCH = 4, KP_WHEEL_MOD = 5 };
enum { KP_NONE = 255, KP_KEY_BASE = 48 /* key 0 = C3 at octave 0 */, KP_TAP_MS = 250,
       KP_LINES = 12, KP_COLUMNS = 20, KP_SCALE = 2, KP_ROW = 20, KP_TEXT = 40 };
enum { KP_PORT_DIN = 1, KP_PORT_USB = 2, KP_PORT_BLE = 4 };

/* CC numbers. Chosen from the MIDI spec's undefined / general-purpose
 * ranges (no bank select, volume, sustain or channel-mode numbers), so a
 * Koala learn never collides with something a host interprets. */
static const uint8_t kp_knob_cc[2][KP_KNOBS] = {{20, 21, 22, 23, 24, 25, 26, 27},
                                               {102, 103, 104, 105, 106, 107, 108, 109}};
static const uint8_t kp_fader_cc[2][KP_FADERS] = {{16, 17, 18, 19}, {85, 86, 87, 88}};
/* Buttons sent as momentary CCs (127 down, 0 up) on the pad channel. */
static const uint8_t kp_button_cc[KP_BUTTONS] = {
    [6] = 116 /* ARP */, [7] = 117 /* NOTE REPEAT */, [8] = 118 /* SCALE */, [9] = 119 /* CHORD */,
    [12] = 113 /* PATCH */, [13] = 114 /* PARA */, [14] = 115 /* FX */, [15] = 112 /* SEQ */,
    [16] = 110 /* SEQ PLAY */, [17] = 111 /* SEQ REC */ };
enum { KP_CC_BANK_DOWN = 14, KP_CC_BANK_UP = 15 };   /* < and > when K5 is set to CC */
/* fm1_led_set index of a raw button, or 255 (panel.c physical[] read backwards). */
static const uint8_t kp_button_led[KP_BUTTONS] = {
    255, 255, 255, 9, 0, 1, 10, 255, 3, 4, 7, 255, 8, 6, 2, 11, 12, 13 };

enum { KP_OUT_ALL, KP_OUT_USB, KP_OUT_BLE, KP_OUT_USB_BLE, KP_OUT_DIN, KP_OUTS };
static const uint8_t kp_out_ports[KP_OUTS] = {
    KP_PORT_DIN | KP_PORT_USB | KP_PORT_BLE, KP_PORT_USB, KP_PORT_BLE, KP_PORT_USB | KP_PORT_BLE, KP_PORT_DIN };
static const char *const kp_out_names[KP_OUTS] = {"ALL", "USB", "BLE", "USB+BLE", "DIN"};

static struct {
    /* Settings (setup page, GLOBE). */
    uint8_t pad_channel, key_channel, base, order, bank_cc, velocity, out, knob_rel, sense;
    /* State. */
    uint8_t bank, knob_bank, fader_bank, setup, shift, shift_used;
    int8_t octave;
    uint32_t shift_since;
    uint8_t knob_value[2][KP_KNOBS], fader_known;
    uint8_t pad_note[KP_PADS], pad_channel_on[KP_PADS], pad_ports[KP_PADS];
    uint8_t key_note[KP_KEYS], key_channel_on[KP_KEYS], key_ports[KP_KEYS];
    uint32_t buttons_down;
    /* Shown on the screen. */
    uint8_t last_pad, last_note, last_velocity, last_cc, last_cc_value, last_cc_channel;
    uint8_t kind, id; int16_t value; uint32_t events, errors;
    uint16_t dirty_lines;
    uint8_t clear;
    char shown[KP_LINES][KP_COLUMNS + 1];
} kp;

/* ---- MIDI out ---- */
static void kp_send(unsigned ports, const uint8_t *bytes, unsigned n)
{
    for (unsigned port = 0; port < 3; ++port)
        if (ports & (1U << port)) {
            /* -1: port offline (USB unplugged, BLE not paired): not an error. */
            if (fm1_midi_send_port(port, bytes, n) == -2) ++kp.errors;
        }
}
static void kp_send3(unsigned ports, unsigned status, unsigned a, unsigned b)
{
    uint8_t m[3] = {(uint8_t)status, (uint8_t)(a & 127U), (uint8_t)(b & 127U)};
    kp_send(ports, m, 3);
}
static unsigned kp_ports(void) { return kp_out_ports[kp.out % KP_OUTS]; }

/* Pad velocity (K6). The scanner's own curve is steep: a medium hit gives
 * about 20-40 (peak 512 of 1023 -> 23). SOFT lifts it (square root:
 * 23 -> 54, 67 -> 92), LINEAR keeps it, HARD lowers it, FIX sends a fixed
 * value. */
enum { KP_VEL_SOFT, KP_VEL_LINEAR, KP_VEL_HARD, KP_VEL_FIX127, KP_VEL_FIX100, KP_VEL_FIX64, KP_VELS };
static const char *const kp_vel_names[KP_VELS] = {"SOFT", "LINEAR", "HARD", "FIX 127", "FIX 100", "FIX 64"};
static unsigned kp_velocity(unsigned v)
{
    if (v > 127U) v = 127U;
    if (!v) v = 1;
    switch (kp.velocity) {
    case KP_VEL_SOFT: { unsigned x = v * 127U, r = 0; while ((r + 1U) * (r + 1U) <= x) ++r; return r; }
    case KP_VEL_HARD: { unsigned h = v * v / 127U; return h ? h : 1U; }
    case KP_VEL_FIX127: return 127;
    case KP_VEL_FIX100: return 100;
    case KP_VEL_FIX64: return 64;
    default: return v;
    }
}
/* Pad sensitivity (K8): 1 = the scanner's stock thresholds, 4 = lightest. */
static void kp_apply_sense(void)
{
#ifndef FM1_OPEN_WEB
    smk37_pad_sense(kp.sense);
#endif
}
static void kp_cc(unsigned channel, unsigned cc, unsigned value)
{
    kp_send3(kp_ports(), 0xB0U | channel, cc, value);
    kp.last_cc = (uint8_t)cc; kp.last_cc_value = (uint8_t)value; kp.last_cc_channel = (uint8_t)channel;
}

/* Pad -> slot 0..15 (note = first note + slot). Pads 0-7 are the top row,
 * 8-15 the bottom row, left to right.
 * KOALA (default): Koala numbers a bank as a 4 x 4 grid from its bottom row
 *   up (4 notes per grid row) and, with 2 x 8 pads on screen, draws grid
 *   rows 3 | 2 as its top row and 1 | 0 as its bottom row. Found on
 *   Michael's iPad 2026-12-20 (with BOTTOM both halves of each row were
 *   swapped). Slot = (3 - pad / 4) * 4 + pad % 4.
 * TOP: top row = slots 0-7. BOTTOM (MPC style): bottom row = slots 0-7. */
enum { KP_ORDER_KOALA, KP_ORDER_TOP, KP_ORDER_BOTTOM, KP_ORDERS };
static const char *const kp_order_names[KP_ORDERS] = {"KOALA", "TOP", "BOTTOM"};
static unsigned kp_slot(unsigned pad)
{
    if (kp.order == KP_ORDER_TOP) return pad;
    if (kp.order == KP_ORDER_BOTTOM) return pad < 8U ? pad + 8U : pad - 8U;
    return (3U - pad / 4U) * 4U + pad % 4U;
}
static unsigned kp_first_note(void) { return kp.base + (kp.bank_cc ? 0U : kp.bank * 16U); }
static unsigned kp_pad_note(unsigned pad) { return kp_first_note() + kp_slot(pad); }

/* Note off for whatever a pad or key started, on its own channel and ports. */
static void kp_pad_off(unsigned pad)
{
    if (kp.pad_note[pad] == KP_NONE) return;
    kp_send3(kp.pad_ports[pad], 0x80U | kp.pad_channel_on[pad], kp.pad_note[pad], 0);
    kp.pad_note[pad] = KP_NONE;
}
static void kp_key_off(unsigned key)
{
    if (kp.key_note[key] == KP_NONE) return;
    kp_send3(kp.key_ports[key], 0x80U | kp.key_channel_on[key], kp.key_note[key], 0);
    kp.key_note[key] = KP_NONE;
}
static void kp_all_off(void)
{
    for (unsigned i = 0; i < KP_PADS; ++i) kp_pad_off(i);
    for (unsigned i = 0; i < KP_KEYS; ++i) kp_key_off(i);
}

static void kp_pad(unsigned pad, unsigned velocity)
{
    kp_pad_off(pad);                        /* a repeated press never leaves a note hanging */
    if (!velocity) return;
    unsigned note = kp_pad_note(pad);
    if (note > 127U) return;
    velocity = kp_velocity(velocity);
    kp_send3(kp_ports(), 0x90U | kp.pad_channel, note, velocity);
    kp.pad_note[pad] = (uint8_t)note; kp.pad_channel_on[pad] = kp.pad_channel; kp.pad_ports[pad] = (uint8_t)kp_ports();
    kp.last_pad = (uint8_t)pad; kp.last_note = (uint8_t)note; kp.last_velocity = (uint8_t)velocity;
}
static void kp_key(unsigned key, unsigned velocity)
{
    kp_key_off(key);
    if (!velocity) return;
    int note = KP_KEY_BASE + 12 * kp.octave + (int)key;
    if (note < 0 || note > 127) return;
    if (velocity > 127U) velocity = 127U;
    kp_send3(kp_ports(), 0x90U | kp.key_channel, (unsigned)note, velocity);
    kp.key_note[key] = (uint8_t)note; kp.key_channel_on[key] = kp.key_channel; kp.key_ports[key] = (uint8_t)kp_ports();
}

static int kp_clamp(int value, int low, int high) { return value < low ? low : value > high ? high : value; }
static int kp_wrap(int value, int count) { return ((value % count) + count) % count; }

/* Setup page: each knob changes one setting. */
static void kp_setting(unsigned knob, int delta)
{
    if (kp.shift && knob == 2) delta *= 8;                  /* SHIFT + K3: 8 notes at a time */
    if (kp.shift && knob == 7) { kp.knob_rel = (uint8_t)kp_wrap(kp.knob_rel + delta, 2); return; }
    switch (knob) {
    case 0: kp.pad_channel = (uint8_t)kp_clamp(kp.pad_channel + delta, 0, 15); break;
    case 1: kp.key_channel = (uint8_t)kp_clamp(kp.key_channel + delta, 0, 15); break;
    case 2: kp.base = (uint8_t)kp_clamp(kp.base + delta, 0, 127); break;
    case 3: kp.order = (uint8_t)kp_wrap(kp.order + delta, KP_ORDERS); break;
    case 4: kp.bank_cc = (uint8_t)kp_wrap(kp.bank_cc + delta, 2); if (kp.bank_cc) kp.bank = 0; break;
    case 5: kp.velocity = (uint8_t)kp_wrap(kp.velocity + delta, KP_VELS); break;
    case 6: kp.out = (uint8_t)kp_wrap(kp.out + delta, KP_OUTS); break;
    case 7: kp.sense = (uint8_t)kp_clamp(kp.sense + delta, 1, 4); kp_apply_sense(); break;
    }
}
static void kp_knob(unsigned knob, int delta)
{
    unsigned cc = kp_knob_cc[kp.knob_bank][knob];
    if (kp.knob_rel) {
        /* Relative, "binary offset": 64 + detents (65 = +1, 63 = -1). */
        kp_cc(kp.pad_channel, cc, (unsigned)kp_clamp(64 + delta, 1, 127));
        return;
    }
    if (kp.shift) delta *= 8;               /* SHIFT + knob: coarse */
    int value = kp_clamp(kp.knob_value[kp.knob_bank][knob] + delta, 0, 127);
    if (value == kp.knob_value[kp.knob_bank][knob]) return;
    kp.knob_value[kp.knob_bank][knob] = (uint8_t)value;
    kp_cc(kp.pad_channel, cc, (unsigned)value);
}

static void kp_led(unsigned button, int on)
{
    if (button < KP_BUTTONS && kp_button_led[button] != 255) fm1_led_set(kp_button_led[button], on);
}
static void kp_button(unsigned id, int down)
{
    if (id >= KP_BUTTONS) return;
    if (down) kp.buttons_down |= 1U << id; else kp.buttons_down &= ~(1U << id);
    if (id == KP_BTN_KNOB_BANK) {
        /* Tap (short, nothing else touched): next knob bank. Held: SHIFT. */
        uint32_t now = fm1_millis();
        if (down) { kp.shift = 1; kp.shift_used = 0; kp.shift_since = now; }
        else {
            if (!kp.shift_used && now - kp.shift_since < KP_TAP_MS) kp.knob_bank ^= 1U;
            kp.shift = 0;
        }
        return;
    }
    if (id == KP_BTN_GLOBE) {
        if (down) { kp.setup = !kp.setup; kp.dirty_lines = 0xfffU; kp.clear = 1; kp_led(id, kp.setup); }
        return;
    }
    if (id == KP_BTN_BT) return;            /* left to the library */
    if (kp_button_cc[id]) {
        if (down && kp.shift && id == KP_BTN_PLAY) {
            /* SHIFT + SEQ PLAY: panic, also All Notes Off on both channels. */
            kp_all_off();
            kp_send3(kp_ports(), 0xB0U | kp.pad_channel, 123, 0);
            if (kp.key_channel != kp.pad_channel) kp_send3(kp_ports(), 0xB0U | kp.key_channel, 123, 0);
            return;
        }
        kp_cc(kp.pad_channel, kp_button_cc[id], down ? 127U : 0U);
        kp_led(id, down);
        return;
    }
    if (id == KP_BTN_LEFT || id == KP_BTN_RIGHT) {
        if (kp.bank_cc) { kp_cc(kp.pad_channel, id == KP_BTN_RIGHT ? KP_CC_BANK_UP : KP_CC_BANK_DOWN, down ? 127U : 0U); return; }
        if (down) kp.bank = (uint8_t)kp_clamp(kp.bank + (id == KP_BTN_RIGHT ? 1 : -1), 0, 3);
        return;
    }
    if (!down) return;
    if (id == KP_BTN_OCT_DOWN || id == KP_BTN_OCT_UP) {
        /* LEDs show the direction the keyboard is shifted. */
        kp.octave = (int8_t)kp_clamp(kp.octave + (id == KP_BTN_OCT_UP ? 1 : -1), -3, 3);
        kp_led(KP_BTN_OCT_DOWN, kp.octave < 0); kp_led(KP_BTN_OCT_UP, kp.octave > 0);
    } else if (id == KP_BTN_FADER_BANK) kp.fader_bank ^= 1U;
}

/* ---- Entry points ---- */

/* Once at start-up, from groove_screen_init. */
static void sq_boot(void)
{
    memset(&kp, 0, sizeof kp);
    kp.pad_channel = 0; kp.key_channel = 1; kp.base = 36;
    kp.velocity = KP_VEL_SOFT; kp.sense = 2; kp_apply_sense();
    memset(kp.pad_note, KP_NONE, sizeof kp.pad_note);
    memset(kp.key_note, KP_NONE, sizeof kp.key_note);
    memset(kp.knob_value, 64, sizeof kp.knob_value);
    kp.last_pad = KP_NONE; kp.last_cc = KP_NONE;
    kp.dirty_lines = 0xfffU; kp.clear = 1;
}
static void sq_service(void) {}
static uint32_t sq_phase(unsigned phase, uint32_t started) { seqadv_phase = (uint8_t)phase; return started; }

/* The scanner lost events (queue overflow): releases may be among them. */
void seqadv_panic(void)
{
    kp_all_off();
    kp.shift = 0; kp.buttons_down = 0;
}

/* Every panel event, from smk37_control_event (app/smk37_controls.c). */
void seqadv_event(unsigned kind, unsigned id, int value)
{
    kp.kind = (uint8_t)kind; kp.id = (uint8_t)id; kp.value = (int16_t)value; ++kp.events;
    if (kp.shift && value && !(kind == SMK37_BUTTON && id == KP_BTN_KNOB_BANK)) kp.shift_used = 1;
    if (kind == SMK37_PAD && id < KP_PADS) kp_pad(id, (unsigned)value);
    else if (kind == SMK37_KEY && id < KP_KEYS) kp_key(id, (unsigned)value);
    else if (kind == SMK37_BUTTON) kp_button(id, value != 0);
    else if (kind == SMK37_ENCODER && value && id < KP_KNOBS) {
        if (kp.setup) kp_setting(id, value); else kp_knob(id, value);
    } else if (kind == SMK37_FADER && id < KP_FADERS) {
        /* The scanner reports every fader once at start-up: that is the
         * position, nothing is sent. Afterwards: absolute CC. */
        unsigned known = kp.fader_known & (1U << id);
        kp.fader_known |= (uint8_t)(1U << id);
        if (known) kp_cc(kp.pad_channel, kp_fader_cc[kp.fader_bank][id], (unsigned)kp_clamp(value, 0, 127));
    } else if (kind == SMK37_FADER && id == KP_WHEEL_PITCH) {
        /* 0..127, centre 64 -> 14-bit bend, centre 8192. */
        unsigned bend = (unsigned)kp_clamp(value, 0, 127) << 7;
        if (value >= 127) bend = 16383;
        kp_send3(kp_ports(), 0xE0U | kp.key_channel, bend & 127U, bend >> 7);
    } else if (kind == SMK37_FADER && id == KP_WHEEL_MOD) {
        kp_cc(kp.key_channel, 1, (unsigned)kp_clamp(value, 0, 127));
    }                                       /* pad pressure and pedal: not sent */
}

/* Pad colours (smk37_pad_color, app/board/panel.c). Even channel values
 * only: if a frame is ever shifted by one bit it dims instead of changing
 * colour (M1 observation). The pad sending the bank's first note is brighter. */
uint32_t seqadv_pad_color(unsigned pad)
{
    static const uint32_t bank_colour[4] = {0x001A00, 0x00081E, 0x1E0E00, 0x14001E};  /* A green, B blue, C orange, D purple */
    static const uint32_t first_colour[4] = {0x0A400A, 0x0A1C46, 0x46200A, 0x300A46};
    if (pad >= KP_PADS) return 0;
    if (kp.pad_note[pad] != KP_NONE) return 0x606060;
    if (kp_pad_note(pad) > 127U) return 0;
    unsigned b = kp.bank_cc ? 0U : kp.bank & 3U;
    return kp_slot(pad) == 0 ? first_colour[b] : bank_colour[b];
}
/* Panel LEDs (panel.c): FADER BANK lit for fader bank 2, KNOB BANK for knob bank 2. */
unsigned seqadv_fader_bank(void) { return kp.fader_bank; }
unsigned seqadv_knob_led(void) { return kp.knob_bank || kp.shift; }

/* ---- Screen: 12 text rows, one asynchronous transfer per row ---- */
static char *kp_put(char *out, const char *s) { while (*s) *out++ = *s++; *out = 0; return out; }
static char *kp_number(char *out, long value, unsigned width)
{
    char digits[12]; unsigned n = 0;
    unsigned long v = value < 0 ? (unsigned long)-value : (unsigned long)value;
    if (value < 0) *out++ = '-';
    do { digits[n++] = (char)('0' + v % 10U); v /= 10U; } while (v);
    while (n < width) digits[n++] = '0';
    while (n) *out++ = digits[--n];
    *out = 0; return out;
}

/* Draw one text row. Returns 0 when the LCD is still busy; the row stays owed. */
static int kp_line(unsigned line, const char *s, uint16_t color)
{
    if (!(kp.dirty_lines & (1U << line)) && !strcmp(kp.shown[line], s)) return 1;
    if (fm1_screen_pending()) return 0;
    enum { W = FM1_SCREEN_WIDTH, H = 7 * KP_SCALE };
    for (unsigned i = 0; i < W * H; ++i) paint_pixels[i] = BACK;
    unsigned x = 0;
    for (const char *p = s; *p && x + 6U * KP_SCALE <= W; ++p, x += 6U * KP_SCALE) {
        char letter = *p >= 'a' && *p <= 'z' ? (char)(*p - 'a' + 'A') : *p;
        const uint8_t *shape = NULL;
        if (*p >= '0' && *p <= '9') shape = font[*p - '0'];
        else if (letter >= 'A' && letter <= 'Z') shape = font[10 + letter - 'A'];
        else if ((unsigned char)*p >= '!' && (unsigned char)*p <= '~') {
            unsigned c = (unsigned char)*p;
            shape = punctuation[c - (c < ':' ? 33U : c < '[' ? 43U : c < '{' ? 69U : 95U)];
        }
        if (!shape) continue;
        for (unsigned row = 0; row < H; ++row)
            for (unsigned col = 0; col < 5U * KP_SCALE; ++col)
                if (shape[col / KP_SCALE] & (1U << (row / KP_SCALE)))
                    paint_pixels[row * W + x + col] = color;
    }
    if (fm1_screen_submit(0, 4U + line * KP_ROW, W, H, paint_pixels, W * H)) return 0;
    strncpy(kp.shown[line], s, KP_COLUMNS); kp.shown[line][KP_COLUMNS] = 0;
    kp.dirty_lines &= (uint16_t)~(1U << line);
    return 1;
}

static char *kp_range(char *p, unsigned first, unsigned last)
{
    p = kp_number(p, first, 3); *p++ = '-'; return kp_number(p, last, 3);
}
static void kp_text_main(char text[KP_LINES][KP_TEXT])
{
    static const char *const kinds[8] = {"BTN", "KEY", "PRS", "PAD", "ENC", "CMB", "PED", "FDR"};
    char *p;
    kp_put(text[0], "KOALA PAD");
    p = kp_put(text[1], "PADS CH"); p = kp_number(p, kp.pad_channel + 1L, 2);
    if (kp.bank_cc) kp_put(p, " BANK CC");
    else { p = kp_put(p, " BANK "); *p++ = (char)('A' + kp.bank); *p = 0; }
    unsigned first = kp_first_note(), last = first + 15U;
    p = kp_put(text[2], "NOTES "); kp_range(p, first, last > 127U ? 127U : last);
    p = kp_put(text[3], "PAD ORDER "); kp_put(p, kp_order_names[kp.order % KP_ORDERS]);
    p = kp_put(text[4], "KEYS CH"); p = kp_number(p, kp.key_channel + 1L, 2);
    p = kp_put(p, " OCT "); *p++ = kp.octave < 0 ? '-' : '+'; kp_number(p, kp.octave < 0 ? -kp.octave : kp.octave, 1);
    p = kp_put(text[5], "KNOBS "); *p++ = (char)('1' + kp.knob_bank); p = kp_put(p, " CC");
    p = kp_range(p, kp_knob_cc[kp.knob_bank][0], kp_knob_cc[kp.knob_bank][7]);
    if (kp.knob_rel) kp_put(p, " R");
    p = kp_put(text[6], "FADERS "); *p++ = (char)('1' + kp.fader_bank); p = kp_put(p, " CC");
    kp_range(p, kp_fader_cc[kp.fader_bank][0], kp_fader_cc[kp.fader_bank][KP_FADERS - 1]);
    p = kp_put(text[7], "PAD ");
    if (kp.last_pad == KP_NONE) kp_put(p, "--");
    else {
        p = kp_number(p, kp.last_pad + 1L, 2); p = kp_put(p, " N"); p = kp_number(p, kp.last_note, 3);
        p = kp_put(p, " V"); kp_number(p, kp.last_velocity, 3);
    }
    p = kp_put(text[8], "CC ");
    if (kp.last_cc == KP_NONE) kp_put(p, "--");
    else {
        p = kp_number(p, kp.last_cc, 3); p = kp_put(p, " = "); p = kp_number(p, kp.last_cc_value, 3);
        p = kp_put(p, " CH"); kp_number(p, kp.last_cc_channel + 1L, 2);
    }
    p = kp_put(text[9], "OUT "); p = kp_put(p, kp_out_names[kp.out % KP_OUTS]);
    if (kp.errors) { p = kp_put(p, " FULL "); kp_number(p, (long)kp.errors, 1); }
    kp_put(text[10], "GLOBE: SETUP");
    p = kp_put(text[11], "LAST "); p = kp_put(p, kp.events ? kinds[kp.kind & 7U] : "---");
    *p++ = ' '; p = kp_number(p, kp.id, 1); *p++ = ' '; kp_number(p, kp.value, 1);
}
static void kp_text_setup(char text[KP_LINES][KP_TEXT])
{
    char *p;
    kp_put(text[0], "SETUP  GLOBE = BACK");
    p = kp_put(text[1], "K1 PAD CH    "); kp_number(p, kp.pad_channel + 1L, 2);
    p = kp_put(text[2], "K2 KEY CH    "); kp_number(p, kp.key_channel + 1L, 2);
    p = kp_put(text[3], "K3 1ST NOTE  "); kp_number(p, kp.base, 3);
    p = kp_put(text[4], "K4 ORDER     "); kp_put(p, kp_order_names[kp.order % KP_ORDERS]);
    p = kp_put(text[5], "K5 < >       "); kp_put(p, kp.bank_cc ? "CC 14/15" : "NOTES");
    p = kp_put(text[6], "K6 VELOCITY  "); kp_put(p, kp_vel_names[kp.velocity % KP_VELS]);
    p = kp_put(text[7], "K7 OUT       "); kp_put(p, kp_out_names[kp.out % KP_OUTS]);
    p = kp_put(text[8], "K8 PAD SENSE "); kp_number(p, kp.sense, 1);
    p = kp_put(text[9], "S+K8 KNOBS   "); kp_put(p, kp.knob_rel ? "REL" : "ABS");
    kp_put(text[10], "IN KOALA: MIDI CH");
    p = kp_put(text[11], "= "); p = kp_number(p, kp.pad_channel + 1L, 1);
    p = kp_put(p, ", NOTE OFFSET "); kp_number(p, kp.base, 1);
}

/* Called from groove_screen_control after the panel has been read. */
static void sq_frame(void)
{
    if (kp.clear) {
        if (fm1_screen_pending()) return;
        fm1_screen_fill(0, 0, FM1_SCREEN_WIDTH, FM1_SCREEN_HEIGHT, BACK);
        kp.clear = 0;
    }
    static char text[KP_LINES][KP_TEXT];
    if (kp.setup) kp_text_setup(text); else kp_text_main(text);
    for (unsigned line = 0, ok = 1; line < KP_LINES && ok; ++line) {
        uint16_t color = line == 0 ? ACCENT : TEXT;
        if (!kp.setup && (line == 10 || line == 11)) color = DIM;
        if (kp.setup && line >= 10) color = AMBER;
        ok = (unsigned)kp_line(line, text[line], color);
    }
}
