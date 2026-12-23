# SeqAdv editor protocol v1 (SysEx over USB MIDI)

Frame: `F0 7D 53 51 01 <cmd> <token> <data, 7-bit packed> <check> F7`.
`53 51` = "SQ". Token 0..127 is echoed. Data: 8-bit bytes packed LSB first into
7-bit bytes (as `FM` frames in app/transfer.c). Check: the sum of all bytes after
F0 up to and including check is 0 mod 128. To the device: at most 512 data bytes
per frame. From the device: at most 96 data bytes (128-byte transport limit).
A reply has cmd | 0x40 and starts with a status byte: 0 ok, 1 invalid, 2 busy
(sequencer running and the command needs it stopped), 3 no room, 4 sequence error.
The device never sends anything unasked. All numbers little endian.

| Cmd | Name | Data -> reply after status |
|---|---|---|
| 1 | HELLO | - -> version 1, tracks, sequences, steps, controls (36), project block size u16, running, slot, free events u16, revision u32 |
| 2 | READ | object, index a, index b, offset u32 -> total u32, bytes |
| 3 | WRITE | object, a, b, total u32, offset u32, bytes -> next offset u32. Offsets are sequential; offset 0 starts anew |

Objects:
1. INSTRUMENT (a = track), fixed size: name[13], channel, ports, flags, colour,
   pad_base, template id, then 36 x {label[8], cc, value}. Written as a whole when the
   last byte has arrived, also while playing. Sequences are not touched.
2. PATTERN (a = track, b = sequence): length, rate, event count u16, events x 7 bytes
   {step, note, velocity, gate, timing, cond, 0}, as in app/seqadv_seq.h. Writing is
   one undo entry. A pattern that is not complete within 3 s is undone.
3. PROJECT: the stored stream (struct sq_project, then "Project stream v1").
   Read: any time while nothing is edited. Write: only stopped; the current work is
   saved to the work slot first, and an incomplete or invalid write brings it back.
