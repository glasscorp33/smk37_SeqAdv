// SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception
// Headless smoke test of the browser simulator build on the koala-pad branch:
// it boots into KoalaPad, pads (KOALA order) and keys give note on/off on channels 1 and 2
// (read from the Web MIDI queue of web/engine/seqadv_sim.c), the screen draws.
// usage: node tests/koala/sim_smoke.js build/web/simulator.wasm
'use strict';
const fs = require('fs');
const c = new WebAssembly.Instance(new WebAssembly.Module(fs.readFileSync(process.argv[2])), {}).exports;
c._initialize();
const PAD = 3, KEY = 1;
const event = (kind, id, value) => { if (c.sim_smk37(kind, id, value)) throw Error(`sim_smk37(${kind},${id},${value}) failed`); };
const check = (ok, text) => { if (!ok) { console.error('FAIL ' + text); process.exitCode = 1; } else console.log('ok   ' + text); };
const run = blocks => { const m = []; for (let b = 0; b < blocks; ++b) { c.sim_render(); for (let v; (v = c.sim_seqadv_out() >>> 0);) m.push(v); } return m; };

c.sim_boot(1);
check(c.sim_seqadv_state() & 4, 'KoalaPad is active from boot');
c.sim_seqadv_sound(2);                                   // Web MIDI queue only
run(50);                                                 // boot reports (faders, wheels) drained
const all = [];
event(PAD, 15, 80); all.push(...run(5)); event(PAD, 15, 0); all.push(...run(5));
event(KEY, 12, 90); all.push(...run(5)); event(KEY, 12, 0); all.push(...run(5));
const has = (status, note, vel) => all.some(v => (v & 0xff) === status && ((v >> 8) & 0x7f) === note && (vel === undefined || ((v >> 16) & 0x7f) === vel));
check(has(0x90, 39, 100) && has(0x80, 39), 'pad 16 (KOALA order) -> note 39 on/off, channel 1, SOFT velocity 80 -> 100');
check(has(0x91, 60, 90) && has(0x81, 60), 'key 12 -> C4 (60) on/off, channel 2');
check(!all.some(v => (v & 0xff) === 0xf8), 'no MIDI clock');
const pixels = new Uint16Array(c.memory.buffer, c.sim_pixels(), 240 * 240);
check(pixels.subarray(4 * 240, 18 * 240).some(v => v), 'KoalaPad screen drawn');
