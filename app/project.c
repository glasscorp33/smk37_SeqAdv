/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* SeqAdv dedicated firmware: no stock project, settings or sample storage.
 *
 * The instrument library still calls these entry points (undefined symbols
 * of sdk/lib/libfm1_engine.a). Nothing here reads or writes Flash: the
 * library keeps its power-on defaults, as on a unit that has never saved a
 * project, and the stock projects, settings and samples stored in the user
 * partition are left untouched (the stock firmware finds them again). */
#include "instrument.h"
#include <string.h>

/* The library's edit tracking (groove_edit_poll, every control pass) and
 * its edit/undo helpers capture the working project into this buffer. */
static struct groove_project scratch;
struct groove_project *groove_project_scratch(void) { return &scratch; }

static unsigned radio_pending;
void groove_project_init(void) { radio_pending = 2; }
void groove_project_metadata(const struct groove_project *p) { (void)p; }
void groove_project_name(char name[13]) { memcpy(name, "SEQADV      ", 13); }
/* Bluetooth as the stock firmware configures a unit without saved settings:
 * music and BLE MIDI enabled, BLE Peripheral. Retried until accepted. */
void groove_project_poll(void)
{
    if (radio_pending == 2 && !fm1_bluetooth_configure(FM1_BT_AUDIO | FM1_BT_MIDI)) radio_pending = 1;
    if (radio_pending == 1) {
        int r = fm1_ble_set_role(FM1_BLE_PERIPHERAL);
        if (!r || (r != -2 && r != -3)) radio_pending = 0;
    }
}
/* No sample bank is bound: the sampler stays empty, as on a new unit. */
void groove_samples_init(void) {}
void groove_samples_poll(void) {}
