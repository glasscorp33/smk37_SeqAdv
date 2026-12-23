# SeqAdv M3: the complete sequencer

Branch `m3-sequencer`, from `m2-tracks`. This replaces the M2 control tables.
Status: design, 2026-12-23. Timing rules of M1 and M1.5 are unchanged.

## 1. One rule for every button

> **Tap** a button to go there or switch it on/off.
> **Hold** it, and the pads, keys and knobs become its options. The screen shows them.

Only copying a sequence or saving into another project needs a third control
(SHIFT). SHIFT (KNOB BANK held) is the same rule: it
shows the global knobs. A tap is a release within 250 ms with nothing else
touched, so a tap acts on release; PLAY, REC and pads that play act on press.

| Button | Tap | Hold |
|---|---|---|
| PARA | Home: knobs, track pads. Again: all tracks | pads: select track 1-16. Keys 1-16: MIDI channel |
| SEQ | Step editing. Again: piano roll / sound grid | pads: sequence 1-16 (two pads together: chain) |
| PATCH | Pads play the track's sounds. Again: 16 levels | drum track, pads: mute sounds 1-16 |
| ARP | Arpeggiator on/off | keys: printed functions and RATE; knobs: mode, rate, octave, gate |
| NOTE REPEAT | Repeat stays on/off | Repeat while held; RATE keys or K1: rate. On the track pads: pads 1-8 loop the last steps, pad 16 fill |
| SCALE | Scale on/off | keys: transpose; pads: scale |
| CHORD | Chord on/off | pads: chord type |
| FX | **Undo**, again: redo | **Erase**: + pad or key removes that note (while playing: as it passes), + knob removes its movement, + step pad clears the step |
| GLOBE | Menu | pads: open project 1-16 |
| KNOB BANK | Next knob bank | SHIFT |
| FADER BANK | Tracks 1-8 / 9-16 | - |
| SEQ PLAY | Play / stop | - |
| SEQ REC | Record on/off, also while playing | - |
| < > | Previous / next track; step page; menu item | - |
| OCTAVE | Keyboard octave; drum pads: 16 sounds down / up | - |

SHIFT + knob, on every screen: K1 tempo, K2 swing, K3 track length, K4 step
rate, K5 new-note length, K6 timing correct, K7 its strength, K8 transpose.
SHIFT + key: the printed function. SHIFT + REC: save. SHIFT + PLAY: panic
(all notes off, controllers reset). SHIFT + GLOBE: diagnostics.
BT stays with M-VAVE's library.

## 2. Steps

- Tap a pad: step on/off (on release). Hold it: nothing toggles, and the
  screen shows that step. Turn a knob, move a fader or play keys to change it.
- Knob pages in step mode, changed with KNOB BANK: STEP first (K1 note,
  K2 velocity, K3 length, K4 nudge, K5 chance, K6 condition, K7 ratchet),
  then the track's four banks. On a track bank, step + knob is a control lock.
- With no pad held, the STEP page edits the step touched last.
- Drum tracks: the pads show one sound. A key, or a pad in PATCH mode, picks it.
- REC on while stopped: keys fill the current step and move on when released.

## 3. Recording

Overdub. Notes, knobs, faders, pitch and mod wheels are recorded into the
playing sequence. A control is written only while it moves. One pass from REC
on to REC off is one undo entry. Notes keep their timing as nudge.
Timing correct: off, 1/8, 1/8T, 1/16, 1/16T, 1/32. Count-in: menu (off, 1 bar), shown
on screen and pads.

## 4. Wheels, pedal, pressure

- Pitch: 14-bit pitch bend on the selected track; it always returns to centre on
  the track it started on. Mod: CC 1. Pedal: CC 64, released on track change.
- Pad pressure: velocity of note repeat; optional channel pressure (menu).
- T-8 tracks get no controllers.
- Key and pad velocity: SOFT, LINEAR, HARD, FIXED (with value). Pad sensitivity
  1-4 as measured for KoalaPad.

## 5. Sequences and songs

Linked (default) or Free, change NOW / BAR / END. The current pad is solid,
the queued one blinks, and the header counts the beats left. Copy: hold SEQ, then
SHIFT + pad copies the current sequence there. Song: edited from the menu.

## 6. Saving

- The work in progress is written to a hidden slot 3 s after playback stops,
  if something changed, and comes back at power-on.
- SHIFT + REC saves to the current project slot. Never while playing: the request
  waits for stop and the screen says so.
- 15 visible projects plus the work slot. Layout and power-cut safety:
  `app/seqadv_store.h`. Offsets 0x44000-0x45FFF (calibration) are refused.

## 7. Screens

- Fixed header, large: transport, tempo, sequence, bar.beat, mode name.
- Body text at scale 2 wherever it is a value; scale 1 only for captions.
- One view at a time; its 2 x 8 blocks mirror the pads.
- Turning any control shows its name and value large for 1 s.
- Holding a button shows its options at once; that replaces the footer hints.
- State never depends on colour alone (outline, bar or word as well).

## 8. Checks before each push

Host tests plain and with sanitizers, simulator scenarios through the real
panel events, a look at every changed screen, then CI: image <= 453,800 bytes,
heap >= 49,152, update symbols linked.
