/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* DX7 voices for the instrument library, SeqAdv dedicated firmware.
 *
 * The library asks for a voice whenever it creates a DX7 part (power-on
 * defaults included), also from the audio interrupt. The device makes no
 * sound in this firmware (no panel or MIDI input reaches the instrument),
 * so it gets one valid voice for every program: the standard DX7 INIT
 * VOICE. No user DX7 banks are read from Flash. The browser simulator plays
 * SeqAdv through its instrument and keeps the 32-voice factory bank
 * (web/engine/fm_factory.c). */
#include "fm_patch.h"

void groove_fm_library_init(void) {}

#ifdef FM1_OPEN_WEB
FM1_DSP_CODE void groove_fm_program(uint8_t p[156], unsigned program) { groove_fm_factory(p, program); }
#else
/* Expanded (VCED) layout: six operators of 21 bytes, operator 6 first, then
 * the 19 global parameters, the name and the operator on/off mask (63). */
static const uint8_t init_operator[21] FM1_DSP_DATA = {
    99, 99, 99, 99, 99, 99, 99, 0,      /* EG rates 1-4, levels 1-4 */
    39, 0, 0, 0, 0, 0, 0, 0,            /* break point C3, depths, curves, rate scaling, AMS, KVS */
    0, 0, 1, 0, 7 };                    /* output level, ratio mode, coarse 1, fine 0, detune 0 */
static const uint8_t init_global[30] FM1_DSP_DATA = {
    99, 99, 99, 99, 50, 50, 50, 50,     /* pitch EG */
    0, 0, 1,                            /* algorithm 1, feedback 0, oscillator key sync */
    35, 0, 0, 0, 1, 0, 3,               /* LFO speed, delay, PMD, AMD, sync, triangle, PMS */
    24,                                 /* transpose C3 */
    'I', 'N', 'I', 'T', ' ', 'V', 'O', 'I', 'C', 'E', 63 };
/* Audio interrupt too: SRAM only, no library calls. */
FM1_DSP_CODE void groove_fm_program(uint8_t p[156], unsigned program)
{
    (void)program;
    for (unsigned op = 0; op < 6; ++op)
        for (unsigned i = 0; i < 21; ++i) p[op * 21 + i] = init_operator[i];
    p[5 * 21 + 16] = 99;                /* operator 1 (offset 105) output level */
    for (unsigned i = 0; i < 30; ++i) p[126 + i] = init_global[i];
}
#endif
