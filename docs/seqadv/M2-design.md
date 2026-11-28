# SeqAdv M2: 16 tracks, pads, buttons, screens

Branch: `m2-tracks` (from `m2-dedicated`). Target: M-VAVE SMK-37 Elite.
Read with `docs/seqadv/M1-design.md` (section 2 rules 3 to 6 still hold) and
`docs/seqadv/M1.5-dedicated.md`. The approved screen mockup is
`docs/seqadv/m2-mockup.html`.

M2 turns the one-track M1 sequencer into 16 tracks with mutes, swing, per
track step resolution, a CC map for the knobs and faders, and the new
screens. Real-time recording is the next task: SEQ REC only arms (LED,
header dot) and every live note already passes through the hook
`sq_record()` in `app/seqadv_ui.inc`.

## 1. Files

| File | M2 |
|---|---|
| `app/seqadv_seq.h/.c` | Engine: 16 tracks, per-track length/channel/ports/rate/mute/drum flag/name/colour/pad base, quantised mutes, swing, clock ports |
| `app/seqadv_ui.inc` | Rewritten: controls, SHIFT, key functions, CC map, pad colours, button LEDs, screens (band renderer), diagnostics |
| `app/screen.c` | `paint_flush` sends due MIDI (`sq_service`) before every band; comments |
| `app/smk37_controls.c/.h` | `smk37_fader_bank` = SeqAdv track bank; new `smk37_shift_led` |
| `app/board/panel.c` | Also lights the KNOB BANK LED (slot 0) while SHIFT is held, on change only |
| `app/transfer.c` | Answers the installer's post-update sample check (section 9) |
| `web/engine/Simulator.c`, `seqadv_sim.c`, `web/page/SeqAdvSound.js` | Pad labels, FADER BANK LED, CCs to Web MIDI, hint text |
| `tests/seqadv/test_seq.c`, `sim_smoke.js` | New engine tests; smoke test of the new UI and the installer answer |

`sdk/` and `app/synth/` are unchanged.

## 2. Controls (raw IDs as delivered to SeqAdv)

Buttons, verified on the Elite on 2026-11-28 (DIAG page, LAST line). The
simulator shows the Open firmware's names; they are in the last column.

| ID | Printed | Function | Simulator label |
|---|---|---|---|
| 0 | KNOB BANK | Tap (< 250 ms, nothing else touched): next knob bank (1-4). Held: SHIFT | SHIFT |
| 1 | FADER BANK | Track bank A (1-8) / B (9-16); the selected track moves to the same column | FADER BANK |
| 2 | < | Step page -1 (menu: previous item). SHIFT: previous track | HOME |
| 3 | > | Step page +1 (menu: next item). SHIFT: next track | SAVE |
| 4 | OCTAVE- | Keyboard octave -1 (down to -3) | OCT - |
| 5 | OCTAVE+ | Keyboard octave +1 (up to +3) | OCT + |
| 6 | ARP | Reserved (no action) | ARP |
| 7 | NOTE REPEAT | Reserved | PAD / STEP |
| 8 | SCALE | Reserved (SCALE held + key = transpose is M4) | SCL |
| 9 | CHORD | Reserved | ENV / LFO |
| 10 | GLOBE | Global menu on/off. SHIFT + GLOBE: diagnostics page on/off | MIX |
| 11 | BT | Not used by SeqAdv (see section 12) | BT |
| 12 | PATCH | PLAY pad mode on/off (pads play the selected track) | HOME / SRC |
| 13 | PARA | TRACK screen (knobs/faders). Held + keys 1-16: CHN 1-16 | EDIT |
| 14 | FX | Reserved | FX |
| 15 | SEQ | STEP mode (pads = 16 steps, STEPS screen); again: back to TRACK pads and screen | SEQ |
| 16 | SEQ PLAY | Play / stop | PLAY |
| 17 | SEQ REC | Record arm on/off (flag, LED, header dot; recording: next task) | REC |

Other controls:

