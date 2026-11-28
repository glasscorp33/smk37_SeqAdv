/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#ifndef SMK37_CONTROLS_H
#define SMK37_CONTROLS_H
#include "fm1.h"
/* Event kinds from the panel scanner (app/board/scan.c). */
enum { SMK37_BUTTON, SMK37_KEY, SMK37_PRESSURE, SMK37_PAD,
       SMK37_ENCODER, SMK37_COMBINATION, SMK37_PEDAL, SMK37_FADER };
void smk37_controls_reset(void);
void smk37_control_event(unsigned kind, unsigned id, int value);
void smk37_controls_snapshot(struct fm1_controls *out);
void smk37_controls_panic(void);
/* Used by app/board/panel.c for the mode LEDs and the pad colours. */
unsigned smk37_fader_bank(void);
unsigned smk37_shift_led(void);
unsigned smk37_pad_steps(void);
unsigned smk37_pad_focus(void);
unsigned smk37_screen_pad_key(unsigned pad);
uint32_t smk37_pad_color(unsigned pad, unsigned lit);
/* Pad LED (WS2812) frames, app/board/panel.c (device only; the simulator
 * has no LED chain). For the DIAG page, LED view (SeqAdv). Modes: FIX
 * (default) shifts one 0x00 byte with the LCD deselected before the frame,
 * so SPI1's data output is low when it is routed to the LEDs; OLD is the
 * M2 behaviour (886e37b); HIGH shifts 0xFF instead (forces the suspected
 * fault); GAP is HIGH followed by at least 300 us of low line (zero bytes)
 * before the frame. */
enum { SMK37_RGB_FIX, SMK37_RGB_OLD, SMK37_RGB_HIGH, SMK37_RGB_GAP, SMK37_RGB_MODES };
struct smk37_rgb_stats {
    uint32_t sent;          /* frames sent */
    uint32_t wait_lcd;      /* passes a due frame waited because the LCD DMA was busy */
    uint32_t wait_gap;      /* passes a due frame waited for the 300 us latch gap */
    uint32_t high;          /* frames where SPI1's last bit before the frame was 1 */
    uint32_t timeouts;      /* frames whose DMA wait timed out (resent) */
    uint32_t busy;          /* LCD DMA marked pending at frame start or end (expect 0) */
    uint32_t regs;          /* SPI1 CON/BAUD or IOMAP CON1 differed after the frame (expect 0) */
    uint32_t regs_which;    /* the last such change: 1 CON, 2 BAUD, 4 IOMAP */
    uint32_t lcd_recover;   /* LCD transfer timeouts (fm1_lcd_recover), all causes */
    uint32_t us, us_min, us_max;    /* frame DMA time in microseconds */
    uint32_t con, baud, iomap;      /* SPI1 CON, SPI1 BAUD, IOMAP CON1 read while shifting */
    uint32_t mode;
};
void smk37_rgb_stats_read(struct smk37_rgb_stats *out);
void smk37_rgb_mode(unsigned mode);
#endif
