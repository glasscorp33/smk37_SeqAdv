/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception
 * Physical controls of the Pro/Elite panel, SeqAdv dedicated firmware.
 * The scanner (app/board/scan.c) reports every key, pad, button, encoder,
 * pedal and fader as an event; all of them go to SeqAdv (seqadv_ui.inc).
 * The stock instrument receives no panel input, so it never plays. */
#include "smk37_controls.h"
#include <string.h>

void seqadv_event(unsigned kind, unsigned id, int value);
void seqadv_panic(void);
uint32_t seqadv_pad_color(unsigned pad);

void smk37_controls_reset(void) {}
void smk37_control_event(unsigned kind, unsigned id, int value) { seqadv_event(kind, id, value); }
/* fm1_controls_read: SeqAdv works from the events above, not from this. */
void smk37_controls_snapshot(struct fm1_controls *out) { memset(out, 0, sizeof *out); }
/* The scanner's event queue overflowed; releases may have been lost. */
void smk37_controls_panic(void) { seqadv_panic(); }
/* Panel LEDs and pad colours (app/board/panel.c). */
unsigned smk37_fader_bank(void) { return 0; }
unsigned smk37_pad_steps(void) { return 0; }
unsigned smk37_pad_focus(void) { return 0; }
unsigned smk37_screen_pad_key(unsigned pad) { (void)pad; return 255; }
uint32_t smk37_pad_color(unsigned pad, unsigned lit) { (void)lit; return seqadv_pad_color(pad); }
