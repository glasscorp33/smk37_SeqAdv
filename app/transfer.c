/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SeqAdv dedicated firmware: application SysEx.
 *
 * The stock file transfer protocol (F0 7D 'F' 'M' 02 ...: projects, presets,
 * DX7 banks and samples for the web editor), MMC transport and DX7 voice
 * dumps were handled here. They are removed: there is no project storage.
 *
 * Firmware update and download mode do not pass through this file. The
 * library handles them before it calls fm1_app_sysex (sdk/include/fm1.h:
 * "Firmware update messages are handled before this hook"). In
 * libfm1_engine.a, fm1_midi_input_sysex compares each complete frame with
 * its constant F0 22 24 35 7D F7 (the "soft key") and itself restarts into
 * the ROM download mode (platform_enter_mask_usb_update); only other frames
 * reach fm1_app_sysex. The browser installer's 00 59 frames and its
 * F0 22 24 35 7F F7 request are matched on the USB-MIDI packets in
 * connectivity_event_handle, which also answers with fm1_update_identity
 * and fm1_build_id. The stock fm1_app_sysex accepted only 7D, 7F (MMC) and
 * 43 (DX7) frames, so it never saw any of these either.
 * Details and evidence: docs/seqadv/M1.5-dedicated.md.
 *
 * This unit stays native (-fno-lto in sdk/Build.ps1): the strong
 * fm1_app_sysex below must replace the library's weak default, which
 * sdk/Build.ps1 checks after linking. */
#include "fm1.h"
#include "instrument.h"

void fm1_app_sysex(const uint8_t *message, size_t bytes) { (void)message; (void)bytes; }
void groove_transfer_init(void) {}
void groove_transfer_poll(void) {}
