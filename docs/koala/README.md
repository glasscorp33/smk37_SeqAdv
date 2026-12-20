# KoalaPad: SMK-37 Elite as a Koala Sampler controller

Branch `koala-pad` (from `m2-dedicated`, the M1.5 dedicated firmware). For
Michael's second SMK-37 Elite. No sequencer, no MIDI clock: a plain MIDI
controller for Koala Sampler on the iPad. Version 0.3 (0.1: first build).

0.2: pad order KOALA (default) matches Koala's 2 x 8 pad screen without
MIDI learn; the installer page's post-update sample check is answered
(transfer.c from `m2-tracks`).

0.3: pad sensitivity (K8, levels 1-4, lower hit thresholds in the panel
scanner) and velocity curves (K6: SOFT default, LINEAR, HARD, fixed 127 /
100 / 64). Light taps did not register at all with the stock thresholds
(tested 2026-12-20).

## Why the pads did not all work

Koala triggers pads **only from MIDI notes**; CCs can control many other
things in Koala but never a pad (Koala manual, Settings > MIDI). So the pads
must send notes, and each pad needs its own note on the channel Koala
listens to. KoalaPad sends exactly that: one note on and one note off per
hit, no pressure (aftertouch) stream, and the keyboard on another channel so
it can never trigger a pad.

## What each control sends

Output goes to USB, BLE and DIN at once (setup K7). Channels are as shown
on the device; defaults below.

| Control | Sends |
|---|---|
| Pads 1-16 | Note on/off, **channel 1**. Bank A: notes 36-51, B 52-67, C 68-83, D 84-99. Velocity through the K6 curve. Order: see K4. |
| `<` / `>` | Pad bank A-D (shifts the pad notes by 16), shown by the pad colour: A green, B blue, C orange, D purple. The pad sending the bank's first note is the brighter pad. With K5 = CC: the notes stay on bank A and `<` / `>` send CC 14 / 15 (127 down, 0 up) for Koala's bank buttons. |
| Keys | Note on/off, **channel 2**. Lowest key = C3 (48). OCTAVE- / OCTAVE+ shift by an octave (-3..+3); their LED shows the direction. |
| Knobs K1-K8 | CC 20-27 (knob bank 1), CC 102-109 (bank 2), channel 1. Absolute 0-127, starting at 64; SHIFT + knob = 8 steps per detent. SHIFT + K8 in setup switches to relative (64 +/- detents). |
| KNOB BANK | Tap: knob bank 1 / 2 (LED on = bank 2). Hold: SHIFT. |
| Faders F1-F4 | CC 16-19 (fader bank 1), CC 85-88 (bank 2), channel 1. Nothing is sent for the position read at power-on. |
| FADER BANK | Fader bank 1 / 2 (LED on = bank 2). |
| Pitch wheel / mod wheel | Pitch bend / CC 1 on the key channel. |
| SEQ PLAY | CC 110 |
| SEQ REC | CC 111 |
| SEQ | CC 112 |
| PATCH | CC 113 |
| PARA | CC 114 |
| FX | CC 115 |
| ARP | CC 116 |
| NOTE REPEAT | CC 117 |
| SCALE | CC 118 |
| CHORD | CC 119 |
| GLOBE | Setup page on / off |
| SHIFT + SEQ PLAY | Panic: note off for everything held, All Notes Off (CC 123) on both channels |
| BT | Left to the M-VAVE library |
| Pedal, pad pressure | Not sent in 0.1 |

Buttons send 127 when pressed and 0 when released, on the pad channel, and
their LED is lit while held. CC numbers come from the undefined /
general-purpose ranges, so nothing clashes with volume, sustain, bank select
or channel-mode messages.

## Setup page (GLOBE)

Each knob changes one setting. Settings are kept until power-off (not saved
in 0.1; the defaults match the Koala setup below).

