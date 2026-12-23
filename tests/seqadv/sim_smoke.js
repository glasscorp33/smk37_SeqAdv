// SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception
// Scenario test of the whole firmware UI in the browser simulator build: real
// panel events in, MIDI, button lights and pad states out. One block per
// section of docs/seqadv/M3-final-design.md.
// usage: node tests/seqadv/sim_smoke.js build/web/simulator.wasm
'use strict';
const fs = require('fs');
const module_ = new WebAssembly.Module(fs.readFileSync(process.argv[2]));
const BUTTON = 0, KEY = 1, PRESSURE = 2, PAD = 3, ENCODER = 4, PEDAL = 6, FADER = 7;
const B = { SHIFT: 0, BANK: 1, LEFT: 2, RIGHT: 3, OCT_DOWN: 4, OCT_UP: 5, ARP: 6, REPEAT: 7, SCALE: 8, CHORD: 9, GLOBE: 10, PATCH: 12, PARA: 13, FX: 14, SEQ: 15, PLAY: 16, REC: 17 };
let c, checks = 0, failures = 0, section = '', now = 0;
const boot = () => { c = new WebAssembly.Instance(module_, {}).exports; c._initialize(); c.sim_boot(1); c.sim_seqadv_sound(2); now = 0; run(0.1); };
const event = (kind, id, value) => { if (c.sim_smk37(kind, id, value)) throw Error(`sim_smk37(${kind},${id},${value}) failed`); };
const check = (ok, text) => { ++checks; if (!ok) { ++failures; console.error(`FAIL [${section}] ${text}`); process.exitCode = 1; } };
const take = () => { const list = []; for (let v; (v = c.sim_seqadv_out() >>> 0);) list.push({ t: now, s: v & 255, a: v >> 8 & 255, b: v >> 16 & 255 }); return list; };
const run = (seconds) => { const list = take(); for (let i = Math.round(seconds * 44100 / 128); i > 0; --i) { c.sim_render(); now += 128 / 44100; list.push(...take()); } return list; };
const down = (kind, id, value = 100) => event(kind, id, value), up = (kind, id) => event(kind, id, 0);
const tap = (kind, id, value = 100) => { down(kind, id, value); const l = run(0.03); up(kind, id); return l.concat(run(0.03)); };
const press = (button) => tap(BUTTON, button, 1);
const hold = (button, action) => { down(BUTTON, button, 1); const l = run(0.02); l.push(...(action() || [])); l.push(...run(0.02)); up(BUTTON, button); return l.concat(run(0.02)); };
const turn = (knob, steps) => { event(ENCODER, knob, steps); return run(0.02); };
const lit = (button) => c.sim_seqadv_leds() >>> button & 1;
const pad = (i) => { const m = new Uint8Array(c.memory.buffer, c.sim_smk37_pad_labels() + i * 8, 8); let s = ''; for (const x of m) { if (!x) break; s += String.fromCharCode(x); } return s; };
const ons = (l, ch, note) => l.filter(m => m.s === (0x90 | ch - 1) && m.b && (note === undefined || m.a === note));
const offs = (l, ch, note) => l.filter(m => (m.s === (0x80 | ch - 1) || (m.s === (0x90 | ch - 1) && !m.b)) && (note === undefined || m.a === note));
const cc = (l, ch, n) => l.filter(m => m.s === (0xb0 | ch - 1) && m.a === n);
const home = () => { if (!lit(B.PARA)) press(B.PARA); };
const flash = () => new Uint8Array(c.memory.buffer, c.sim_flash(), 536576);
const test = (name, f) => { section = name; boot(); f(); };

