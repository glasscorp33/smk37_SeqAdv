// SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception
// Headless smoke test of the browser simulator build (build/web/simulator.wasm):
// it must boot straight into SeqAdv, play a pattern to MIDI out (the Web MIDI
// queue of web/engine/seqadv_sim.c) and make sound with the simulator's
// instrument; and the M2 controls must work: STEP mode, track select, mutes,
// SHIFT + pad step selection, knob CCs, the menu, RESET, LEDs, pad labels.
// usage: node tests/seqadv/sim_smoke.js build/web/simulator.wasm
'use strict';
const fs = require('fs');
const c = new WebAssembly.Instance(new WebAssembly.Module(fs.readFileSync(process.argv[2])), {}).exports;
c._initialize();
const BUTTON = 0, KEY = 1, PAD = 3, ENCODER = 4;
const KNOB_BANK = 0, OCT_UP = 5, GLOBE = 10, PARA = 13, SEQ = 15, PLAY = 16, REC = 17;
const LED = { PARA: 6, GLOBE: 7, PATCH: 8, SEQ: 11, PLAY: 12, REC: 13 };
const event = (kind, id, value) => { if (c.sim_smk37(kind, id, value)) throw Error(`sim_smk37(${kind},${id},${value}) failed`); };
const tap = (kind, id, value = 100) => { event(kind, id, value); event(kind, id, 0); };
const check = (ok, text) => { if (!ok) { console.error('FAIL ' + text); process.exitCode = 1; } else console.log('ok   ' + text); };
let peak = 0;
// Render audio blocks (128 frames at 44.1 kHz) and collect SeqAdv's MIDI out.
const render = (seconds) => {
  const messages = [];
  for (let block = 0; block < Math.round(seconds * 44100 / 128); ++block) {
    const samples = new Float32Array(c.memory.buffer, c.sim_render(), 256);
    for (const x of samples) peak = Math.max(peak, Math.abs(x));
    for (let v; (v = c.sim_seqadv_out() >>> 0);) messages.push(v);
  }
  return messages;
};
const drain = () => { const list = []; for (let v; (v = c.sim_seqadv_out() >>> 0);) list.push(v); return list; };
const leds = () => new Uint8Array(c.memory.buffer, c.sim_state(), 225).slice(168, 182);
const padLabel = (pad) => { const b = new Uint8Array(c.memory.buffer, c.sim_smk37_pad_labels() + pad * 8, 8); let s = ''; for (const x of b) { if (!x) break; s += String.fromCharCode(x); } return s; };
const ons = (list, channel) => list.filter(v => (v & 0xff) === (0x90 | channel) && ((v >> 16) & 0x7f));
const pixels = () => new Uint16Array(c.memory.buffer, c.sim_pixels(), 240 * 240);

c.sim_boot(1);
check(c.sim_seqadv_state() & 4, 'SeqAdv is active from boot (no key combination)');
c.sim_seqadv_sound(3);                                   // instrument on, Web MIDI queue on
render(0.1);
check(pixels().subarray(0, 22 * 240).some(v => v) && pixels().subarray(94 * 240, 130 * 240).some(v => v), 'TRACK screen drawn (header and knob cells)');
check(leds()[LED.PARA] === 1 && !leds()[LED.SEQ] && !leds()[LED.PLAY], 'PARA LED lit on the TRACK screen, SEQ and PLAY off');
check(padLabel(0) === 'T1*' && padLabel(8) === 'M1 ON', `TRACK pads: top row selects, bottom row mutes (labels "${padLabel(0)}", "${padLabel(8)}")`);

// STEP mode: four steps of C4 on track 1 (channel 1).
tap(BUTTON, SEQ); render(0.05);
check(leds()[LED.SEQ] === 1 && padLabel(0) === '1', 'SEQ: STEP mode, SEQ LED lit, pads are steps');
for (const pad of [0, 4, 8, 12]) tap(PAD, pad);
tap(BUTTON, PLAY);
const messages = render(2.0);
const c4 = ons(messages, 0);
const clocks = messages.filter(v => (v & 0xff) === 0xf8).length;
check((messages[0] & 0xff) === 0xfa, 'Start (FA) first');
check(c4.length === 4 && c4.every(v => ((v >> 8) & 0x7f) === 60), `4 note-ons of C4 on channel 1 in 2 s at 120 BPM (got ${c4.length})`);
check(clocks >= 94 && clocks <= 98, `MIDI clock at 24 PPQN (got ${clocks} in 2 s)`);
check(peak > 0.01, `simulator instrument audible (peak ${peak.toFixed(3)})`);
check(leds()[LED.PLAY] === 1, 'SEQ PLAY LED lit while playing');

// SHIFT + pad selects a step without toggling it; keys then set its notes.
event(BUTTON, KNOB_BANK, 1); tap(PAD, 2); event(BUTTON, KNOB_BANK, 0);
tap(KEY, 7);                                             // G3 = 55 into step 3
let list = render(2.0);
check(ons(list, 0).filter(v => ((v >> 8) & 0x7f) === 55).length === 2, 'SHIFT + pad 3, then key G3: step 3 plays G3 (twice in 2 s)');

