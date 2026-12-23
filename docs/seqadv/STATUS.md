# SeqAdv status, 2026-12-23

The complete sequencer is on branch `m3-sequencer`, commit 114f020, CI run 51421172859
(all jobs green), Build ID a64d8e4cdfe51694..., image 438,908 of 453,800 bytes, heap
152,044 bytes. **Tested in the simulator and on a PC only; not yet on the SMK.**

This replaces the control tables and milestone list of the spec (v0.5) and the M2 design.
Pad colour fault of M2: fixed and confirmed on hardware on 2026-12-23 (build caa74652...).

| Area | State |
|---|---|
| Live recording, timing correct, count-in, undo per take, erase | done |
| Steps, locks, chance, conditions, ratchets, nudge, piano roll, drum grid | done |
| Drum lanes, lane mutes, note repeat, 16 velocity levels, P-6 sound banks | done |
| Arpeggiator, chords, scales, transpose, loops, fill | done |
| 16 sequences, Linked/Free, chains, scenes, song | done |
| Saving: work in progress, 15 projects, delete | done |
| Wheels, pedal, pressure, velocity curves, pad sensitivity, key lock | done |
| External clock USB / Bluetooth, clock out per port | done |
| Browser editor: instruments, sequences, backup | done |

Not done or limited: 16 levels by pitch; NRPN and other control types (CC only); chains of
Free mode are not stored; editor does not draw knob movements; external Continue starts
from the top; no solo or mute snapshots; one undo level (with redo). FM-1 template uses
generic CC numbers.

Tests: engine 1.07 M checks, arp/chord 13.5 M, storage 1.0 M with 365 random and 3650
systematic power cuts, 178 panel scenarios, 79 editor checks, 10 M random actions with
memory checking. Two independent reviews (42 findings, all handled).

Guide: `USER-GUIDE.md`. First hardware test: `HARDWARE-TEST.md`.