| Control | IDs | Function |
|---|---|---|
| Encoders K1-K8 | encoder 0-7 (K1 = 0, verified in M1 for K1-K4; K5-K8 = 4-7 by the scanner's left-to-right order; the simulator labels them SELECT, PAGE, PRESET, MASTER) | TRACK screen: CC of knob 1-8 of the current knob bank. STEPS screen: K1 tempo, K2 length of the track, K3 gate and K4 velocity of the selected step. Menu: K1 choose item, K2 change. SHIFT + K1: swing |
| Faders F1-F4 | fader 0-3 | CC from the track's fader map, absolute, on every screen (no pickup). The position the scanner reports once at power-on is stored, not sent |
| Pitch / mod wheels, pedal, pad pressure | fader 4-5, pedal, pressure | Ignored (not in M2 scope) |
| Pads | 0-15 (top row 0-7, bottom row 8-15) | Section 4 |
| Keys | 0-36 (0 = lowest C, 36 = top C) | Play the selected track (key 0 = C3 at octave 0). SHIFT + key: section 3. PARA + key 0-15: CHN 1-16 |

### SHIFT

SHIFT is the KNOB BANK button held. It is active from the moment the button
goes down; on release, if it was down for less than 250 ms and no other
control was pressed or turned, it counts as a tap and selects the next knob
bank instead. The KNOB BANK LED is lit while the button is down. In the
simulator, right-click (or shift-click) SHIFT to latch it, click again to
release.

## 3. Key functions (SHIFT + key)

37 keys from C. Labels are printed above the keys, one per key (black keys
included), left to right; the second printed line is `CHN 1-16` on keys
0-15 and the scale roots on keys 24-35. Because keys 0-15 carry two
labels, the first line is SHIFT + key and the CHN line is **PARA held +
key** (chosen for M2: PARA is the track-parameter button). The scale-root
line belongs to SCALE (M4).

| Key | Note (oct 0) | First line (SHIFT + key) | M2 action | Second line |
|---|---|---|---|---|
| 0 | C3 | UP | - (arp, later) | CHN 1 (PARA + key) |
| 1 | C#3 | DOWN | - | CHN 2 |
| 2 | D3 | INCL | - | CHN 3 |
| 3 | D#3 | EXCL | - | CHN 4 |
| 4 | E3 | RAND | - | CHN 5 |
| 5 | F3 | ORDER | - | CHN 6 |
| 6 | F#3 | REPEAT | - | CHN 7 |
| 7 | G3 | OCT+ | - | CHN 8 |
| 8 | G#3 | LATCH | - | CHN 9 |
| 9 | A3 | GATE+ | Default gate of new steps up (3, 6, 12, 18, 24, 36, 48, 72, 96 ticks) | CHN 10 |
| 10 | A#3 | GATE- | Default gate down | CHN 11 |
| 11 | B3 | TAP | Tap tempo: average of the last 2-4 taps (a gap over 2 s starts again) | CHN 12 |
| 12 | C4 | SWING+ | Swing 50 -> 54 -> 58 -> 62 -> 66 -> 75 % | CHN 13 |
| 13 | C#4 | SWING- | Swing down | CHN 14 |
| 14 | D4 | TEMPO+ | +1 BPM; held: repeats after 0.4 s, every 60 ms | CHN 15 |
| 15 | D#4 | TEMPO- | -1 BPM; held repeats | CHN 16 |
| 16-23 | E4-B4 | PRE1-PRE8 | - (presets, later) | |
| 24 | C5 | RATE 1/4 | Selected track: 96 ticks per step | root C (M4) |
| 25 | C#5 | RATE 1/4T | 64 | C# |
| 26 | D5 | RATE 1/8 | 48 | D |
| 27 | D#5 | RATE 1/8T | 32 | D# |
| 28 | E5 | RATE 1/16 | 24 (default) | E |
| 29 | F5 | RATE 1/16T | 16 | F |
| 30 | F#5 | RATE 1/32 | 12 | F# |
| 31 | G5 | RATE 1/32T | 8 | G |
| 32-35 | G#5-B5 | | - | G#, A, A#, B |
| 36 | C6 | RESET | Stop, every track to step 0, all notes off (SeqAdv's own note-offs, then CC 123 on every track's channel, DIN and USB), page 1 | |

The key indices follow from 37 keys starting at C with one label per key
(24 labels UP..PRE8 fill keys 0-23; the RATE group starts at the next C,
key 24; RESET on the top C). If a label sits on a different key on the
panel, the DIAG page's `LAST KEY n` shows the index to correct the table.

## 4. Pads

| Pad mode | Entered with | Pad | Action |
|---|---|---|---|
| TRACK (home, at boot) | SEQ again / PATCH again | top row | select track (bank A: 1-8, B: 9-16) |
| | | bottom row | mute / unmute that track (lit = playing, dim = muted, blinking = change queued; a press while queued cancels it) |
| | menu PAD LAYOUT = 16 SEL+SH MUTE | any | select track 1-16; SHIFT + pad mutes track 1-16 |
| STEP | SEQ | pad | as M1: tap toggles the step (new steps take the last notes played and the default gate); hold + keys sets its notes (first key replaces, more keys add) |
| | | SHIFT + pad | select the step without toggling it (pad red). Keys then set its notes until another step is selected: each new chord replaces, keys held together add |
| PLAY | PATCH | pad | play a note on the selected track: bottom row = base + 0..7, top row = base + 8..15. Melodic base = C3 + octave; drum tracks from their pad base (36; P-6 PADS 48, the P-6's first sample pad) |
| | | SHIFT + pad | top row selects, bottom row mutes (TRACK layout) |

Steps beyond the track length are dark and ignore taps. In STEP and PLAY
mode the track is changed with SHIFT + < / > (or by going back to TRACK
pads); mutes are only on the TRACK pads (and SHIFT + pad in PLAY mode). This
keeps SHIFT + pad free for step selection in STEP mode.

Keys always follow the selected track (channel and ports at press time). A
key or pad held while the track changes ends on the track it started on.

Pad colours (only changes are sent, as before): track colour lit/dim,
white = playhead, red = selected step, `0x040404` = empty step, off =
beyond the length.

## 5. Button LEDs

`fm1_led_set` indices (0-13) are not the raw button IDs. `app/board/panel.c`
maps them to the scanner's LED slots, which are numbered like the raw
button IDs (`app/board/scan.c` `led_map` and `btnmap` are both left to
right; 19 slots = 18 buttons + a second SEQ PLAY LED):
`physical[14] = {4,5,14,8,9,9,13,10,12,3,6,15,16,17}`. The stock button
map (`git show m1-sequencer:app/smk37_controls.c`, `button_map`) is the same
table read the other way, which confirms it.

| fm1_led_set | LED of (raw ID) | M2 use |
|---|---|---|
| 0 | OCTAVE- (4) | off |
| 1 | OCTAVE+ (5) | off |
| 2 | FX (14) | off |
| 3 | SCALE (8) | off |
| 4, 5 | CHORD (9), shared | off |
| 6 | PARA (13) | lit on the TRACK screen |
| 7 | GLOBE (10) | lit on the menu screen |
| 8 | PATCH (12) | lit in PLAY pad mode |
| 9 | > (3) | off |
| 10 | ARP (6) | off |
| 11 | SEQ (15) | lit in STEP mode |
| 12 | SEQ PLAY (16) | lit while playing |
| 13 | SEQ REC (17) | lit while armed |
| - (panel.c, slot 1) | FADER BANK (1) | lit for track bank B (`smk37_fader_bank`) |
| - (panel.c, slot 0) | KNOB BANK (0) | lit while SHIFT is held (`smk37_shift_led`, new) |
| - | < (2), NOTE REPEAT (7), BT (11) | not driven (slot 7 stays off) |

SeqAdv keeps the last written state and calls `fm1_led_set` only for bits
that changed. In the simulator, `fm1_led_set` index 8 also lights the HOME
button (the page's own table maps raw 2 and raw 12 to index 8); KNOB BANK
has no LED there.

## 6. Screens

240 x 240, drawn with the stock two-pass band renderer kept in
`app/screen.c`: each frame, `sq_draw` runs once to compare widget
signatures and mark changed bands/columns, then `paint_flush` redraws
only the marked bands (16 rows each, only the marked column span), one
band per free LCD DMA, with `fm1_screen_submit`. A screen change marks
everything. `sq_service` (due MIDI) runs before every band.

Shared (TRACK, STEPS, menu): header (transport triangle/square, red REC
dot, BPM, bar.beat, `SW58%` when swing is on, `OCT+1` when shifted,
`SHIFT` while held, bank letter), 8 track chips of the bank (colour, number,
white underline = selected, outline = muted, blinking = queued, dot =
playing a note), track line (T number and name in the track colour, CH,
ports, rate, length, DRUM), footer with the pad mode and hints.

- **TRACK** (PARA, and at boot): knob bank number and name, 8 knob cells
  (label, value, bar), 4 fader rows.
- **STEPS** (SEQ): page, selected step (red, `KEYS SET NOTES` when chosen
  with SHIFT + pad), 8 x 2 step tiles mirroring the pads (number, first
  note or drum name, brightness = velocity, white frame = playhead, red =
  selected, dark = beyond length), 128-step overview with 8 page frames and
  the playhead, notes/velocity/gate of the selected step and the default
  gate for new steps, K1-K4 hint.
- **Menu** (GLOBE): MUTE QUANT (instant / next step / next beat / next bar),
  SWING, PAD LAYOUT (8 SEL+8 MUTE / 16 SEL+SH MUTE), CLOCK DIN, CLOCK USB
  (on/off; switching a port off while playing sends it Stop), and for the
  selected track PORTS (DIN+USB / DIN / USB / OFF) and TYPE
  (MELODIC / DRUM).
- **Diagnostics** (SHIFT + GLOBE, was SHIFT + pad 16): the M1 page,
  unchanged (lateness, phases, LOST/ERR/RT, LAST raw event). Turn K1 right
  for the LED view (section 15), left to come back.

Colours: dark panel, one colour per track (16-colour table from the
mockup), green play triangle, white playhead, red for record and selection.

## 7. Engine (`app/seqadv_seq.*`)

```c
enum { SEQ_STEPS = 128, SEQ_NOTES = 4, SEQ_TRACKS = 16, SEQ_NAME = 12 };
struct seq_track { struct seq_step step[128]; uint8_t length, channel, ports, rate,
                   flags /* MUTED, DRUM */, colour, pad_base; char name[13]; };
```

- Every API call takes the track index (`seq_step_set(track, step, ...)`).
- Each track has its own position and wraps at its own length; `rate` is
  ticks per step (96/64/48/32/24/16/12/8). Default length 16 at 1/16.
- Per tick: queued mutes due (their note-offs), note-offs due, clock
  (every 4th tick, to the clock ports), then note-ons. Start/Stop go to the
  clock ports (default DIN+USB).
- Mutes: muting sends the track's note-offs at once; while muted it keeps
  its position but plays nothing. Quantise: instant, or the next 1/16,
  beat or bar of the global grid (tick 0 = start). Asking for the current
  state cancels a queued change; stop applies queued changes.
- Swing: global setting 0-5 = 50/54/58/62/66/75 %, odd steps of 1/16
  tracks start 0/2/4/6/8/12 ticks late (1/8 tracks twice that, triplet,
  1/4 and 1/32 tracks straight). Each step fires once, even when swing
  changes during the step.
- One engine note per (channel, note) over all tracks: a retrigger from any
  track ends the old note first (a 16 x 128-bit table makes the common case
  one test). Voice tables are per track (8 each, oldest-to-end released
  when full). No stuck notes on stop, mute, length, rate, channel or port
  change (notes end on the channel and ports they started on).
- Defaults (`seq_init`): T1 "S-1 #1" ch 1, T2 "S-1 #2" ch 2, T3 "T-8 DRUMS"
  ch 10 drum, T4 "T-8 BASS" ch 3, T5 "P-6 PADS" ch 11 drum (pad base 48),
  T6 "P-6 GRAN" ch 4, T7 "FM-1" ch 5, T8 "SPARE" ch 6, T9-T16 "TRACK 09" ..
  "TRACK 16" on ch 7, 8, 9, 12, 13, 14, 15, 16. DIN+USB on all, colour =
  track number.

## 8. Knob and fader CC map

Per track in RAM (`sq_map[16][36]`, 10 bytes each: 8-character label, CC,
last value): 4 knob banks x 8 knobs, then 4 faders. Knob values start at
64, fader values at 0; encoders change the stored value (clamped 0-127)
and send it when it changes; faders send their position. CC goes to the
selected track's channel and ports.

Templates (filled at boot; an editor can change them later):

| Tracks | Template | Source |
|---|---|---|
| T1, T2 (S-1) | FILTER/ENV: CUTOFF 74, RESO 71, FLT ENV 24, FLT LFO 25, ATTACK 73, DECAY 75, SUSTAIN 30, RELEASE 72. OSC: RANGE 14, OSC LFO 13, PW 15, OSC LV1 19, OSC LV2 20, SUB 21, NOISE 23, FINE 76. LFO/FX: LFO RATE 3, LFO WAVE 12, LFO DPTH 17, PORTA 5, REV LVL 91, DLY LVL 92, REV TIME 89, DLY TIME 90. MORE: MOD 1, PAN 10, EXPR 11, CHORUS 93, NOISEMOD 78, FLT KYBD 26, SUB OCT 22, BEND 18. Faders: EXPR 11, PAN 10, REV LVL 91, DLY LVL 92 | Roland S-1 owner's manual v1.02, MIDI implementation (static.roland.com/manuals/s-1_manual_v102/eng/87294690.html). CC 19/20 are the two oscillator wave levels (their names are icons in the chart), hence OSC LV1/LV2. The S-1 lists no CC 7, so the first fader is Expression (11) |
| T6 (P-6 GRAN) | FILTER/ENV: CUTOFF 74, RESO 71, FLT ENV 24, LEVEL 7, ATTACK 73, DECAY 75, SUSTAIN 30, RELEASE 72. GRAIN: HEAD POS 19, HEAD SPD 20, GRAINS 21, SIZE 23, SPREAD 25, SHAPE 15, DETUNE 13, TIME JIT 68. TONE/FX: COARSE 76, FINE 18, LO-FI 17, PAN 10, AUTO PAN 9, SND DLY 85, SND REV 86, REVERSE 3. MORE: FLT TYPE 12, LVL JIT 14, TIME KF 16, CUT KF 26, VEL SENS 78, SAMPLE 88, REV TIME 89, DLY TIME 90. Faders: LEVEL 7, PAN 10, REV LVL 91, DLY LVL 92 | Roland P-6 manual, "Control change message" (static.roland.com/manuals/p-6/en-US/144786699145437451.html): received on the granular channel (default 4). Delay/reverb 89-92 are listed without a part |
| all others (T-8, P-6 PADS, FM-1, spare) | Generic, labels "CC nn": 74 71 73 72 75 76 77 78 / 1 11 5 84 92 94 95 70 / 16-23 / 102-109; faders 7 10 91 93 | The T-8 chart (manual v1.02) marks Control Change as not transmitted or recognized. The P-6 chart lists no CCs for the sample pads. No published chart was found for the M-VAVE FM-1's firmware |

## 9. Installer sample check

What the page does (read-only study of `sdk/Update.html.in`,
`sdk/WebUpdate.js`, `sdk/Samples.js`): after writing the firmware and the
restart check, `checkDeviceSamples(true)` opens the **project-library**
SysEx protocol (`F0 7D 'F' 'M' 02 cmd token packed checksum F7`, class
`Library`): command 0 must return a valid library info (else "this
firmware does not support the project library"), 21 and 22 are optional
(error 71 = not supported), then `FM1EnsureSamples` asks command 11 and
accepts only status 2 (ready, bank size >= 512 in a 466,944-byte region);
status 0 makes it write the factory sample bank, 3/4 are errors. M1.5
removed that protocol from `app/transfer.c`, so the page timed out and
said the samples were not ready.

`app/transfer.c` now answers only: 0 (stock layout: version 4, 16 slots,
4064 bytes), 11 (status 2, an empty 512-byte bank) and 6 (end session).
Everything else, including every read, write, save and sample write, gets
error 71, so nothing touches Flash. Replies are built on the control task
in `groove_transfer_poll` (which the library calls each pass, as for the
stock code) and sent with `fm1_midi_send_port` to the port the request came
from. The update path (library) and the symbol check are unaffected: the
update frames never reach `fm1_app_sysex`. Consequence: the installer's
"Projects & sounds" and sample pages connect but show errors when used.
The smoke test replays the page's exact frame format against the
simulator build.

## 10. Timing path

Unchanged from M1 (rule 4): deadlines in `scan_isr`, `fm1_control_request`
on a due tick, the 300 us repeat, due MIDI first in
`groove_screen_control` and again before each screen slice, screen output
only through `fm1_screen_submit`. New: the slice is one band (240 x 16
pixels, often only part of the width) instead of one 240 x 14 text row,
and while a DMA runs `paint_flush` stops, so one band is drawn per control
pass.

Redraw cost, **estimated** on the PC (native build of `screen.c` with a
timed `fm1_screen_submit` stub; absolute numbers mean nothing for the
device, ratios do): a full-width band of the busiest screens (STEPS with
every step on, TRACK) averages about 2-3x the cost of an M1 text row; while
playing most bands are partial (a step tile, a chip, the overview frame)
and cost about the same as an M1 row on average. M1.5 measured on the
device: late max 184 us at 233 BPM, 0 ticks over 1 ms. If M2's DIAG shows
`OVER 1MS` or a `DR` maximum that matters, halve `PAINT_ROWS` in
`app/screen.c` (16 -> 8) to halve the slice.

## 11. Size and RAM (estimates; CI measures)

Method: object sizes of the changed units compiled with clang for Thumb-2
at the Build.ps1 optimisation levels (-Oz for `screen.c`, `transfer.c`,
`smk37_controls.c`; -O2 + minsize for `seqadv_seq.c`), M1.5 vs M2, scaled
by 0.79 (the M1.5 ratio of CI figures to the same kind of estimate).

| | Thumb-2 objects | Estimate for the image |
|---|---|---|
| Code + constants | +13.2 KB (5.6 -> 18.8 KB) | about **+10 KB** (range +10 to +17 KB): image about **383 KB** of 453.8 KB (from 372,508 measured) |
| RAM (bss) | +20.1 KB (engine 16 tracks 14.8 KB, CC map 5.8 KB) | heap about **246 KB** (from 266,412 measured; minimum 49,152) |

## 12. Decisions and known gaps

- CHN is PARA held + key (keys 0-15 also carry the SHIFT functions).
- In STEP mode SHIFT + pad selects a step; tracks change with SHIFT + < / >,
  mutes need the TRACK pads (or SHIFT + pad in PLAY mode).
- PARA only switches the screen; SEQ toggles STEP pads together with the
  STEPS screen; PATCH toggles PLAY pads and leaves the STEPS screen.
- FADER BANK keeps the selected track's column (T3 <-> T11).
- Faders send on every screen (not only TRACK), absolute, no pickup; the
  power-on position is not sent. In the simulator the first move of each
  fader is taken as that position and not sent.
- Gate stays in ticks (1-96) whatever the track rate; on 1/4 tracks 96 =
  one step.
- BT (11): every panel event goes to SeqAdv only (`smk37_control_event`),
  the library never sees the button, so it does nothing, as in M1.5.
  Bluetooth itself is configured at start-up as in M1.5.
- Not done: real-time recording (hook only), drum lanes UI (M3; drum flag,
  pad base and drum note names only), transpose (M4), arp labels and
  PRE1-8, pitch/mod wheels, saving (M7), names/CC map editing (editor).
- DIN bandwidth: about 1,000 three-byte messages per second. Many tracks
  with chords on the same tick on DIN can fill the DIN queue (counted as
  ERR on the DIAG page). Put some tracks on USB only (menu PORTS) if that
  happens.
- Not tested here: anything on hardware; the firmware build (Windows CI);
  the LED slot behind each `fm1_led_set` index and the KNOB BANK LED;
  K5-K8 IDs; the key label positions; the installer flow against a real
  unit.

## 13. Tests run here

- `tests/seqadv/test_seq.c`, plain and ASan/UBSan: the M1 tests on track 1
  plus defaults, 16 tracks with different lengths/channels, all rates and a
  rate change mid-step, swing offsets for every setting and random swing
  changes, instant and quantised mutes (step/beat/bar, cancel, stop,
  switching to instant), shared channels, clock ports, and 12 randomised
  30,000-tick runs over 16 tracks with mutes, swing, rate, length, channel,
  port and step edits and restarts: no double note-on, no orphan note-off,
  nothing held after stop.
- Simulator (WASI SDK 27, `tools/Build-Web.ps1` flags, `-Werror`):
  `tests/seqadv/sim_smoke.js` (boot, LEDs, pad labels, STEP entry and
  playback, SHIFT + pad step selection, mutes, track select, keys finishing
  on their own track, knob CC, octave, menu, diagnostics, REC, PARA + CHN,
  RESET, installer answers). The full preview page was also built with the
  same script under PowerShell on Linux and clicked through in headless
  Chromium (pads, labels, LEDs, no page errors).
- Firmware sources syntax-checked with clang (`-Wall -Wextra`) for a 32-bit
  target.

## 14. Hardware test plan

Before: on the Cardputer (M-Harbour), BACKUP CURRENT (for example folder
"SeqAdv", name "M1.5"). Flash with the browser installer from the CI
`smk37-elite-installer` artifact.

1. **Installer.** After Install, the page should end with "firmware and
   samples ready" (no "samples are not ready").
2. **Boot.** The TRACK screen: header `120 BPM  1.1  A`, chips 1-8, "T1 S-1
   #1", knob cells CUTOFF ... RELEASE, faders. PARA LED lit. Pads: top row
   coloured (pad 1 brighter), bottom row lit.
3. **Step entry.** Press SEQ (SEQ LED on, STEPS screen). Tap pads 1, 5, 9,
   13. Press SEQ PLAY: the S-1 plays four C4 per bar; PLAY LED on; the white
   frame walks over the tiles.
4. **Notes with SHIFT.** Hold KNOB BANK, tap pad 3 (it turns red), let go,
   play E3 on the keys: step 3 plays E3. Hold pad 7 and press two keys:
   step 7 plays both.
5. **Second track.** Press SEQ (back to TRACK pads). Tap top pad 2 (T2,
   S-1 #2, channel 2), SEQ, enter a few steps, back with SEQ. Both S-1s play.
6. **Mutes.** Bottom pad 1: T1 stops at once (chip 1 outlined, pad dim).
   Again: it plays. GLOBE, turn K2 on MUTE QUANT to NEXT BAR, GLOBE: now a
   mute waits for the next bar (pad blinks).
7. **Swing and tempo.** Hold KNOB BANK + key 12 (C4, SWING+) twice: header
   `SW58%`, off-beats lag. KNOB BANK + TAP (B3) four times in time: the BPM
   follows. KNOB BANK + TEMPO+ held: BPM climbs.
8. **Rate.** KNOB BANK + key 26 (D5, RATE 1/8): the selected track plays at
   half speed. KNOB BANK + key 28 (E5, 1/16) back.
9. **Channel.** Hold PARA, press key 3 (D#3, printed CHN 4): the track line
   shows CH 04.
10. **Knobs.** On the TRACK screen with T1 selected, turn K1: the S-1's
    filter moves (CC 74). Tap KNOB BANK: bank 2 OSC. Move F1: expression.
11. **PLAY pads.** Select T3 (T-8 DRUMS), press PATCH (PATCH LED): bottom
    pads play the T-8 (pad 9 = BD 36, pad 11 = SD 38).
12. **RESET.** KNOB BANK + top C: everything stops, no hanging notes.
13. **LEDs.** FADER BANK lights in bank B; KNOB BANK lights while held;
    SEQ REC toggles its LED and the red dot in the header.
14. **Timing.** KNOB BANK + GLOBE: diagnostics. Play several tracks at 233
    BPM for a minute while switching screens (SEQ, PARA, GLOBE): compare
    with M1.5 (LATE AVG 42 us, LATE MAX 184 us, OVER 1MS 0, LOST 0, ERR 0). Write down
    `MAX RD` and `DR`.
15. **Update path.** From M-Harbour, ask for download mode once (soft key)
    and cancel: it must still work.

If something is on the wrong key or LED, the diagnostics page's last line
(`LAST BTN/KEY/ENC n`) gives the raw ID to report.

## 15. Pad LED frames (hardware fault of 2026-11-28)

**Fault.** On the Elite (build 886e37b) about every second pad change in
TRACK mode made all 16 pads bright primary colours (red, blue, white,
magenta, cyan, yellow) until the next change; in STEP mode while playing,
short all-blue flashes.

**Cause (from the code; to be confirmed on hardware).** Those colours are
the intended frame shifted by exactly one bit: each LED shows its
neighbour's last bit as its MSB. Worked out for the M2 colours: T1 selected
`0x5f2121` becomes `0xaf9090`, the dim column colours become `0x830603`
(red), `0x060682` (blue), `0x828505` (yellow), `0x068385` (cyan),
`0x868481` (white); STEP steps with notes on T1 (`0x2f1010`) become
`0x170888` (blue), empty steps stay dim. M1's colours (`0x040404`,
`0x002814`, `0x303030`) have even channel values, so the same shift only
dimmed them, which is why it was never seen. The extra bit comes from the
frame start in `smk37_rgb_service` (`app/board/panel.c`): SPI1 is shared
with the LCD and its data output keeps the level of the last bit it
shifted. When `IOMAP CON1` bit 4 routes SPI1 to the LED pin (PC10), a 1
left by the LCD (bit 0 of the last pixel byte, about every second time)
puts a short high pulse on the LED line. The 36 zero bytes in front of the
colours (about 30-50 us, depending on the SPI clock) are shorter than the
reset time of current WS2812B parts (up to 280 us), so the pulse is taken
as the first data bit. Ruled out from the code and the library: BAUD/CON
written while the SPI is busy (only after the LCD DMA is done, one task);
another task or interrupt touching SPI1, IOMAP CON1, PB7 or PC10 (the scan
and audio interrupts use SPI2, PORTA and the audio link; in
`libfm1_engine.a` the only IOMAP CON1 writers are the UART setup, called
from `fm1_io_start` at start, and no code loads SPI1's address); the
encoding (nibble table, GRB order, little-endian copy: checked bit by
bit). Clock changes in the library only happen at start (`clk_early_init`)
and around low-power sleep from the idle task, which cannot run while the
control task waits for the frame; a clock change would also make whole
runs of LEDs white or dark, not a clean one-bit shift.

**Fix.** Before routing SPI1 to the LEDs, one 0x00 byte is shifted with
the LCD deselected (`fm1_lcd_idle_byte` in `app/board/fm1_lcd_hw.h`; the
ST7789 ignores the clock while CS is high), so the line is low when the
LEDs see it. Cost: one byte at the LCD rate, about 1 us. Two frames are
also kept at least 300 us apart (WS2812 latch). The 200 ms resend
(2a9398f) is removed: each resend had the same chance of being shifted.

**LED view** (SHIFT + GLOBE, then K1 right; K2 changes MODE, which clears
the counters and resends the frame):

| Line | Meaning | Expected |
|---|---|---|
| `MODE` | FIX (default at boot), OLD (886e37b behaviour), HIGH (shifts 0xFF instead: forces the fault), GAP (HIGH, then at least 300 us of zero bytes before the frame) | FIX |
| `SENT` | frames sent | +1 per pad colour change |
| `WAIT LCD` | passes in which a due frame waited for the LCD DMA | grows while the screen redraws; harmless |
| `WAIT GAP` | passes in which a frame waited for the 300 us latch gap | small, often 0 |
| `LCD BIT1` | frames where SPI1's last bit before the frame was 1 (the frames the fault hits without the fix) | often about half of `SENT` (depends on the screen content) |
| `US a b-c` | frame DMA time in us: last, min-max | a few hundred us, min and max within a few %; the 36 leading zero bytes are 36/420 of it |
| `TIMEOUT`, `BUSY` | frame DMA timeouts; LCD DMA pending at frame start or end | 0, 0 |
| `REG CHG n WHAT w` | SPI1 CON/BAUD or IOMAP CON1 changed during the frame (w: 1 CON, 2 BAUD, 4 IOMAP) | 0 |
| `CON`, `BD`, `IOMAP` | SPI1 CON, SPI1 BAUD and IOMAP CON1 read while the frame shifts | write the values down (BD 8 if BAUD reads back; IOMAP has bit 4 set) |
| `LCD RECOVER` | LCD transfer timeouts, all causes | 0 |

**Hardware experiment** (TRACK pads, DIAG LED view open, transport
stopped; press top-row pads 1, 2, 3, ... 8 and back, 16 presses per mode):

1. MODE FIX: no scrambled frame. `LCD BIT1` still counts about half.
2. MODE OLD: scrambled frames again, about as many as `LCD BIT1` counts
   (each scrambled press should be one that raised `LCD BIT1`).
3. MODE HIGH: every press scrambled.
4. MODE GAP: no scrambled frame (the long low line resets the chain and
   swallows the forced pulse).

1-4 as expected confirm the cause and the fix. HIGH without scrambles
means SPI1's output does not keep its last level (then write down `US`,
`CON`, `IOMAP` and report). Scrambles in FIX but not in GAP mean the pulse
comes from the route switch itself: then the fix needs the long reset of
GAP mode. Scrambles in GAP too point away from the frame start (report `US`
min/max, `REG CHG`, `TIMEOUT`). Then repeat 1 with the STEP screen playing
at 233 BPM for a minute (no blue flashes) and check the timing page:
`LATE MAX` and `OVER 1MS` as before (section 14).