// Back to TRACK pads; mute track 1 with bottom pad 1 (instant by default).
tap(BUTTON, SEQ); drain();
tap(PAD, 8);
list = render(1.0);
check(padLabel(8) === 'M1 OFF' && ons(list, 0).length === 0, 'bottom pad 1 mutes track 1: no notes for 1 s');
tap(PAD, 8);
list = render(1.0);
check(ons(list, 0).length >= 2, 'bottom pad 1 again: track 1 plays again');

// Track select with the top row; keys follow the selected track.
tap(PAD, 2); drain();
event(KEY, 0, 90);
list = drain();
check(list.some(v => (v & 0xffff) === (0x99 | (48 << 8))), 'top pad 3 selects T-8 DRUMS: key C3 plays on channel 10');
event(KEY, 0, 0);
tap(PAD, 0); drain();
event(KEY, 0, 90); tap(PAD, 1); event(KEY, 0, 0);
list = drain();
check(list.some(v => (v & 0xffff) === (0x80 | (48 << 8))), 'a key held while the track changes ends on its own track (channel 1)');
tap(PAD, 0);

// Knob K1 on the TRACK screen sends the S-1 template's CUTOFF (CC 74) on channel 1.
drain(); event(ENCODER, 0, 5);
list = drain();
check(list.some(v => v === ((3 << 24) | 0xb0 | (74 << 8) | (69 << 16))), 'K1 on the TRACK screen: CC 74 = 69 on channel 1');

// OCTAVE+ moves the keys up an octave.
tap(BUTTON, OCT_UP); drain();
tap(KEY, 0); list = drain();
check(list.some(v => (v & 0xffff) === (0x90 | (60 << 8))), 'OCTAVE+: key 0 plays C4');

// GLOBE menu; SHIFT + GLOBE diagnostics; REC arms.
tap(BUTTON, GLOBE); render(0.05);
check(leds()[LED.GLOBE] === 1 && !leds()[LED.PARA], 'GLOBE: menu screen, GLOBE LED lit');
tap(BUTTON, GLOBE);
event(BUTTON, KNOB_BANK, 1); tap(BUTTON, GLOBE); event(BUTTON, KNOB_BANK, 0); render(0.05);
check(!leds()[LED.GLOBE] && !leds()[LED.PARA], 'SHIFT + GLOBE: diagnostics page');
tap(BUTTON, GLOBE); tap(BUTTON, GLOBE);
tap(BUTTON, REC); render(0.05);
check(leds()[LED.REC] === 1, 'SEQ REC arms (REC LED lit)');
tap(BUTTON, REC);

// PARA held + key 3 = CHN 4 for the selected track.
event(BUTTON, PARA, 1); tap(KEY, 3); event(BUTTON, PARA, 0); drain();
tap(KEY, 0); list = drain();
check(list.some(v => (v & 0xff) === 0x93), 'PARA + key 4 (CHN 4): track 1 now plays on channel 4');

// SHIFT + top C = RESET: stop, notes off.
event(BUTTON, KNOB_BANK, 1); tap(KEY, 36); event(BUTTON, KNOB_BANK, 0);
list = drain();
check(list.some(v => (v & 0xff) === 0xfc) && list.some(v => (v & 0xffff) === (0xb3 | (123 << 8))), 'SHIFT + top C (RESET): Stop and All Notes Off');
list = render(0.5);
check(!list.some(v => (v & 0xff) === 0xf8) && !leds()[LED.PLAY], 'stopped after RESET (no clock, PLAY LED off)');
check(pixels().subarray(4 * 240, 18 * 240).some(v => v), 'SeqAdv screen drawn');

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

// Hardware report 2026-11-28: SEQ, SEQ PLAY, then PARA left the pads in STEP
// mode with both SEQ and PARA lit. PARA, SEQ and PATCH are one mode at a time.
{
  const PATCH = 12;
  event(BUTTON, PARA, 1); event(BUTTON, PARA, 0);
  tap(BUTTON, SEQ); tap(BUTTON, PLAY); render(0.2);
  event(BUTTON, PARA, 1); event(BUTTON, PARA, 0); render(0.1);
  check(leds()[LED.PARA] === 1 && !leds()[LED.SEQ] && /^T\d/.test(padLabel(0)),
    `PARA from SEQ: track pads back ("${padLabel(0)}"), PARA lit, SEQ off`);
  tap(BUTTON, PATCH); render(0.05);
  check(leds()[LED.PATCH] === 1 && !leds()[LED.PARA] && !leds()[LED.SEQ], 'PATCH: only PATCH lit');
  event(BUTTON, PARA, 1); event(BUTTON, PARA, 0); render(0.05);
  check(leds()[LED.PARA] === 1 && !leds()[LED.PATCH] && /^T\d/.test(padLabel(0)), 'PARA from PATCH: track pads, only PARA lit');
  tap(BUTTON, PLAY); render(0.05);
}
