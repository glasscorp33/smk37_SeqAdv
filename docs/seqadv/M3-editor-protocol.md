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

## Details (as implemented: app/seqadv_remote.inc, web/editor/index.html)

Frames
- Unused bits after the last data byte are 0. The reply's cmd byte is `cmd | 0x40`
  kept to 7 bits. A damaged frame (check, F7, version byte, padding, length) gets
  no answer. An error reply is the status byte alone.
- One request at a time: the editor waits for the reply. A frame that arrives
  while one is being handled is dropped. A WRITE part holds 1..501 object bytes
  (512 data bytes minus the 11 byte header); a READ part holds up to 91.
- The editor repeats an unanswered request unchanged (same token). The device
  answers a repeat of the last successful WRITE (within 8 s) or READ (offset > 0)
  with the stored reply and applies nothing twice.
- A request may wait: while a save is running the reply comes after it.

READ
- offset 0 starts a read; then offsets follow each other. A pattern or project
  that is edited between parts gives status 4: start again from offset 0.

WRITE
- One transfer at a time. Offset 0 of any object, or any READ at offset 0, ends
  an unfinished write and restores what it had replaced. So does a part out of
  order, invalid content, or 3 s without a READ or WRITE (3 s without progress,
  not 3 s in total). HELLO does not count.
- INSTRUMENT: name is 12 printable characters padded with 0, then a 0. channel
  0..15, ports 0..7, flags 0..7, colour 0..15, pad_base 0..127, template id 0..3,
  labels printable and padded with 0, cc 0..127 or 255, value 0..127. The muted
  flag is reported but not written (it is live state).
- PATTERN: length 1..128, a rate of the engine, events sorted by step, the
  locks of a step before its notes; every event as in the project stream v1 rules
  (condition 0..117), 16 notes per step at most, a lock once per (slot, offset),
  a REVERT lock first among the locks of its slot. The first part holds at least
  the 4 header bytes. A gate code of 0 is stored as 1 (both play as one tick).
  Status 3: no room for the new events beside the undo copy. Status 2: the
  pattern is being recorded into. FX on the SMK undoes the write.
- PROJECT: status 2 while the sequencer plays or counts in; 3 when the current
  work cannot be saved first. The first reply comes after that save. PLAY during
  the transfer ends it: the old project comes back, stopped. So does an edit of
  the sequences on the panel. Settings out of range in the first part of the
  stream (struct sq_project) are clamped, as when a project is opened from flash;
  the engine's part is rejected on any invalid field.
- While a project is read or written, or a pattern written, the SMK does not
  save (SHIFT + REC shows NO STORAGE for those seconds).
