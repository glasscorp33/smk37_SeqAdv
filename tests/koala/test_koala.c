/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* Host test of KoalaPad (app/koala_ui.inc): panel events in, MIDI out.
 * cc -std=gnu11 -Wall -Wextra -DFM1_OPEN_WEB -DFM1_HOST_TEST -Isdk/include -Iapp -Iapp/synth \
 *    tests/koala/test_koala.c app/smk37_controls.c -o test_koala && ./test_koala */
#include "../../app/screen.c"
#include <stdio.h>
#include <stdlib.h>

static uint8_t out[512][4]; static unsigned out_n, out_port_mask = 7, led[16];
static uint32_t now_ms;
int fm1_midi_send_port(unsigned port, const uint8_t *m, size_t n)
{
    if (!(out_port_mask & (1U << port))) return -1;
    if (port == FM1_MIDI_USB && out_n < 512) { memcpy(out[out_n], m, n); out[out_n][3] = (uint8_t)n; ++out_n; }
    return 0;
}
uint32_t fm1_millis(void) { return now_ms; }
void fm1_led_set(unsigned key, int on) { if (key < 16) led[key] = (unsigned)on; }
void fm1_controls_init(void) {}
void fm1_controls_read(struct fm1_controls *c) { memset(c, 0, sizeof *c); }
void fm1_screen_init(void) {}
void fm1_screen_fill(unsigned x, unsigned y, unsigned w, unsigned h, uint16_t c) { (void)x; (void)y; (void)w; (void)h; (void)c; }
int fm1_screen_submit(unsigned x, unsigned y, unsigned w, unsigned h, uint16_t *p, size_t n)
{ (void)x; (void)y; (void)w; (void)h; (void)p; (void)n; return 0; }
int fm1_screen_pending(void) { return 0; }

static int failures;
#define CHECK(c, ...) do { if (!(c)) { ++failures; printf("FAIL %s:%d ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static void ev(unsigned kind, unsigned id, int v) { seqadv_event(kind, id, v); }
static int expect(unsigned i, unsigned a, unsigned b, unsigned c)
{ return i < out_n && out[i][0] == a && out[i][1] == b && out[i][2] == c; }

