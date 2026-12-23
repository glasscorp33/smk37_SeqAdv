/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SeqAdv dedicated firmware: the stock MIDI router is removed.
 *
 * These are the router entry points the closed instrument library calls
 * (undefined symbols of sdk/lib/libfm1_engine.a). None of them sends
 * anything: SeqAdv owns MIDI out (fm1_midi_send_port from the control task,
 * app/seqadv_ui.inc). The stock engine's notes and its MIDI clock, which M1
 * silenced only while SeqAdv was active, are now silent permanently.
 *
 * Incoming clock and transport (F8, FA, FB, FC) go to SeqAdv's follower
 * (seqadv_ui.inc, menu CLOCK IN); all other short messages are ignored, so a
 * host cannot start the stock transport or play the internal instrument.
 * Application SysEx is in transfer.c; firmware update and download-mode
 * messages never reach either file (see transfer.c).
 *
 * This unit stays native (-fno-lto in sdk/Build.ps1): fm1_app_midi_received
 * must replace the library's weak default. */
#include "instrument.h"

void groove_midi_init(void) {}
void groove_midi_clock_reset(void) {}
void groove_midi_poll(void) {}
void groove_midi_panic(void) {}
/* Called from the audio interrupt: SRAM, no calls. Mode 0 is LOCAL. */
FM1_AUDIO_CODE unsigned groove_midi_mode(unsigned track) { (void)track; return 0; }
FM1_AUDIO_CODE void groove_midi_note(unsigned track, unsigned note, unsigned velocity)
{ (void)track; (void)note; (void)velocity; }
FM1_AUDIO_CODE void groove_midi_arp_note(unsigned track, unsigned note, unsigned velocity)
{ (void)track; (void)note; (void)velocity; }
FM1_AUDIO_CODE void groove_midi_track_reset(unsigned track) { (void)track; }
FM1_AUDIO_CODE void groove_midi_transport(unsigned owner, uint8_t status) { (void)owner; (void)status; }
FM1_AUDIO_CODE void groove_midi_clock(unsigned owner, unsigned tempo) { (void)owner; (void)tempo; }
void seqadv_clock_in(unsigned source, unsigned status);
void fm1_app_midi_received(unsigned source, const uint8_t *message, size_t bytes)
{
    if (message && bytes == 1 && (message[0] == 0xf8 || message[0] == 0xfa || message[0] == 0xfb || message[0] == 0xfc))
        seqadv_clock_in(source, message[0]);
}
