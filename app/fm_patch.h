/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
#ifndef FM1_FM_PATCH_H
#define FM1_FM_PATCH_H
#include "engine.h"
enum { FM1_FM_PROGRAMS = 128, FM1_FM_FACTORY_PROGRAMS = 16 };
/* Expanded DX7 voices; MIDI programs 0..127, panel positions 1..128.
 * Called by the instrument library (app/fm_library.c). */
FM1_DSP_CODE void groove_fm_program(uint8_t patch[156], unsigned program);
void groove_fm_library_init(void);
/* Simulator only (web/engine/fm_factory.c): built-in DX7 bank. */
FM1_DSP_CODE void groove_fm_factory(uint8_t patch[156], unsigned program);
FM1_DSP_CODE void groove_fm_unpack(uint8_t patch[156], const uint8_t vmem[128]);
#endif