int main(void)
{
    groove_screen_init();
    for (int i = 0; i < 20; ++i) groove_screen_control();

    /* KOALA order (default): top row 48-51 | 44-47, bottom row 40-43 | 36-39. */
    static const uint8_t koala[16] = {48, 49, 50, 51, 44, 45, 46, 47, 40, 41, 42, 43, 36, 37, 38, 39};
    for (unsigned p = 0; p < 16; ++p) {
        out_n = 0; ev(SMK37_PAD, p, 100); ev(SMK37_PAD, p, 0);
        CHECK(out_n == 2 && expect(0, 0x90, koala[p], 112) && expect(1, 0x80, koala[p], 0), "KOALA order pad %u", p);
    }
    CHECK(seqadv_pad_color(12) != seqadv_pad_color(13), "first-note pad (bottom row 5th) is marked");
    /* TOP order: top-left = 36, pad 16 = 51. */
    ev(SMK37_BUTTON, 10, 1); ev(SMK37_ENCODER, 3, 1); ev(SMK37_BUTTON, 10, 1);
    out_n = 0; ev(SMK37_PAD, 0, 100); ev(SMK37_PAD, 0, 0); ev(SMK37_PAD, 15, 90); ev(SMK37_PAD, 15, 0);
    CHECK(out_n == 4 && expect(0, 0x90, 36, 112) && expect(1, 0x80, 36, 0) && expect(2, 0x90, 51, 106) && expect(3, 0x80, 51, 0),
          "TOP: pads 1/16 -> notes 36/51 ch1 (n=%u)", out_n);
    /* Pressure stream sends nothing. */
    out_n = 0; ev(SMK37_PRESSURE, 3, 80); CHECK(out_n == 0, "pressure silent");
    /* Bank B with > : pad 1 = 52. A held pad ends on its own note. */
    out_n = 0; ev(SMK37_PAD, 0, 100); ev(SMK37_BUTTON, 3, 1); ev(SMK37_BUTTON, 3, 0); ev(SMK37_PAD, 0, 0);
    ev(SMK37_PAD, 0, 23); ev(SMK37_PAD, 0, 0);
    CHECK(expect(1, 0x80, 36, 0) && expect(2, 0x90, 52, 54), "bank B, held note released on 36 (n=%u)", out_n);
    for (int i = 0; i < 4; ++i) { ev(SMK37_BUTTON, 2, 1); ev(SMK37_BUTTON, 2, 0); }   /* back to A */
    /* Keys on channel 2, C3 = 48 for key 0; octave up = 60. */
    out_n = 0; ev(SMK37_KEY, 0, 70); ev(SMK37_KEY, 0, 0); ev(SMK37_BUTTON, 5, 1); ev(SMK37_BUTTON, 5, 0); ev(SMK37_KEY, 0, 70);
    CHECK(expect(0, 0x91, 48, 70) && expect(1, 0x81, 48, 0) && expect(2, 0x91, 60, 70), "keys ch2, octave");
    CHECK(led[1] == 1 && led[0] == 0, "OCT+ LED lit after release");
    ev(SMK37_KEY, 0, 0); ev(SMK37_BUTTON, 4, 1); ev(SMK37_BUTTON, 4, 0);
    /* Knob K1 = CC20 ch1 from 64; KNOB BANK tap -> bank 2 = CC102. */
    out_n = 0; ev(SMK37_ENCODER, 0, 1); ev(SMK37_BUTTON, 0, 1); ev(SMK37_BUTTON, 0, 0); ev(SMK37_ENCODER, 0, -2);
    CHECK(expect(0, 0xB0, 20, 65) && expect(1, 0xB0, 102, 62), "knob CCs and knob bank (n=%u)", out_n);
    /* SHIFT held + knob: x8, and the release is no tap (stays on bank 2). */
    out_n = 0; ev(SMK37_BUTTON, 0, 1); ev(SMK37_ENCODER, 0, 1); ev(SMK37_BUTTON, 0, 0); ev(SMK37_ENCODER, 0, 1);
    CHECK(expect(0, 0xB0, 102, 70) && expect(1, 0xB0, 102, 71), "shift coarse, no tap");
    /* Long press is no tap either. */
    ev(SMK37_BUTTON, 0, 1); now_ms += 400; ev(SMK37_BUTTON, 0, 0);
    out_n = 0; ev(SMK37_ENCODER, 1, 1); CHECK(expect(0, 0xB0, 103, 65), "long press keeps bank 2");
    ev(SMK37_BUTTON, 0, 1); ev(SMK37_BUTTON, 0, 0);   /* tap: back to bank 1 */
    /* Faders: first report silent, then CC16. */
    out_n = 0; ev(SMK37_FADER, 0, 40); ev(SMK37_FADER, 0, 41);
    CHECK(out_n == 1 && expect(0, 0xB0, 16, 41), "fader silent at boot, then CC16");
    /* Buttons: SEQ PLAY CC110 127/0. */
    out_n = 0; ev(SMK37_BUTTON, 16, 1); ev(SMK37_BUTTON, 16, 0);
    CHECK(expect(0, 0xB0, 110, 127) && expect(1, 0xB0, 110, 0), "PLAY momentary CC110");
    /* Setup: GLOBE, K1 pad channel +2 (ch3), K4 TOP -> BOTTOM, K6 fixed velocity. */
    ev(SMK37_BUTTON, 10, 1); ev(SMK37_BUTTON, 10, 0);
    out_n = 0; ev(SMK37_ENCODER, 0, 2); ev(SMK37_ENCODER, 3, 1); ev(SMK37_ENCODER, 5, 4);
    CHECK(out_n == 0, "setup knobs send nothing");
    CHECK(led[7] == 1, "GLOBE LED lit in setup");
    for (int i = 0; i < 20; ++i) groove_screen_control();
    ev(SMK37_BUTTON, 10, 1); ev(SMK37_BUTTON, 10, 0);
    out_n = 0; ev(SMK37_PAD, 8, 30); ev(SMK37_PAD, 8, 0); ev(SMK37_PAD, 0, 30);
    CHECK(expect(0, 0x92, 36, 100) && expect(2, 0x92, 44, 100), "bottom-left = 36 ch3 velocity 100");
    /* Panic: SHIFT + PLAY. */
    out_n = 0; ev(SMK37_BUTTON, 0, 1); ev(SMK37_BUTTON, 16, 1); ev(SMK37_BUTTON, 16, 0); ev(SMK37_BUTTON, 0, 0);
    CHECK(expect(0, 0x82, 44, 0) && expect(1, 0xB2, 123, 0), "panic releases held pad");
    /* Pitch wheel centre = 8192. */
    out_n = 0; ev(SMK37_FADER, 4, 64); CHECK(expect(0, 0xE1, 0, 64), "pitch centre");
    /* Bank D near the top: notes over 127 are not sent. */
    ev(SMK37_BUTTON, 10, 1); ev(SMK37_ENCODER, 2, 80); ev(SMK37_BUTTON, 10, 1);
    for (int i = 0; i < 3; ++i) { ev(SMK37_BUTTON, 3, 1); ev(SMK37_BUTTON, 3, 0); }
    CHECK(seqadv_pad_color(15) == 0, "pad beyond note 127 is dark");
    out_n = 0; ev(SMK37_PAD, 15, 50); CHECK(out_n == 0, "note > 127 not sent");
    for (int i = 0; i < 20; ++i) groove_screen_control();
    for (unsigned p = 0; p < 16; ++p) (void)seqadv_pad_color(p);
    /* Velocity curves: LINEAR, HARD; pad sense clamps 1..4; SHIFT + K8 = knob mode. */
    ev(SMK37_BUTTON, 10, 1); ev(SMK37_ENCODER, 5, -3); ev(SMK37_ENCODER, 7, 9);
    CHECK(kp.velocity == KP_VEL_LINEAR && kp.sense == 4, "velocity LINEAR, sense 4");
    ev(SMK37_BUTTON, 0, 1); ev(SMK37_ENCODER, 7, 1); ev(SMK37_BUTTON, 0, 0);
    CHECK(kp.knob_rel == 1 && kp.sense == 4, "SHIFT + K8 toggles knob mode only");
    ev(SMK37_ENCODER, 5, 1); CHECK(kp_velocity(64) == 32 && kp_velocity(1) == 1, "HARD curve");
    ev(SMK37_BUTTON, 10, 1);
    for (int i = 0; i < 20; ++i) groove_screen_control();
    printf(failures ? "%d FAILED\n" : "all KoalaPad tests passed\n", failures);
    return failures != 0;
}
