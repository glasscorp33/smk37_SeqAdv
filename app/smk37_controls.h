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
unsigned smk37_knob_led(void);       /* KNOB BANK LED (panel.c slot 0) */
/* Pad hit sensitivity 1 (stock) .. 4 (lightest), app/board/scan.c. */
void smk37_pad_sense(unsigned level);
unsigned smk37_pad_steps(void);
unsigned smk37_pad_focus(void);
unsigned smk37_screen_pad_key(unsigned pad);
uint32_t smk37_pad_color(unsigned pad, unsigned lit);
#endif
