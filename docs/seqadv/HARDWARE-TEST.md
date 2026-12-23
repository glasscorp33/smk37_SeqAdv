# Hardware test, first run of the complete sequencer

What the simulator cannot show. About 20 minutes. Stop at the first thing that looks
wrong and note it; a photo helps.

Before: keep the full M-Harbour backup. The first save overwrites M-VAVE's own projects
and samples in the unit.

| # | Do | Expect |
|---|---|---|
| 1 | Install, power on | Home screen, PARA lit |
| 2 | Tap SEQ, PATCH, PARA, ARP, SCALE, CHORD, FX, GLOBE | The light of each follows the screen |
| 3 | S-1 connected: SEQ, tap pads 1 5 9 13, SEQ PLAY | Four notes per bar |
| 4 | SHIFT + GLOBE while it plays, 2 minutes, press everything | PEAK US stays near its old value (656 on 28 November), OVER 1MS 0, LOST 0 |
| 5 | Pitch and mod wheel on the S-1 | Bends, returns exactly to centre; nothing sent while untouched |
| 6 | Hit the pads hard without touching the faders | No fader value moves on the screen |
| 7 | SEQ REC, SEQ PLAY, play one bar after the count-in | It loops as played; FX removes it |
| 8 | Stop, wait 10 seconds, power off and on | The work is back |
| 9 | Play keys while it saves (right after SHIFT + SEQ REC) | No hanging note |
| 10 | T-8 on track 3: lowest keys | Bass drum on the lowest key, names on screen match the sounds |
| 11 | P-6 on track 5, PATCH | Pad labels A1, A2 ... match the P-6 samples |
| 12 | Editor in Chrome: Connect, change a label, Send | Label changes, the sequence is still there |
| 13 | Editor, Sequences: draw 30 notes or more, Send, Reload from SMK | The same notes come back (long messages are only tested in the simulator) |
| 14 | M-Harbour: download mode | Still works |
