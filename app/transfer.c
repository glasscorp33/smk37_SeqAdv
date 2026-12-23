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
 * Installer sample check (M2). After an update the browser installer
 * (sdk/Update.html.in, checkDeviceSamples -> FM1EnsureSamples in
 * sdk/Samples.js) opens the project-library protocol (F0 7D 'F' 'M' 02,
 * sdk/WebUpdate.js class Library): command 0 (library info), 21 and 22
 * (optional extensions), then 11 (sample bank status). Unanswered, it
 * reports "samples are not ready". SeqAdv has no samples, so this file
 * answers just enough for the check to pass:
 *   0  -> a 16-slot, 4064-byte library (the stock layout the page accepts);
 *   11 -> status 2 "ready" with an empty bank (512-byte header size) in the
 *         466,944-byte region the page expects;
 *   6  -> OK (end of a transfer session);
 *   anything else (21, 22, reads, writes, saves, names, sample writes)
 *         -> error 71 "invalid", so nothing is ever read from or written to
 *         Flash. The page treats 71 on 21/22 as "not supported".
 * The project library and sample pages of the installer therefore show
 * errors if used; that is expected for this firmware.
 *
 * This unit stays native (-fno-lto in sdk/Build.ps1): the strong
 * fm1_app_sysex below must replace the library's weak default, which
 * sdk/Build.ps1 checks after linking. */
#include "fm1.h"
#include "instrument.h"
#include <string.h>

enum { REQUEST_MAX = 64, REPLY_MAX = 48, STATUS_INVALID = 71 };
/* One request at a time, from fm1_app_sysex to groove_transfer_poll (both
 * on the control task; the hook only copies, as fm1.h asks). */
static uint8_t request[REQUEST_MAX], reply[REPLY_MAX];
static volatile unsigned request_length;
static unsigned request_source, reply_length, reply_port, reply_pending;
static uint32_t reply_started;

/* SeqAdv editor protocol (F0 7D 'S' 'Q'), app/seqadv_remote.inc in screen.c.
 * docs/seqadv/M3-editor-protocol.md. Independent of the sample check below. */
void seqadv_remote_receive(const uint8_t *m, size_t n, unsigned port);
void seqadv_remote_poll(void);

void fm1_app_sysex(const uint8_t *m, size_t n)
{
    if (m && n >= 9 && m[1] == 0x7d && m[2] == 'S' && m[3] == 'Q') {
        seqadv_remote_receive(m, n, fm1_midi_input_source());
        return;
    }
    if (!m || n < 10 || n > REQUEST_MAX || request_length || m[1] != 0x7d || m[2] != 'F' || m[3] != 'M' || m[4] != 2)
        return;
    request_source = fm1_midi_input_source();
    memcpy(request, m, n);
    request_length = (unsigned)n;
    fm1_control_request();
}
void groove_transfer_init(void) { request_length = 0; reply_pending = 0; }

static void put32(uint8_t *p, uint32_t value)
{ for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(value >> (i * 8U)); }

void groove_transfer_poll(void)
{
    seqadv_remote_poll();
    uint32_t now = fm1_millis();
    if (reply_pending) {
        int r = fm1_midi_send_port(reply_port, reply, reply_length);
        if (r != -2 || now - reply_started > 2000U) reply_pending = 0;
        return;
    }
    unsigned n = request_length;
    if (!n) return;
    const uint8_t *m = request;
    unsigned sum = 0, ok = m[n - 1] == 0xf7 && m[5] < 64;
    for (unsigned i = 1; i + 1 < n; ++i) { ok &= m[i] < 128; sum += m[i]; }
    if (!ok || (sum & 127U)) { request_length = 0; return; }
    /* Payload length: the packed 7-bit bytes between the token and the checksum. */
    unsigned packed = n - 10, payload = packed * 7U / 8U, command = m[5];
    uint8_t out[16] = {STATUS_INVALID};
    unsigned count = 1;
    if (command == 0 && !payload) {
        out[0] = 0; out[1] = 4; out[2] = 16; out[3] = 0;            /* version 4, 16 slots, slot 0 */
        out[4] = 4064 & 255; out[5] = 4064 >> 8;                      /* stock project size */
        count = 15;                                                   /* clock mode 0, 8 source types 0 */
    } else if (command == 11 && !payload) {
        out[0] = 0; out[1] = 2; put32(out + 2, 512); put32(out + 6, GROOVE_SAMPLE_BYTES);
        count = 10;
    } else if (command == 6 && !payload) out[0] = 0;
    /* Reply: same header and token, command | 64, data packed LSB first into
     * 7-bit bytes, checksum, F7. */
    memcpy(reply, m, 8);
    reply[5] = (uint8_t)(command | 64U);
    unsigned at = 8, value = 0, bits = 0;
    for (unsigned i = 0; i < count; ++i) {
        value |= (unsigned)out[i] << bits; bits += 8;
        while (bits >= 7) { reply[at++] = value & 127U; value >>= 7; bits -= 7; }
    }
    if (bits) reply[at++] = value & 127U;
    sum = 0;
    for (unsigned i = 1; i < at; ++i) sum += reply[i];
    reply[at++] = (uint8_t)((0U - sum) & 127U);
    reply[at++] = 0xf7;
    reply_length = at; reply_port = request_source; reply_started = now;
    request_length = 0;
    reply_pending = fm1_midi_send_port(reply_port, reply, reply_length) == -2;
}
