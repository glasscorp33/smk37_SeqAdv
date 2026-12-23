# SeqAdv user guide

SeqAdv turns the SMK-37 Elite into a 16-track MIDI sequencer.

## The one rule

**Tap** a button to go somewhere or switch something on or off.
**Hold** it, and the pads, keys and knobs become its options. The screen shows them.
Press the same screen button again for its second view.

| Button | Tap | Hold |
|---|---|---|
| **PARA** | Home: knobs + track pads. Again: all tracks | pad 1-16: select a track · key 1-16: MIDI channel |
| **SEQ** | Steps. Again: piano roll (drums: grid of sounds) | pad: sequence 1-16 · two pads together: chain · SHIFT + pad: copy |
| **PATCH** | Pads play sounds. Again: 16 levels of one sound | drum tracks: pad mutes one sound |
| **FX** | **Undo**. Again: redo | **Erase**: touch a pad, key or knob |
| **ARP** | Arpeggiator on/off | printed key functions, K1-K5 |
| **NOTE REPEAT** | Stays on/off | repeats while held; RATE keys set the speed. At home: pads 1-8 loop, pad 16 is a fill |
| **SCALE** | Scale on/off | key: transpose (C4 = none) · pad: scale · K1: root |
| **CHORD** | Chord on/off | pad: chord type |
| **GLOBE** | Menu | pad: open a project · SHIFT + pad: save there |
| **KNOB BANK** | Next knob bank | SHIFT |
| **FADER BANK** | Tracks 1-8 / 9-16 | |
| **SEQ PLAY** | Play / stop | with SHIFT: panic, all notes off |
| **SEQ REC** | Record on/off | with SHIFT: save |

**SHIFT + knobs**, on every screen: tempo, swing, length, step rate, note length,
timing correct, its strength, transpose. SHIFT + a key does what is printed above it.

## Make a beat (T-8)

1. At home, tap pad 3 (T-8 DRUMS), then SEQ.
2. Press a key to choose a sound (the lowest key is the bass drum), then tap the
   pads: 16 pads = 16 steps.
3. SEQ PLAY. Tap SEQ again to see all sounds at once.

## Record a line (S-1)

1. PARA, pad 1. Then SEQ REC, SEQ PLAY. One bar is counted in.
2. Play. Knobs, faders, pitch and mod wheels are recorded too.
3. SEQ REC again to stop recording. Did not like it? Tap FX.
4. One wrong note: hold FX and that key while it plays.

Notes snap to 1/16. SHIFT + K6 changes that, SHIFT + K7 says how strongly.

## Change a step

Hold its pad and turn a knob: note, velocity, length, nudge, chance, condition,
ratchet. Keys played while holding it replace its notes.
Tap KNOB BANK for the track's own knobs: now hold a step and turn CUTOFF, and only
that step gets it (yellow). Hold FX and turn the knob to remove it.
Hold FX and turn a step knob (velocity, length...) to set it back to normal.

## Play live

- Home, bottom pads: mute tracks. Menu MUTES: at once, or on the next step, beat or bar.
- Hold SEQ + pad: the next sequence, at the end of this one (menu SEQ CHANGE).
- Hold SCALE + key: transpose everything except drums.
- Hold NOTE REPEAT + top pad: loop the last steps. Let go: the music is where it should be.

## Song

GLOBE, last menu line, turn K2. Tap pads to write the order of sequences. K3: repeats.
K4 left: delete. K5: loop. K6 right: song on. (Also: hold SEQ, K3.)

## Saving

Your work is stored by itself a few seconds after you stop and stop touching the panel,
and is there again at power-on. SHIFT + SEQ REC keeps it as a project; hold GLOBE to
open one of 15. If your current work is not in a project yet, the screen says NOT SAVED:
press the pad again to open anyway. To delete a project: hold GLOBE,
choose it with K2, tap its pad. Nothing is ever written while the sequencer plays.

**The first save overwrites M-VAVE's own projects and samples** in the unit's memory.
Your full backup made with M-Harbour brings them back if you return to that firmware.

## Tracks as delivered

1 S-1 #1 (ch 1) · 2 S-1 #2 (ch 2) · 3 T-8 DRUMS (ch 10) · 4 T-8 BASS (ch 3) ·
5 P-6 PADS (ch 11) · 6 P-6 GRAN (ch 4) · 7 FM-1 (ch 5) · 8 SPARE (ch 6).
Set the same channels on the units, or hold PARA and press a key (CHN 1-16).
Names, knob labels and CC numbers: the browser editor.

## Following another clock

Menu CLOCK IN: USB or BLUETOOTH. SEQ PLAY then waits for that clock.

## The browser editor

`web/editor/index.html` (or the smk37-editor download of a GitHub build). Open it in
Chrome or Edge with the SMK on USB, press Connect and allow MIDI.

- **Instruments**: name, channel, output, knob and fader labels and CC numbers of each
  track, with templates. Sending an instrument never changes the sequences, so another
  synth can take over a track at any time.
- **Sequences**: piano roll or drum grid with the mouse.
- **Backup**: the whole project as a file on the computer, and back.
