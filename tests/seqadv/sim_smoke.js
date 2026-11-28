// SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception
// Headless smoke test of the browser simulator build (build/web/simulator.wasm):
// it must boot straight into SeqAdv, play a pattern to MIDI out (the Web MIDI
// queue of web/engine/seqadv_sim.c) and make sound with the simulator's
// instrument. usage: node tests/seqadv/sim_smoke.js build/web/simulator.wasm
'use strict';
const fs = require('fs');
const c = new WebAssembly.Instance(new WebAssembly.Module(fs.readFileSync(process.argv[2])), {}).exports;
c._initialize();
const BUTTON = 0, PAD = 3, PLAY = 16;
const event = (kind, id, value) => { if (c.sim_smk37(kind, id, value)) throw Error(`sim_smk37(${kind},${id},${value}) failed`); };
const check = (ok, text) => { if (!ok) { console.error('FAIL ' + text); process.exitCode = 1; } else console.log('ok   ' + text); };

c.sim_boot(1);
check(c.sim_seqadv_state() & 4, 'SeqAdv is active from boot (no key combination)');
c.sim_seqadv_sound(3);                                   // instrument on, Web MIDI queue on
for (const pad of [0, 4, 8, 12]) { event(PAD, pad, 100); event(PAD, pad, 0); }
event(BUTTON, PLAY, 1); event(BUTTON, PLAY, 0);
const messages = []; let peak = 0;
for (let block = 0; block < 690; ++block) {             // 690 x 128 frames = 2.0 s at 44.1 kHz
  const samples = new Float32Array(c.memory.buffer, c.sim_render(), 256);
  for (const x of samples) peak = Math.max(peak, Math.abs(x));
  for (let v; (v = c.sim_seqadv_out() >>> 0);) messages.push(v);
}
const ons = messages.filter(v => (v & 0xf0) === 0x90 && ((v >> 16) & 0x7f));
const clocks = messages.filter(v => (v & 0xff) === 0xf8).length;
check((messages[0] & 0xff) === 0xfa, 'Start (FA) first');
check(ons.length === 4 && ons.every(v => ((v >> 8) & 0x7f) === 60), `4 note-ons of C4 in 2 s at 120 BPM (got ${ons.length})`);
check(clocks >= 94 && clocks <= 98, `MIDI clock at 24 PPQN (got ${clocks} in 2 s)`);
check(peak > 0.01, `simulator instrument audible (peak ${peak.toFixed(3)})`);
const pixels = new Uint16Array(c.memory.buffer, c.sim_pixels(), 240 * 240);
check(pixels.subarray(4 * 240, 18 * 240).some(v => v), 'SeqAdv screen drawn');