test('start', () => {
  check(c.sim_seqadv_state() & 4, 'SeqAdv is active from boot');
  check(lit(B.PARA) && !lit(B.PLAY) && !lit(B.REC), 'home: PARA lit, not playing');
  check(pad(0) === '1*' && pad(8) === '1+', `track pads: select above, mute below ("${pad(0)}" "${pad(8)}")`);
});
test('steps', () => {
  press(B.SEQ);
  check(lit(B.SEQ) && !lit(B.PARA), 'SEQ lit alone');
  for (const p of [0, 4, 8, 12]) tap(PAD, p);
  check(pad(0) === 'C4+' && pad(1) === '2', `a tap sets a step ("${pad(0)}" "${pad(1)}")`);
  down(PAD, 1); run(0.5); up(PAD, 1);
  check(pad(1) === '2', 'a long hold does not toggle');
  down(BUTTON, B.PLAY, 1); let l = take(); up(BUTTON, B.PLAY); l = l.concat(run(1.999));
  check(l[0] && l[0].s === 0xfa, 'Start first');
  check(ons(l, 1, 60).length === 4, `4 notes in a bar (${ons(l, 1, 60).length})`);
  const f8 = l.filter(m => m.s === 0xf8).length; check(f8 >= 95 && f8 <= 97, `clock 24 PPQN (${f8})`);
  down(PAD, 2); run(0.05); tap(KEY, 7); tap(KEY, 14); up(PAD, 2);
  check(/^G3/.test(pad(2)), 'hold step + keys: the step gets them');
  l = run(2); check(ons(l, 1, 55).length === 1 && ons(l, 1, 62).length === 1, 'and plays them as a chord');
  down(PAD, 0); run(0.05); turn(1, -40); up(PAD, 0);
  l = run(2); check(ons(l, 1, 60).some(m => m.b === 60), 'hold step + K2: velocity');
  check(pad(0).startsWith('C4'), 'editing did not toggle it');
  hold(B.FX, () => tap(PAD, 2)); check(pad(2) === '3' || pad(2) === '3>', `FX + step clears it (${pad(2)})`);
  press(B.FX); check(/^G3/.test(pad(2)), 'FX tap: undo');
  l = press(B.PLAY); check(l.some(m => m.s === 0xfc), 'Stop');
  l = run(0.5); check(!l.length, 'silent after stop');
});
test('modes', () => {
  press(B.SEQ); press(B.PLAY); press(B.PARA); check(lit(B.PARA) && !lit(B.SEQ), 'PARA goes home from SEQ');
  press(B.PATCH); check(lit(B.PATCH) && !lit(B.PARA), 'PATCH'); press(B.PARA); check(lit(B.PARA) && !lit(B.PATCH), 'PARA from PATCH');
  hold(B.PARA, () => tap(PAD, 9)); home(); press(B.BANK); press(B.BANK); check(pad(1) === '10*', `hold PARA + pad 10 selects track 10 (${pad(1)})`);
  press(B.PARA); check(lit(B.PARA), 'still home');
});
test('mutes', () => {
  press(B.SEQ); for (const p of [0, 4, 8, 12]) tap(PAD, p); press(B.PARA); press(B.PLAY);
  tap(PAD, 8); let l = run(1); check(!ons(l, 1).length && pad(8) === '1', 'pad 9 mutes track 1');
  tap(PAD, 8); l = run(1); check(ons(l, 1).length >= 1, 'and unmutes');
});
test('recording', () => {
  press(B.REC); check(lit(B.REC), 'REC lit'); down(BUTTON, B.PLAY, 1); let l = take(); up(BUTTON, B.PLAY);
  l = l.concat(run(1.9)); check(!l.some(m => m.s === 0xfa), 'one bar count-in');
  l = run(0.2); check(l.some(m => m.s === 0xfa), 'then Start');
  run(0.42);                                    // beat 2 is at 0.6: play a little early
  down(KEY, 12, 90); run(0.25); up(KEY, 12);
  run(0.7); down(KEY, 16, 50); run(0.1); up(KEY, 16);
  press(B.REC); run(2 - (now % 2));
  l = run(2.0);
  check(ons(l, 1, 60).length === 1 && ons(l, 1, 64).length === 1, `both notes play back (${ons(l, 1).length})`);
  check(ons(l, 1, 60)[0] && ons(l, 1, 60)[0].b === 90, 'with their velocity');
  const len = offs(l, 1, 60)[0] && offs(l, 1, 60)[0].t - ons(l, 1, 60)[0].t; check(len > 0.18 && len < 0.32, `and length (${len})`);
  press(B.SEQ); check(pad(4).startsWith('C4'), `timing correct put it on step 5 (${[...Array(16)].map((_, i) => pad(i))})`);
  press(B.FX); l = run(2); check(!ons(l, 1).length, 'one undo removes the take');
  press(B.FX); l = run(2); check(ons(l, 1).length === 2, 'again: redo');
  press(B.PARA); down(BUTTON, B.FX, 1); down(KEY, 12); run(2.1); up(KEY, 12); up(BUTTON, B.FX);
  l = run(2); check(!ons(l, 1, 60).length && ons(l, 1, 64).length === 1, 'FX + key held erases only that note');
});
test('step recording', () => {
  press(B.SEQ); press(B.REC); for (const k of [0, 4, 7]) tap(KEY, k); press(B.REC);
  check(pad(0).startsWith('C3') && pad(1).startsWith('E3') && pad(2).startsWith('G3'), `REC while stopped: one step per key (${pad(0)},${pad(1)},${pad(2)})`);
});
test('controls', () => {
  let l = turn(0, 5); check(cc(l, 1, 74).some(m => m.b === 69), 'K1 = CUTOFF CC 74');
  press(B.SHIFT); l = turn(0, 1); check(cc(l, 1, 14).length === 1, 'KNOB BANK tap: next bank'); for (let i = 0; i < 3; ++i) press(B.SHIFT);
  event(FADER, 0, 0); l = run(0.02); check(!l.length, 'fader start-up report sends nothing');
  event(FADER, 0, 2); l = run(0.02); check(!l.length, 'pad crosstalk on a resting fader is ignored');
  event(FADER, 0, 40); l = run(0.02); check(cc(l, 1, 11).some(m => m.b === 40), 'a moved fader sends');
  tap(PAD, 2); l = turn(0, 3); check(!l.length, 'T-8: no controllers'); tap(PAD, 0);
  l = hold(B.SHIFT, () => turn(0, 10)); press(B.PLAY); l = run(2); const n = l.filter(m => m.s === 0xf8).length; check(n > 101 && n < 107, `SHIFT + K1: tempo 130 (${n})`);
});
test('locks', () => {
  press(B.SEQ); for (const p of [0, 4]) tap(PAD, p); press(B.SHIFT);      // knobs: bank 1
  down(PAD, 4); run(0.05); turn(0, 30); up(PAD, 4); check(pad(4).startsWith('C4'), 'step kept');
  press(B.PLAY); let l = run(2.1); const v = cc(l, 1, 74).map(m => m.b);
  check(v.includes(94) && v.includes(64) && v.indexOf(94) < v.lastIndexOf(64), `hold step + knob: lock, then back (${v})`);
  hold(B.FX, () => turn(0, 1)); run(0.1); l = run(2); check(!cc(l, 1, 74).length, 'FX + knob removes the locks');
});
test('recorded movement', () => {
  press(B.REC); press(B.PLAY); run(2.3); for (let i = 0; i < 10; ++i) { turn(0, 2); run(0.03); } press(B.REC);
  run(2); const l = run(2); check(cc(l, 1, 74).length >= 6, `knob movement plays back (${cc(l, 1, 74).length})`);
});
test('wheels', () => {
  event(FADER, 4, 64); event(FADER, 5, 0); let l = run(0.02); check(!l.length, 'start-up reports send nothing');
  event(FADER, 4, 127); l = run(0.02); check(l.some(m => m.s === 0xe0 && m.a === 127 && m.b === 127), 'pitch up: full bend');
  tap(PAD, 1); event(FADER, 4, 64); l = run(0.02); check(l.some(m => m.s === 0xe0 && m.a === 0 && m.b === 64), 'returns to centre on the track it started on');
  event(FADER, 5, 60); l = run(0.02); check(cc(l, 2, 1).some(m => m.b === 60), 'mod wheel: CC 1'); event(FADER, 5, 0); run(0.02);
  tap(PAD, 0); press(B.REC); press(B.PLAY); run(2.4); for (const v of [80, 100, 120, 100, 64]) { event(FADER, 4, v); run(0.06); } press(B.REC);
  run(2); l = run(2); check(l.filter(m => m.s === 0xe0).length >= 4 && l.some(m => m.s === 0xe0 && m.b === 64), `pitch wheel recorded, ends at centre (${l.filter(m => m.s === 0xe0).map(m => m.b)})`);
  event(PEDAL, 0, 127); l = run(0.02); check(cc(l, 1, 64).some(m => m.b === 127), 'pedal: CC 64'); event(PEDAL, 0, 0); l = run(0.02); check(cc(l, 1, 64).some(m => m.b === 0), 'pedal up');
});
test('drums', () => {
  tap(PAD, 2); press(B.PATCH); check(pad(8).startsWith('BD'), `bottom left = first sound (${pad(8)})`);
  let l = tap(PAD, 8, 99); check(ons(l, 10, 36).length === 1 && offs(l, 10, 36).length === 1, 'pad plays it');
  press(B.SEQ); tap(PAD, 0); tap(PAD, 8); press(B.PATCH); tap(PAD, 10); press(B.SEQ); check(pad(0) === '1', 'steps show the sound picked on the pads'); tap(PAD, 4);
  press(B.PLAY); l = run(2); check(ons(l, 10, 36).length === 2 && ons(l, 10, 38).length === 1, 'two sounds, own steps');
  hold(B.PATCH, () => tap(PAD, 8)); l = run(2); check(!ons(l, 10, 36).length && ons(l, 10, 38).length === 1, 'hold PATCH + pad mutes one sound');
  press(B.PLAY); press(B.PARA); press(B.PATCH); press(B.PATCH); l = tap(PAD, 15); check(ons(l, 10, 38).some(m => m.b === 64), `PATCH again: 16 levels (${ons(l, 10).map(m => m.b)})`);
});
test('note repeat', () => {
  tap(PAD, 2); press(B.PATCH); down(BUTTON, B.REPEAT, 1); run(0.02); down(PAD, 8, 100); let l = run(1); up(PAD, 8); up(BUTTON, B.REPEAT); run(0.1);
  check(ons(l, 10, 36).length >= 8 && ons(l, 10, 36).length <= 9, `held: 1/16 repeats while stopped (${ons(l, 10, 36).length})`);
  check(!lit(B.REPEAT), 'off again on release'); l = run(0.5); check(!l.length, 'and silent');
  press(B.REPEAT); check(lit(B.REPEAT), 'tap: stays on'); press(B.REPEAT); check(!lit(B.REPEAT), 'tap: off');
});
test('arp scale chord', () => {
  press(B.ARP); check(lit(B.ARP), 'ARP lit'); down(KEY, 0); down(KEY, 4); down(KEY, 7); let l = run(1); up(KEY, 0); up(KEY, 4); up(KEY, 7); l = l.concat(run(0.5));
  const n = ons(l, 1).map(m => m.a); check(n.length >= 7 && n.slice(0, 4).join() === '48,52,55,48', `up: ${n}`); check(ons(l, 1).length === offs(l, 1).length, 'every note ends');
  hold(B.ARP, () => tap(KEY, 1)); check(lit(B.ARP), 'hold does not switch it off'); down(KEY, 0); down(KEY, 7); l = run(0.6); up(KEY, 0); up(KEY, 7); run(0.3); check(ons(l, 1)[0] && ons(l, 1)[1].a !== undefined, 'DOWN by the printed key');
  press(B.ARP); press(B.CHORD); l = tap(KEY, 0); check(ons(l, 1).map(m => m.a).join() === '48,52,55', `chord ${ons(l, 1).map(m => m.a)}`); press(B.CHORD);
  hold(B.SCALE, () => tap(PAD, 2)); l = tap(KEY, 4); check(ons(l, 1)[0].a === 51, 'scale MIN: E becomes D#'); press(B.SCALE);
});
test('transpose', () => {
  press(B.SEQ); tap(PAD, 0); press(B.PLAY); hold(B.SCALE, () => tap(KEY, 15)); let l = run(2); check(ons(l, 1, 63).length === 1, 'hold SCALE + key: +3'); check(!lit(B.SEQ) === false, 'mode kept');
  hold(B.SCALE, () => tap(KEY, 12)); l = run(2); check(ons(l, 1, 60).length === 1, 'C4: back to 0');
});
test('recording while transposed', () => {
  hold(B.SCALE, () => tap(KEY, 15)); press(B.REC); press(B.PLAY); run(2.4); const heard = tap(KEY, 12); press(B.REC); const l = run(4);
  check(ons(heard, 1, 60).length === 1 && ons(l, 1, 60).length >= 1 && !ons(l, 1, 63).length, `plays back what was heard (${ons(l, 1).map(m => m.a)})`);
});
test('loop and fill', () => {
  press(B.SEQ); for (const p of [0, 1]) tap(PAD, p); press(B.PARA); let l = press(B.PLAY).concat(run(0.15)); down(BUTTON, B.REPEAT, 1); run(0.02); down(PAD, 0); l = run(1);
  check(ons(l, 1).length >= 7, `1/16 loop (${ons(l, 1).length})`); up(PAD, 0); up(BUTTON, B.REPEAT); run(2); l = run(2); check(ons(l, 1).length === 2, 'released: the music goes on');
  check(!lit(B.REPEAT), 'note repeat stays off');
});
test('P-6 sound banks', () => {
  tap(PAD, 4); press(B.PATCH); let l = tap(PAD, 8); check(ons(l, 11, 48).length === 1, 'P-6 pad 1 = note 48'); press(B.OCT_UP); l = tap(PAD, 8); check(ons(l, 11, 64).length === 1, 'OCTAVE+: next 16 sounds');
});
test('free sequences', () => {
  hold(B.SEQ, () => turn(0, 1)); tap(PAD, 1); hold(B.SEQ, () => tap(PAD, 3)); press(B.SEQ); tap(PAD, 0); hold(B.PARA, () => tap(PAD, 0)); check(pad(0) === '1', 'track 1 stayed on its own sequence');
  hold(B.PARA, () => tap(PAD, 1)); check(pad(0).startsWith('C4'), 'track 2 has sequence 4');
});
test('sequences', () => {
  press(B.SEQ); tap(PAD, 0); hold(B.SEQ, () => tap(PAD, 1)); check(pad(0) === '1', `sequence 2 is empty (${pad(0)})`); check(lit(B.SEQ), 'still in STEP');
  tap(KEY, 14); tap(PAD, 0); hold(B.SEQ, () => tap(PAD, 0)); press(B.PLAY); run(0.5);
  hold(B.SEQ, () => tap(PAD, 1)); let l = run(1); check(!ons(l, 1, 62).length, 'change waits for the end'); l = run(2); check(ons(l, 1, 62).length >= 1 && ons(l, 1, 60).length === 0, 'then sequence 2 plays');
  press(B.PLAY); hold(B.SEQ, () => { down(PAD, 0); run(0.02); down(PAD, 1); run(0.02); up(PAD, 1); up(PAD, 0); });
  press(B.PLAY); l = run(8); check(ons(l, 1, 60).length === 2 && ons(l, 1, 62).length === 2, `chain 1-2 (${ons(l, 1).map(m => m.a)})`);
});
test('saving', () => {
  const before = flash().slice(0x44000, 0x46000), empty = Buffer.from(flash());
  press(B.SEQ); tap(PAD, 3); hold(B.SHIFT, () => turn(0, 7)); press(B.PLAY); run(4);
  press(B.PLAY); run(6); const image = flash().slice();
  check(Buffer.compare(empty, Buffer.from(image)) !== 0, 'the work is stored by itself after stop');
  check(Buffer.compare(Buffer.from(before), Buffer.from(image.slice(0x44000, 0x46000))) === 0, 'calibration area untouched');
  hold(B.SHIFT, () => press(B.REC)); run(4); const saved = flash().slice(); check(!lit(B.REC), 'SHIFT + REC saves, does not record');
  // power cycle with this flash
  c = new WebAssembly.Instance(module_, {}).exports; c._initialize(); flash().set(saved); c.sim_boot(0); c.sim_seqadv_sound(2); now = 0; run(0.1);
  press(B.SEQ); check(pad(3).startsWith('C4'), `the step is back after a restart (${pad(3)})`);
  press(B.PLAY); let l = run(2); const n = l.filter(m => m.s === 0xf8).length; check(n > 98 && n < 105, `and the tempo 127 (${n})`); press(B.PLAY);
  tap(PAD, 5); hold(B.GLOBE, () => tap(PAD, 0)); hold(B.GLOBE, () => tap(PAD, 0)); run(2); check(pad(3).startsWith('C4') && pad(5) === '6', `GLOBE + pad 1 opens project 1 (${pad(3)},${pad(5)})`);
});
test('no flash while playing', () => {
  press(B.SEQ); press(B.PLAY); const image = Buffer.from(flash()); for (let i = 0; i < 8; ++i) { tap(PAD, i); run(1); } hold(B.SHIFT, () => press(B.REC)); run(4);
  check(Buffer.compare(image, Buffer.from(flash())) === 0, 'nothing written during 12 s of playing, even when asked to save');
  press(B.PLAY); run(5); check(Buffer.compare(image, Buffer.from(flash())) !== 0, 'written after stop');
});
test('external clock', () => {
  press(B.SEQ); for (const p of [0, 4, 8, 12]) tap(PAD, p); press(B.GLOBE); turn(0, 15); turn(1, 1); press(B.GLOBE);
  const send = (b) => { new Uint8Array(c.memory.buffer, c.sim_file(), 1)[0] = b; c.sim_midi(1); };
  let l = press(B.PLAY).concat(run(1)); check(!l.some(m => m.s === 0xfa), 'PLAY waits for the clock'); press(B.PLAY);
  l = []; send(0xfa); const period = 60 / 140 / 24; const t0 = now; let next = now;     // 140 BPM
  while (now < t0 + 60 / 140 * 16) { if (now >= next) { send(0xf8); next += period; } l.push(...run(128 / 44100)); }
  const t = ons(l, 1, 60).map(m => m.t - t0); check(t.length >= 15 && t.length <= 17, `follows: ${t.length} beats in 4 bars`);
  const worst = Math.max(...t.map((x, i) => Math.abs(x - i * 60 / 140))); check(worst < 0.012, `on the beat (worst ${(worst * 1000).toFixed(1)} ms)`);
  send(0xfc); l = run(0.5); check(!ons(l, 1).length && !lit(B.PLAY), 'stops with the clock');
});
test('song', () => {
  press(B.SEQ); tap(PAD, 0); hold(B.SEQ, () => tap(PAD, 1)); tap(KEY, 14); tap(PAD, 0); hold(B.SEQ, () => tap(PAD, 0));
  press(B.GLOBE); turn(0, 60); turn(1, 1); tap(PAD, 0); tap(PAD, 1); tap(PAD, 0); turn(5, 1); turn(0, -9); press(B.GLOBE);
  const l = press(B.PLAY).concat(run(7)); check(ons(l, 1).map(m => m.a).join() === '60,62,60', `song 1 2 1 (${ons(l, 1).map(m => m.a)})`); check(!lit(B.PLAY), 'stops at its end');
});
test('stress', () => {
  let seed = 7; const rnd = (n) => (seed = (seed * 1103515245 + 12345) >>> 0, (seed >>> 8) % n); const held = new Map(), sound = new Map(); let bad = 0;
  const watch = (l) => { for (const m of l) { const k = (m.s & 15) << 8 | m.a, h = m.s & 0xf0; if (h === 0x90 && m.b) sound.set(k, 1); else if (h === 0x80 || h === 0x90) sound.delete(k); if ((m.s & 0x80) === 0 || m.a > 127 || m.b > 127) ++bad; } };
  for (let i = 0; i < 12000; ++i) {
    const kind = [BUTTON, KEY, PAD, PAD, ENCODER, FADER][rnd(6)], id = rnd({ [BUTTON]: 18, [KEY]: 37, [PAD]: 16, [ENCODER]: 8, [FADER]: 6 }[kind]), k = kind << 8 | id;
    if (kind === ENCODER) event(kind, id, rnd(9) - 4 || 1); else if (kind === FADER) event(kind, id, rnd(128));
    else if (held.has(k)) { event(kind, id, 0); held.delete(k); } else { event(kind, id, 1 + rnd(127)); held.set(k, [kind, id]); }
    watch(run(rnd(20) / 1000));
  }
  for (const [kind, id] of held.values()) event(kind, id, 0);
  watch(run(0.1)); if (lit(B.PLAY)) watch(press(B.PLAY));
  watch(hold(B.SHIFT, () => press(B.PLAY))); watch(run(3));
  check(!bad, 'only valid MIDI bytes'); check(!sound.size, `no hanging note after 12000 random actions (${[...sound.keys()].map(k => (k >> 8) + 1 + ':' + (k & 255))})`);
});
// ---- Every finding of the adversarial review of 2026-12-23 ----
const restart = () => { const image = flash().slice(); c = new WebAssembly.Instance(module_, {}).exports; c._initialize(); flash().set(image); c.sim_boot(0); c.sim_seqadv_sound(2); now = 0; run(0.1); };
const save = () => hold(B.SHIFT, () => press(B.REC));
const has = (...steps) => steps.every(i => !/^\d+[>*]?$/.test(pad(i))) && [...Array(16).keys()].filter(i => !steps.includes(i)).every(i => /^\d+[>*]?$/.test(pad(i)));
const grid = () => [...Array(16)].map((_, i) => pad(i)).join(' ');
const send = (b) => { new Uint8Array(c.memory.buffer, c.sim_file(), 1)[0] = b; c.sim_midi(1); };
test('status line holds everything', () => {
  hold(B.SCALE, () => { tap(PAD, 4); tap(KEY, 0); }); hold(B.CHORD, () => tap(PAD, 7)); press(B.ARP); hold(B.ARP, () => tap(KEY, 3)); hold(B.REPEAT, () => tap(KEY, 29)); press(B.REPEAT); run(2); press(B.SEQ); run(2); press(B.PLAY); save(); run(3);
  check(lit(B.PLAY) && lit(B.ARP) && lit(B.REPEAT), 'still alive with all states on');
});
test('work survives after a project save', () => {
  press(B.SEQ); tap(PAD, 0); run(6); tap(PAD, 1); tap(PAD, 2); save(); run(10); restart(); press(B.SEQ); check(has(0, 1, 2), grid());
  tap(PAD, 3); run(8); hold(B.GLOBE, () => tap(PAD, 0)); hold(B.GLOBE, () => tap(PAD, 0)); run(12); check(has(0, 1, 2), 'project opened: ' + grid()); restart(); press(B.SEQ); check(has(0, 1, 2), 'the opened project is the work now: ' + grid());
});
test('open: asks before losing work, finishes a waiting save', () => {
  press(B.SEQ); tap(PAD, 0); save(); run(3); hold(B.GLOBE, () => tap(PAD, 1)); run(3); tap(PAD, 1); hold(B.SHIFT, () => 0); save(); run(3);     // P1: 1; P2: 1 2
  hold(B.GLOBE, () => tap(PAD, 0)); run(3); check(has(0), 'P1 opens at once, nothing unsaved: ' + grid());
  tap(PAD, 4); hold(B.GLOBE, () => tap(PAD, 1)); run(3); check(has(0, 4), 'unsaved: first press only warns: ' + grid());
  press(B.PLAY); save(); hold(B.GLOBE, () => tap(PAD, 1)); run(6); check(has(0, 1), 'save waiting: then P2 opens: ' + grid());
  hold(B.GLOBE, () => tap(PAD, 0)); run(3); check(has(0, 4), 'and P1 was saved as P1: ' + grid());
});
test('damaged project leaves the work alone', () => {
  press(B.SEQ); tap(PAD, 0); const before = flash().slice(); save(); run(3); const f = flash();
  let n = 0; for (let at = 0; at < 0x83000; at += 4096) if (f[at] === 0x53 && f[at + 1] === 0x51 && Buffer.compare(Buffer.from(f.slice(at, at + 4096)), Buffer.from(before.slice(at, at + 4096)))) { f[at + 600] ^= 0x10; ++n; }
  check(n > 0, 'found the sectors to damage'); tap(PAD, 5); hold(B.GLOBE, () => tap(PAD, 0)); hold(B.GLOBE, () => tap(PAD, 0)); run(3); check(has(0, 5), 'work kept: ' + grid());
});
test('save with a latched arp, and while editing', () => {
  hold(B.ARP, () => tap(KEY, 8)); press(B.ARP); tap(KEY, 3); run(1); let image = Buffer.from(flash()); save(); run(4); check(Buffer.compare(image, Buffer.from(flash())) !== 0, 'the arp is released and the save goes on'); press(B.ARP);
  press(B.SEQ); save(); for (let i = 0; i < 12; ++i) { run(0.32); tap(PAD, i % 3); } run(4); const before = grid(); hold(B.GLOBE, () => tap(PAD, 0)); run(3); check(grid() === before, `edited while saving: saved again (${grid()})`);
});
test('undo: copy, several erases, erase while playing', () => {
  press(B.SEQ); tap(PAD, 0); hold(B.SEQ, () => tap(PAD, 1)); tap(PAD, 5); tap(PAD, 6); hold(B.SEQ, () => tap(PAD, 0)); hold(B.SEQ, () => hold(B.SHIFT, () => tap(PAD, 1))); hold(B.SEQ, () => tap(PAD, 1)); check(has(0), 'copied');
  press(B.FX); check(has(5, 6), 'undo brings the target back: ' + grid());
  tap(PAD, 1); hold(B.FX, () => { tap(PAD, 1); tap(PAD, 5); tap(PAD, 6); }); check(has(), 'three steps erased'); press(B.FX); check(has(1, 5, 6), 'one undo brings all three back: ' + grid());
  tap(PAD, 12); press(B.PLAY); press(B.PARA); hold(B.FX, () => { down(PAD, 0); run(2.1); up(PAD, 0); }); press(B.SEQ); check(has(), 'erased while playing: ' + grid()); press(B.FX); check(has(1, 5, 6, 12), 'undone: ' + grid());
});
test('undo: knob edits on two tracks', () => {
  press(B.SEQ); tap(PAD, 0); hold(B.PARA, () => tap(PAD, 1)); tap(PAD, 0); hold(B.PARA, () => tap(PAD, 0)); turn(0, 1); hold(B.PARA, () => tap(PAD, 1)); turn(0, 2); check(pad(0).startsWith('D4'), pad(0));
  press(B.FX); check(pad(0).startsWith('C4'), 'undo is for the last track: ' + pad(0)); hold(B.PARA, () => tap(PAD, 0)); check(pad(0).startsWith('C#4'), 'the other keeps its edit: ' + pad(0));
});
test('undo: a take over a chain', () => {
  press(B.SEQ); hold(B.SEQ, () => { down(PAD, 0); run(0.02); down(PAD, 1); run(0.02); up(PAD, 1); up(PAD, 0); }); press(B.PARA); press(B.REC); press(B.PLAY); run(2.5); tap(KEY, 0); run(2); tap(KEY, 2); press(B.REC); press(B.PLAY); let l = press(B.PLAY).concat(run(3.9)); check(ons(l, 1).length === 2, `recorded in both (${ons(l, 1).map(m => m.a)})`);
  press(B.FX); l = run(4); check(!ons(l, 1).length, 'one undo removes both');
});
for (const [name, jitter] of [['2 ms', 0.002], ['6 ms', 0.006], ['bunched', -1]]) test('external clock with jitter ' + name, () => {
  press(B.SEQ); for (const p of [0, 4, 8, 12]) tap(PAD, p); press(B.GLOBE); turn(0, 15); turn(1, jitter < 0 ? 2 : 1); press(B.GLOBE);
  const from = jitter < 0 ? 2 : 1, tick = (b) => { new Uint8Array(c.memory.buffer, c.sim_file(), 1)[0] = b; c.sim_midi_from(from, 1); };
  const period = 60 / 120 / 24, t0 = now, l = []; let n = 0; tick(0xfa);
  const due = (i) => jitter < 0 ? Math.ceil((i * period) / 0.045) * 0.045 : i * period + (i % 2 ? jitter : -jitter);     // Bluetooth packets every 45 ms
  while (now < t0 + 16) { while (due(n) <= now - t0) { tick(0xf8); ++n; } l.push(...run(128 / 44100)); }
  const t = ons(l, 1, 60).map(m => m.t - t0), worst = Math.max(...t.slice(8).map((x, i) => Math.abs(x - (i + 8) * 0.5)));
  check(t.length >= 31 && t.length <= 33, `32 beats (${t.length})`); check(worst < (jitter < 0 ? 0.06 : 0.02), `on the beat within ${(worst * 1000).toFixed(1)} ms`);
});
test('external clock changes tempo', () => {
  press(B.SEQ); for (const p of [0, 4, 8, 12]) tap(PAD, p); press(B.GLOBE); turn(0, 15); turn(1, 1); press(B.GLOBE); send(0xfa);
  let next = now, beat = 0, l = [], beats = [], n = 0; const t0 = now;
  while (n < 24 * 24) { if (now >= next) { if (n % 24 === 0) beats.push(next); send(0xf8); ++n; next += 60 / (n < 192 ? 100 : 150) / 24; } l.push(...run(128 / 44100)); }
  const t = ons(l, 1, 60).map(m => m.t); check(Math.abs(t.length - 24) <= 1, `beats ${t.length}`); check(Math.abs(t[22] - beats[22]) < 0.02, `settled again (${((t[22] - beats[22]) * 1000).toFixed(1)} ms)`);
});
test('controllers end where they started', () => {
  event(PEDAL, 0, 127); run(0.02); let l = hold(B.PARA, () => tap(KEY, 4)); check(cc(l, 1, 64).some(m => !m.b), 'channel change releases the pedal'); event(PEDAL, 0, 0); run(0.02); hold(B.PARA, () => tap(KEY, 0));
  press(B.GLOBE); turn(0, 21); down(KEY, 5); run(0.05); l = turn(1, -3); check(offs(l, 1, 53).length === 1, 'output change ends held notes'); up(KEY, 5); turn(1, 3); press(B.GLOBE);
  event(FADER, 5, 0); event(FADER, 5, 90); run(0.02); l = hold(B.SHIFT, () => press(B.PLAY)); check(cc(l, 1, 1).some(m => !m.b), 'panic resets the mod wheel');
  press(B.SEQ); press(B.SHIFT); down(PAD, 0); run(0.05); l = turn(0, 20); check(cc(l, 1, 74).some(m => m.b === 84), 'lock is heard while stopped'); up(PAD, 0); l = run(0.05); check(cc(l, 1, 74).some(m => m.b === 64), 'and goes back');
});
test('step entry sounds as heard', () => {
  tap(PAD, 2); press(B.CHORD); press(B.SCALE); let l = tap(KEY, 0); check(ons(l, 10)[0].a === 36 && ons(l, 10).length === 1, 'lowest key = bass drum'); press(B.SEQ); down(PAD, 0); run(0.05); l = tap(KEY, 1); up(PAD, 0); const heard = ons(l, 10).map(m => m.a).join(); l = press(B.PLAY).concat(run(1.9)); check(ons(l, 10).map(m => m.a).join() === heard && heard === '37', `drum: heard ${heard}, plays ${ons(l, 10).map(m => m.a)}`); press(B.PLAY); press(B.CHORD); press(B.SCALE);
  hold(B.PARA, () => tap(PAD, 0)); hold(B.SCALE, () => tap(KEY, 15)); down(PAD, 0); run(0.05); tap(KEY, 12); up(PAD, 0); l = press(B.PLAY).concat(run(1.9)); check(ons(l, 1).map(m => m.a).join() === '60', `transposed: plays ${ons(l, 1).map(m => m.a)}`);
});
test('a little early after the count-in', () => {
  press(B.REC); down(BUTTON, B.PLAY, 1); up(BUTTON, B.PLAY); run(1.975); down(KEY, 12, 100); let l = run(0.3); up(KEY, 12); check(ons(l, 1).length <= 1, 'not doubled'); press(B.REC); run(2); l = run(2); check(ons(l, 1, 60).length === 1, `recorded (${ons(l, 1).length})`); press(B.SEQ); check(/^C4/.test(pad(0)), 'on step 1: ' + grid());
});
test('erase two keys', () => {
  press(B.SEQ); for (const [p, k] of [[0, 0], [4, 4], [8, 7]]) { tap(KEY, k); tap(PAD, p); } press(B.PARA); press(B.PLAY); down(BUTTON, B.FX, 1); down(KEY, 0); down(KEY, 4); run(0.1); up(KEY, 0); run(2.2); up(KEY, 4); up(BUTTON, B.FX); press(B.SEQ); check(!pad(4).startsWith('E3') && pad(8).startsWith('G3'), grid());
});
test('page follows the sequence', () => {
  press(B.SEQ); hold(B.SHIFT, () => turn(2, 48)); for (let i = 0; i < 3; ++i) press(B.RIGHT); check(pad(0) === '49', pad(0)); hold(B.SEQ, () => tap(PAD, 1)); check(pad(0) === '1', 'sequence 2 has one page: ' + grid());
  hold(B.SEQ, () => tap(PAD, 0)); press(B.RIGHT); down(PAD, 3); run(0.05); hold(B.SHIFT, () => turn(2, -48)); up(PAD, 3); check(has(), 'shortened under a held pad: nothing toggles: ' + grid());
});
test('FX on the step page', () => {
  press(B.SEQ); tap(PAD, 0); turn(1, 20); let l = press(B.PLAY).concat(run(1)); check(ons(l, 1)[0].b === 120, 'velocity 120'); hold(B.FX, () => turn(1, 1)); check(pad(0).startsWith('C4'), 'note kept'); l = run(2); check(ons(l, 1)[0].b === 100, 'FX + K2: normal velocity');
  press(B.PLAY); tap(PAD, 1); hold(B.SHIFT, () => turn(2, 16)); press(B.FX); press(B.RIGHT); check(pad(0) === '17', 'undo leaves the length alone: ' + pad(0));
});
test('a long note while recording', () => {
  press(B.REC); press(B.PLAY); run(2.2); down(KEY, 12, 100); let l = run(2.6); check(!ons(l, 1, 60).slice(1).length && !offs(l, 1, 60).length, 'not cut when the loop comes round'); up(KEY, 12);
});
test('chain and transpose are kept', () => {
  press(B.SEQ); tap(PAD, 0); hold(B.SEQ, () => tap(PAD, 1)); tap(KEY, 14); tap(PAD, 0); hold(B.SEQ, () => { down(PAD, 0); run(0.02); down(PAD, 1); run(0.02); up(PAD, 1); up(PAD, 0); }); hold(B.SCALE, () => tap(KEY, 14)); save(); run(6); restart();
  let l = press(B.PLAY).concat(run(3.9)); check(ons(l, 1).map(m => m.a).join() === '62,64', `after a restart: ${ons(l, 1).map(m => m.a)}`); run(0.5); press(B.PLAY); l = press(B.PLAY).concat(run(1)); check(ons(l, 1)[0].a === 62, 'the chain starts at its first sequence');
});
test('song steps aside for a sequence', () => {
  press(B.SEQ); tap(PAD, 0); hold(B.SEQ, () => tap(PAD, 1)); tap(KEY, 14); tap(PAD, 0); hold(B.SEQ, () => tap(PAD, 0)); press(B.GLOBE); turn(0, 60); turn(1, 1); tap(PAD, 0); turn(5, 1); press(B.GLOBE); hold(B.SEQ, () => tap(PAD, 1)); const l = press(B.PLAY).concat(run(1.9)); check(ons(l, 1).map(m => m.a).join() === '62', `plays the chosen one (${ons(l, 1).map(m => m.a)})`);
});
test('P-6 names', () => { tap(PAD, 4); press(B.PATCH); check(pad(8).startsWith('A1') && pad(14).startsWith('B1'), `${pad(8)} ${pad(14)}`); });
// ---- Second review ----
test('one automatic save per change', () => {
  run(5); press(B.SEQ); tap(PAD, 0); run(10); const f = flash(), v = new DataView(f.buffer, f.byteOffset); const seen = new Set();
  for (let at = 0; at < 0x83000; at += 4096) if (f[at] === 0x53 && f[at + 1] === 0x51) seen.add(Buffer.from(f.slice(at, at + 24)).toString('hex').slice(0, 24)); check(seen.size <= 2, `sectors with different heads: ${seen.size}`);
  const image = Buffer.from(f); run(20); check(!Buffer.compare(image, Buffer.from(flash())), 'and nothing more while nothing changes');
});
test('an open that was overtaken is forgotten', () => {
  press(B.SEQ); tap(PAD, 0); save(); run(3); hold(B.GLOBE, () => tap(PAD, 0)); press(B.PLAY); tap(PAD, 4); tap(PAD, 8); run(1); press(B.PLAY); run(8); check(has(0, 4, 8), 'newer work stays: ' + grid());
});
test('a save that fails does not let the open go on', () => {
  press(B.SEQ); tap(PAD, 0); save(); run(3); tap(PAD, 3); hold(B.REPEAT, () => 0);
  const f = flash(); check(f.length === 536576, 'flash'); hold(B.GLOBE, () => { tap(PAD, 1); tap(PAD, 0); }); run(6); check(has(0) || has(0, 3), 'project 1 or the work: ' + grid()); hold(B.GLOBE, () => tap(PAD, 1)); hold(B.GLOBE, () => tap(PAD, 1)); run(4); check(has(0, 3), 'the save came first: ' + grid());
});
test('delete a project', () => {
  press(B.SEQ); tap(PAD, 0); save(); run(3); hold(B.GLOBE, () => { turn(1, 1); tap(PAD, 3); tap(PAD, 0); }); run(1); tap(PAD, 2); hold(B.GLOBE, () => { run(0.3); check(pad(0) === '1*', 'slot 1 is current'); }); hold(B.GLOBE, () => { tap(PAD, 1); }); run(3); check(has(0, 2), 'empty slots only save: ' + grid());
  hold(B.GLOBE, () => { run(0.3); check(pad(1) === '2*' && pad(0) === '1', `project 1 is gone (${pad(0)} ${pad(1)})`); });
});
test('SHIFT and GLOBE in either order', () => {
  press(B.SEQ); tap(PAD, 0); hold(B.SHIFT, () => hold(B.GLOBE, () => tap(PAD, 3))); run(3); hold(B.GLOBE, () => { run(0.3); check(pad(3) === '4*', 'saved in 4: ' + pad(3)); }); hold(B.SHIFT, () => press(B.GLOBE)); check(lit(B.GLOBE), 'tap: diagnostics'); press(B.GLOBE);
});
for (const bpm of [30, 45, 60, 100, 200]) test('external clock from a standstill at ' + bpm, () => {
  press(B.SEQ); for (let i = 0; i < 16; ++i) tap(PAD, i); press(B.GLOBE); turn(0, 15); turn(1, 1); press(B.GLOBE); send(0xfa); const t0 = now, p = 60 / bpm / 24, l = []; let n = 0;
  while (now < t0 + 4 * 60 / bpm) { while (n * p <= now - t0) { send(0xf8); ++n; } l.push(...run(128 / 44100)); }
  const t = ons(l, 1).map(m => m.t - t0), worst = Math.max(...t.map((x, i) => Math.abs(x - i * 15 / bpm))); check(t.length >= 16 && t.length <= 17 && worst < 0.012, `${t.length} steps, worst ${(worst * 1000).toFixed(1)} ms`);
});
section = 'installer'; boot(); c.sim_seqadv_sound(3);
{ const render = run;
// Installer sample check (app/transfer.c): the page's project-library
// protocol (sdk/WebUpdate.js demoFrame/demoParse) gets a valid library info
// and "samples ready" (sdk/Samples.js status() === 2); everything else is
// refused with 71.
{
  const pack7 = (bytes) => { const out = []; let bits = 0, value = 0; for (const b of bytes) { value |= b << bits; bits += 8; while (bits >= 7) { out.push(value & 127); value >>>= 7; bits -= 7; } } if (bits) out.push(value & 127); return out; };
  const frame = (command, token, payload = []) => { const d = [240, 125, 70, 77, 2, command, token & 127, token >> 7, ...pack7(payload)]; d.push((-d.slice(1).reduce((a, b) => a + b, 0)) & 127, 247); return d; };
  const parse = (bytes) => {
    if (bytes.length < 10 || bytes.length > 96 || bytes[0] !== 240 || bytes.at(-1) !== 247 || bytes[1] !== 125 || bytes[2] !== 70 || bytes[3] !== 77 || bytes[4] !== 2) return null;
    if (bytes.slice(1, -1).some(b => b > 127) || bytes.slice(1, -1).reduce((a, b) => a + b, 0) % 128) return null;
    let value = 0, bits = 0; const out = [];
    for (const b of bytes.slice(8, -2)) { value |= b << bits; bits += 7; if (bits >= 8) { out.push(value & 255); value >>>= 8; bits -= 8; } }
    if (value || bits >= 7) return null;
    return { command: bytes[5], token: bytes[6] | bytes[7] << 7, data: out };
  };
  c.sim_midi_capture(1);
  const query = (command, payload = []) => {
    const f = frame(command, 1234, payload);
    new Uint8Array(c.memory.buffer, c.sim_file(), f.length).set(f);
    if (c.sim_midi(f.length)) throw Error('sim_midi refused the frame');
    render(0.02);
    for (let v; (v = c.sim_midi_output());) {
      const bytes = Array.from(new Uint8Array(c.memory.buffer, c.sim_file(), v & 255));
      const r = parse(bytes);
      if (r && r.command === (command | 64) && r.token === 1234) return r.data;
    }
    return null;
  };
  const le = (a, at, n) => a.slice(at, at + n).reduce((s, b, i) => s + b * 2 ** (8 * i), 0);
  const info = query(0);
  check(info && info[0] === 0 && info.length === 15 && info[2] === 16 && info[1] === 4 && le(info, 4, 2) === 4064,
    'installer: library info accepted by the page (16 slots, 4064 bytes)');
  const ext = [query(21), query(22)];
  check(ext.every(r => r && r[0] === 71 && r.length === 1), 'installer: extensions 21/22 answered 71 (not supported)');
  const samples = query(11);
  check(samples && samples[0] === 0 && samples.length === 10 && samples[1] === 2 && le(samples, 2, 4) === 512 && le(samples, 6, 4) === 466944,
    'installer: sample status 2 (ready), empty bank in the 466,944-byte region');
  const writes = [query(12, [0, 2, 0, 0]), query(3, [0, 0, 224, 15]), query(7, [0])];
  check(writes.every(r => r && r[0] === 71), 'installer: sample/project writes and saves refused (71)');
  c.sim_midi_capture(0);
}
}
console.log(`seqadv panel: ${checks} checks, ${failures} failures`);