| Knob | Setting | Default |
|---|---|---|
| K1 | Pad channel | 1 |
| K2 | Key channel | 2 |
| K3 | First pad note (SHIFT: 8 at a time) | 36 |
| K4 | Pad order: KOALA, TOP, BOTTOM (below) | KOALA |
| K5 | `<` / `>`: NOTES (pad banks) or CC 14/15 | NOTES |
| K6 | Velocity: SOFT, LINEAR, HARD, FIX 127, FIX 100, FIX 64 | SOFT |
| K7 | Output: ALL, USB, BLE, USB+BLE, DIN | ALL |
| K8 | Pad sensitivity 1 (stock) - 4 (lightest) | 2 |
| SHIFT + K8 | Knobs ABS / REL | ABS |

Pad sensitivity lowers the two thresholds of the panel scanner
(`app/board/scan.c`, 10-bit pad ADC): the level where a hit starts being
tracked (300 / 240 / 180 / 130) and the peak a fast hit must reach (512 /
400 / 300 / 220). Too low can double-trigger or fire a neighbouring pad.
Velocity: the scanner's curve is steep (a medium hit gives about 20-40);
SOFT is the square root (23 -> 54, 67 -> 92).

### Pad order (K4), bank A

KOALA follows Koala's own numbering (a 4 x 4 grid counted from its bottom
row, drawn as 2 rows of 8: grid rows 3 | 2 on top, 1 | 0 below):

| SMK pads | 1-4 | 5-8 |
|---|---|---|
| Top row | 48-51 | 44-47 |
| Bottom row | 40-43 | 36-39 |

TOP: top row 36-43, bottom row 44-51. BOTTOM: bottom row 36-43, top row
44-51. With MIDI learn the order does not matter.

## Koala settings

**Quick way: no learning, pads only.** Settings > MIDI:

- Use MIDI mapping: **off**
- MIDI channel: **1** (not ALL, so the keys on channel 2 do not hit pads)
- MIDI Note Offset: **36**
- Keyboard Mode MIDI Channel: **2** (keys play the selected pad as a keyboard)
- Enable MIDI velocity: on, if wanted

Hit pad 1 on the SMK: Koala's pad 1 of bank A must play. If the rows come
out wrong (Koala's pad numbering depends on its layout), change K4.

**Full way: MIDI learn.** Use MIDI mapping **on** (this replaces the note
offset), then Map MIDI: tap a Koala pad, hit the SMK pad; tap a Koala knob,
slider or button, move the SMK knob or press the button. With "Same pad
mapping for all banks" on, learn the 16 pads once, set K5 to CC and learn
Koala's bank buttons from `<` / `>`. The SMK screen shows the last pad note
and the last CC, useful while learning.

## Screen

Main page: pad channel and bank, the 16 pad notes, which pad is pad 1, key
channel and octave, knob and fader CCs, last pad (number, note, velocity),
last CC, output, and the last raw panel event (for checking a control).

## Changes outside the UI

- `app/koala_ui.inc` (new), included by `app/screen.c` instead of
  `app/seqadv_ui.inc`.
- `app/smk37_controls.c/.h`: FADER BANK and KNOB BANK LEDs.
- `app/board/panel.c`, `app/board/fm1_lcd_hw.h`: pad LED frame fix from
  `m2-tracks` (30c0d15): a 0x00 byte with the LCD deselected before the LED
  frame, and 300 us between frames. Without it about every second pad
  colour change showed shifted colours on M2.
- `app/board/scan.c`: the pad hit thresholds (300, 512) became variables
  set by `smk37_pad_sense(level)`; level 1 keeps the stock values.
- `app/transfer.c`: from `m2-tracks`, answers the installer's
  post-update library/sample check (status ready, empty bank) so the page
  finishes cleanly; every other library command gets an error, nothing
  touches Flash.
- Tests: `tests/koala/test_koala.c` (host, panel events in, MIDI out),
  `tests/koala/sim_smoke.js` (simulator). CI runs both.

## Later

Save the settings in flash, pad pressure as aftertouch (option), pedal,
names of Koala functions on the screen, Koala MIDI map file to import
(Koala's EXTRAS settings) so learning is not needed.
