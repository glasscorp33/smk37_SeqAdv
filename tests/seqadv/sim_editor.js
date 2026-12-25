// SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception
// The editor protocol end to end: the protocol script of web/editor/index.html
// (the very code the page runs) against the simulator build of the firmware.
// docs/seqadv/M3-editor-protocol.md.
// usage: node tests/seqadv/sim_editor.js build/web/simulator.wasm [fuzz frames]
'use strict';
const fs = require('fs');
const path = require('path');
const html = fs.readFileSync(path.join(__dirname, '../../web/editor/index.html'), 'utf8');
const script = /<script id="protocol">([\s\S]*?)<\/script>/.exec(html)[1];
const holder = { exports: null };
new Function('module', script)(holder);
const SQ = holder.exports;
const { CMD, OBJECT } = SQ;

const wasm = new WebAssembly.Module(fs.readFileSync(process.argv[2]));
const instance = () => { const x = new WebAssembly.Instance(wasm, {}).exports; x._initialize(); return x; };
let c = instance();
const FLASH = 69632 + 466944;
const FUZZ = +(process.argv[3] || 24000);
let checks = 0, failed = 0;
const check = (ok, text) => { ++checks; if (!ok) { ++failed; console.log('FAIL ' + text); process.exitCode = 1; } else console.log('ok   ' + text); };
const same = (a, b) => a.length === b.length && a.every((x, i) => x === b[i]);

// ---- The simulator as a MIDI device ----
let inbox = [];                 // editor replies: {port, bytes}
let others = [];                // every other captured message
let biggest = 0, blocks = 0;
const drain = () => {
  for (let v; (v = c.sim_midi_output());) {
    const bytes = new Uint8Array(c.memory.buffer, c.sim_file(), v & 255).slice();
    if (bytes[0] === 0xf0) { inbox.push({ port: v >> 8 & 3, bytes }); biggest = Math.max(biggest, bytes.length); }
    else if ((v >> 8 & 3) === 1) others.push(bytes[0]);
  }
  while (c.sim_seqadv_out() >>> 0);
};
const render = (seconds) => {
  for (let i = Math.ceil(seconds * 44100 / 128); i > 0; --i) { c.sim_render(); ++blocks; drain(); }
};
const deliver = (bytes, source = 1) => {
  new Uint8Array(c.memory.buffer, c.sim_file(), bytes.length).set(bytes);
  const r = c.sim_midi_from(source, bytes.length);
  drain();
  return r;
};
const boot = (clear) => { c.sim_boot(clear); c.sim_midi_capture(1); c.sim_seqadv_sound(2); inbox = []; others = []; render(0.1); };
// Power off and on: fresh RAM, the same flash.
const restart = () => {
  const flash = new Uint8Array(c.memory.buffer, c.sim_flash(), FLASH).slice();
  c = instance();
  new Uint8Array(c.memory.buffer, c.sim_flash(), FLASH).set(flash);
  boot(0);
};
const tapButton = (id) => { c.sim_smk37(0, id, 100); c.sim_smk37(0, id, 0); drain(); };
const PLAY = 16, FX = 14;

// The page's Link, talking to the simulator.
let sent = 0;
const link = new SQ.Link((frame) => {
  ++sent;
  setImmediate(() => {
    inbox = [];
    deliver(frame);
    for (let i = 0; i < 4000 && !inbox.length; ++i) render(0.003);
    for (const m of inbox.splice(0)) link.receive(m.bytes);
  });
}, { timeout: 200, tries: 2 });

// One raw request without retries: the reply's data (status first), or null.
let token = 0;
const raw = (cmd, data, { source = 1, wait = 0.05, t = (token = (token + 1) & 127) } = {}) => {
  inbox = [];
  deliver(SQ.frame(cmd, t, data), source);
  for (let s = 0; s < wait && !inbox.length; s += 0.01) render(0.01);
  const m = inbox.shift();
  const r = m && SQ.parse(m.bytes);
  return r && r.cmd === (cmd | 0x40) && r.token === t ? r.data : null;
};
const writeData = (object, a, b, total, offset, part) => [object, a, b, ...SQ.le32(total), ...SQ.le32(offset), ...part];
const status = async (promise) => { try { await promise; return 0; } catch (e) { return e.status; } };

const readPattern = (t, s) => link.read(OBJECT.PATTERN, t, s);
const readInstrument = (t) => link.read(OBJECT.INSTRUMENT, t, 0);
const readProject = () => link.read(OBJECT.PROJECT, 0, 0);
const note = (step, n, more = {}) => ({ step, note: n, velocity: 100, gate: 24, nudge: 0, ratchet: 1, cond: 100, ...more });

function bigPattern(steps, notes, shift = 0) {
  const p = { length: steps, rate: 24, notes: [], locks: [] };
  for (let s = 0; s < steps; ++s) for (let n = 0; n < notes; ++n) p.notes.push(note(s, 30 + n * 3 + shift, { velocity: 1 + (s + n) % 127 }));
  return p;
}

// The installer's sample check (tests/seqadv/sim_smoke.js has all of it).
function installerAnswers() {
  const frame = (command) => { const d = [240, 125, 70, 77, 2, command, 82, 9]; d.push(-d.slice(1).reduce((a, b) => a + b, 0) & 127, 247); return d; };
  return [[0, 0], [11, 0], [21, 71], [6, 0]].every(([command, expect]) => {
    inbox = [];
    deliver(frame(command));
    render(0.05);
    const m = inbox.find((x) => x.bytes[2] === 70 && x.bytes[5] === (command | 64));
    return !!m && (m.bytes[8] & 127) === (expect & 127);
  });
}

(async () => {
  boot(1);

  // ---- HELLO and finding the port ----
  const info = await link.hello();
  check(info.version === 1 && info.tracks === 16 && info.sequences === 16 && info.steps === 128 && info.controls === 36 &&
    info.block === SQ.PROJECT_BLOCK && !info.running && info.freeEvents === 12288, 'HELLO: ' + JSON.stringify(info));
  {
    const input = { name: 'SMK-37', onmidimessage: null }, deaf = { name: 'other in', onmidimessage: null };
    const dumb = { name: 'Some synth', send: () => {} };
    const smk = { name: 'SINCO', send: (f) => setImmediate(() => { inbox = []; deliver(f); render(0.02); for (const m of inbox.splice(0)) if (input.onmidimessage) input.onmidimessage({ data: m.bytes }); }) };
    const found = await SQ.findDevice([deaf, input], [dumb, smk], 100);
    check(found && found.output === smk && found.input === input && deaf.onmidimessage === null, 'findDevice picks the answering output and its input');
    check(await SQ.findDevice([deaf], [dumb], 30) === null, 'findDevice: no answer gives null');
  }

  // ---- Templates against the firmware's own defaults ----
  for (const [t, key, name] of [[0, 's1', 'S-1'], [5, 'p6gran', 'P-6 granular'], [6, 'generic', 'generic'], [2, 't8drums', 'T-8 (notes only)']]) {
    const x = SQ.decodeInstrument(await readInstrument(t));
    const y = SQ.applyTemplate(x, key);
    check(x.template === y.template && JSON.stringify(x.controls) === JSON.stringify(y.controls), 'template ' + name + ' equals the firmware\'s');
  }

  // ---- Pattern round trip ----
  const rich = { length: 32, rate: 24, locks: [
      { step: 0, slot: 0, value: 10, offset: 0, revert: 1 }, { step: 0, slot: 0, value: 20, offset: 12, revert: 0 },
      { step: 0, slot: 36, value: 99, offset: 95, revert: 0 }, { step: 7, slot: 39, value: 127, offset: 3, revert: 0 }],
    notes: [note(0, 60, { nudge: -24, ratchet: 4 }), note(0, 64, { gate: 255, cond: 0 }), note(5, 0, { velocity: 1, gate: 97, cond: 117 }),
      note(31, 127, { velocity: 127, nudge: 23 }), note(100, 50)] };
  const richBytes = SQ.encodePattern(rich);
  check(same(await readPattern(0, 0), [16, 24, 0, 0]), 'an empty pattern reads as 16 steps of 1/16');
  await link.write(OBJECT.PATTERN, 0, 0, richBytes);
  check(same(await readPattern(0, 0), richBytes), 'pattern with locks, nudge, ratchet, conditions and hidden notes: byte exact');
  check(JSON.stringify(SQ.decodePattern(richBytes).notes) === JSON.stringify(rich.notes), 'page decodes what it encoded');

  const big = SQ.encodePattern(bigPattern(128, 16));
  await link.write(OBJECT.PATTERN, 3, 2, big);
  check(same(await readPattern(3, 2), big), `large pattern (${(big.length - 4) / 7} events, ${big.length} bytes): byte exact`);
  tapButton(FX); render(0.1);
  check(same(await readPattern(3, 2), [16, 24, 0, 0]), 'a pattern write is one undo entry on the SMK (FX)');
  tapButton(FX); render(0.1);
  check(same(await readPattern(3, 2), big), 'FX again redoes it');
  await link.write(OBJECT.PATTERN, 3, 2, Uint8Array.from([64, 12, 0, 0]));
  check(same(await readPattern(3, 2), [64, 12, 0, 0]), 'an empty pattern with another length and rate can be written');

  // ---- Instrument round trip, patterns untouched ----
  await link.write(OBJECT.PATTERN, 6, 5, SQ.encodePattern(bigPattern(16, 3)));
  const before = [await readPattern(0, 0), await readPattern(6, 5)];
  const original = await readInstrument(6);
  for (const [key, channel, drum, base, cutoff, fader] of [['battalion', 1, true, 48, 74, 7], ['battdrum', 2, false, undefined, 74, 7], ['battpat', 12, true, 60, null, null]]) {
    const t = SQ.TEMPLATES.find((e) => e.key === key), y = SQ.applyTemplate(SQ.decodeInstrument(original), key), z = SQ.decodeInstrument(SQ.encodeInstrument(y));
    const used = z.controls.filter((k) => k.cc !== null).map((k) => k.cc);
    check(z.name === t.set.name && z.channel === channel && z.usb && !z.din && z.drum === drum && (base === undefined || z.padBase === base) &&
          z.controls[0].cc === cutoff && z.controls[32].cc === fader && new Set(used).size === used.length, `template ${key}: name, channel, USB only, every CC once`);
  }
  const wanted = SQ.applyTemplate(SQ.decodeInstrument(original), 's1');
  Object.assign(wanted, { name: 'Bass 12chars', channel: 16, din: false, usb: true, ble: true, drum: true, follow: false, colour: 15, padBase: 127 });
  wanted.controls[0] = { label: 'MyCutoff', cc: 127, value: 3 };
  wanted.controls[35] = { label: '', cc: null, value: 0 };
  await link.write(OBJECT.INSTRUMENT, 6, 0, SQ.encodeInstrument(wanted));
  const got = await readInstrument(6);
  check(same(got, SQ.encodeInstrument(wanted)), 'instrument: all fields round trip');
  check(same(await readPattern(0, 0), before[0]) && same(await readPattern(6, 5), before[1]), 'instrument writes leave the sequences as they are');
  check(JSON.stringify(SQ.instrumentFromJson(SQ.instrumentToJson(wanted))) === JSON.stringify(wanted), 'instrument .json file round trip');

  // ---- Invalid content ----
  const badInstrument = (at, value) => { const b = got.slice(); b[at] = value; return status(link.write(OBJECT.INSTRUMENT, 6, 0, b)); };
  const bad = [[0, 7], [0, 200], [12, 65], [13, 16], [14, 8], [15, 8], [16, 16], [17, 128], [18, 4], [19, 1], [27, 128], [28, 128]];
  let refused = 0;
  for (const [at, value] of bad) refused += await badInstrument(at, value) === 1;
  check(refused === bad.length && same(await readInstrument(6), got), `invalid instrument fields refused (${refused}/${bad.length}), nothing changed`);
  const patternCases = {
    'length 0': [0, 24, 0, 0], 'length 129': [129, 24, 0, 0], 'rate 25': [16, 25, 0, 0], 'count without events': [16, 24, 1, 0],
    'velocity 0': [16, 24, 1, 0, 0, 60, 0, 24, 32, 100, 0], 'step 128': [16, 24, 1, 0, 128, 60, 100, 24, 32, 100, 0],
    'note 168': [16, 24, 1, 0, 0, 168, 100, 24, 0, 0, 0], 'condition 118': [16, 24, 1, 0, 0, 60, 100, 24, 32, 118, 0],
    'nudge out of range': [16, 24, 1, 0, 0, 60, 100, 24, 60, 100, 0],
    'same note twice': [16, 24, 2, 0, 0, 60, 100, 24, 32, 100, 0, 0, 60, 90, 24, 32, 100, 0],
    'unsorted steps': [16, 24, 2, 0, 3, 60, 100, 24, 32, 100, 0, 2, 61, 100, 24, 32, 100, 0],
    'lock after note': [16, 24, 2, 0, 0, 60, 100, 24, 32, 100, 0, 0, 128, 5, 0, 0, 1, 0],
    '17 notes in a step': SQ.encodePattern(bigPattern(1, 17)),
  };
  for (const [name, bytes] of Object.entries(patternCases)) {
    const r = await status(link.write(OBJECT.PATTERN, 0, 0, Uint8Array.from(bytes)));
    check(r === 1 && same(await readPattern(0, 0), richBytes), `invalid pattern (${name}) refused, previous content kept`);
  }

  // ---- Frames: damaged, truncated, out of order ----
  const good = SQ.frame(CMD.HELLO, 5, []);
  const broken = (bytes) => { inbox = []; deliver(bytes); render(0.05); return inbox.length === 0; };
  check(broken(Uint8Array.from(good, (b, i) => i === good.length - 2 ? b ^ 1 : b)), 'wrong check byte: no answer');
  check([...Array(good.length - 5).keys()].every((n) => broken(Uint8Array.from([...good.slice(0, n + 4), 0xf7]))), 'truncated frames: no answer');
  check(raw(CMD.HELLO, []) !== null, 'still answers HELLO');
  check(raw(9, [])[0] === 1 && raw(CMD.READ, [4, 0, 0, 0, 0, 0, 0])[0] === 1 && raw(CMD.READ, [1, 16, 0, 0, 0, 0, 0])[0] === 1 &&
    raw(CMD.READ, [2, 0, 16, 0, 0, 0, 0])[0] === 1 && raw(CMD.WRITE, [2, 0, 0])[0] === 1, 'unknown command, object, track, sequence: invalid');
  check(raw(CMD.READ, [3, 0, 0, ...SQ.le32(91)])[0] === 4, 'READ that does not start at 0: sequence error');
  check(raw(CMD.WRITE, writeData(2, 0, 0, 704, 501, new Array(203).fill(0)))[0] === 4, 'WRITE that does not start at 0: sequence error');

  // ---- Aborted pattern writes ----
  const other = SQ.encodePattern(bigPattern(64, 4, 1));           // 1796 bytes
  const first = writeData(2, 0, 0, other.length, 0, other.slice(0, 501));
  const second = writeData(2, 0, 0, other.length, 501, other.slice(501, 1002));
  check(raw(CMD.WRITE, first)[0] === 0, 'first part of a pattern accepted');
  render(4);
  check(same(await readPattern(0, 0), richBytes), 'pattern write not completed within 3 s: undone');
  tapButton(FX); render(0.1);
  check(same(await readPattern(0, 0), richBytes), 'and FX does not bring the half back');
  // The panel is used while a pattern arrives: the player wins, nothing is mixed.
  raw(CMD.WRITE, first); c.sim_smk37(0, FX, 100); c.sim_smk37(0, FX, 0); render(0.1);
  check(raw(CMD.WRITE, second)[0] === 4 && same(await readPattern(0, 0), richBytes), 'FX during a write: old pattern back, the rest refused');
  raw(CMD.WRITE, first); tapButton(15); c.sim_smk37(3, 1, 100); render(0.03); c.sim_smk37(3, 1, 0); render(0.1); tapButton(13); render(4);
  { const now = SQ.decodePattern(await readPattern(0, 0)); check(now.notes.length === rich.notes.length + 1, `a step during a write: old pattern plus that step (${now.notes.length})`); }
  tapButton(FX); render(0.1);
  check(same(await readPattern(0, 0), richBytes), 'and FX undoes just the step');
  tapButton(17); tapButton(PLAY); render(0.3);
  check(raw(CMD.WRITE, writeData(2, 5, 3, other.length, 0, other.slice(0, 501)))[0] === 2, 'no pattern write during a take');
  tapButton(PLAY); tapButton(17); render(0.2);
  raw(CMD.WRITE, first);
  check(raw(CMD.WRITE, writeData(2, 0, 0, other.length, 1002, other.slice(1002, 1503)))[0] === 4 && same(await readPattern(0, 0), richBytes),
    'skipped part: sequence error, previous content');
  raw(CMD.WRITE, first);
  check(same(await readPattern(0, 0), richBytes), 'a read in between starts over: the half-written pattern is undone');
  raw(CMD.WRITE, first);
  await link.write(OBJECT.PATTERN, 1, 0, SQ.encodePattern(bigPattern(4, 1)));
  check(same(await readPattern(0, 0), richBytes), 'another write at offset 0 also undoes it');

  // Lost replies: the same frame again is answered, not applied twice.
  const r1 = raw(CMD.WRITE, first, { t: 90 }), r1b = raw(CMD.WRITE, first, { t: 90 });
  const r2 = raw(CMD.WRITE, second, { t: 91 }), r2b = raw(CMD.WRITE, second, { t: 91 });
  for (let at = 1002; at < other.length; at += 501) raw(CMD.WRITE, writeData(2, 0, 0, other.length, at, other.slice(at, at + 501)));
  check(same(r1, r1b) && same(r2, r2b) && same(await readPattern(0, 0), other), 'repeated frames: same answer, content correct');
  await link.write(OBJECT.PATTERN, 0, 0, richBytes);

  // ---- Project round trip ----
  const project = await readProject();
  const about = SQ.describeProject(project);
  check(project[0] === 1 && about.tempo === 120 && about.names[6] === 'Bass 12chars', `project read: ${project.length} bytes, ${about.notes} notes`);
  await link.write(OBJECT.PATTERN, 0, 0, other);
  await link.write(OBJECT.INSTRUMENT, 6, 0, original);
  await link.write(OBJECT.PATTERN, 9, 9, big);
  const changed = await readProject();
  check(!same(changed, project), 'project differs after edits');
  await link.write(OBJECT.PROJECT, 0, 0, project);
  check(same(await readProject(), project), 'project write: read back byte exact');
  render(8);
  restart();
  check(same(await readProject(), project), 'the written project is autosaved and survives a restart');

  // ---- Project write refused while running ----
  tapButton(PLAY); render(0.2);
  check((await link.hello()).running, 'playing');
  check(await status(link.write(OBJECT.PROJECT, 0, 0, changed)) === 2, 'project write while playing: busy');
  const playing = await readProject();
  tapButton(PLAY); render(0.2);
  check(same(playing, project) && same(await readProject(), project), 'project read works while playing; nothing was changed');

  // ---- Aborted project writes ----
  // Unsaved work first: it must be what comes back.
  await link.write(OBJECT.PATTERN, 2, 3, SQ.encodePattern(bigPattern(8, 2)));
  const work = await readProject();
  const part = (bytes, offset) => writeData(3, 0, 0, bytes.length, offset, bytes.slice(offset, offset + 501));
  const start = (bytes, parts) => {
    for (let i = 0; i < parts; ++i) {
      const r = raw(CMD.WRITE, part(bytes, i * 501), { wait: 5 });
      if (!r || r[0]) return false;
    }
    return true;
  };
  check(start(changed, 20), '20 parts of a project written');
  render(4);
  check(same(await readProject(), work), 'project write abandoned: the work saved just before is back');
  check(start(changed, 3) && raw(CMD.WRITE, part(changed, 2505))[0] === 4 && same(await readProject(), work), 'skipped part: old project back');
  const corrupt = changed.slice(); corrupt[SQ.PROJECT_BLOCK] ^= 1;          // "SQPJ"
  check(await status(link.write(OBJECT.PROJECT, 0, 0, corrupt)) === 1 && same(await readProject(), work), 'wrong magic: invalid, old project back');
  const short = changed.slice(0, changed.length - 6);
  check(await status(link.write(OBJECT.PROJECT, 0, 0, short)) === 1 && same(await readProject(), work), 'incomplete stream: invalid, old project back');
  const version = changed.slice(); version[0] = 2;
  check(await status(link.write(OBJECT.PROJECT, 0, 0, version)) === 1 && same(await readProject(), work), 'other block version: invalid');
  check(start(changed, 20), 'writing again');
  tapButton(PLAY); render(0.3);
  check(!(await link.hello()).running && raw(CMD.WRITE, part(changed, 20 * 501))[0] === 4, 'PLAY during a project write ends it, stopped');
  check(same(await readProject(), work), 'and the old project is back');
  check(start(changed, 20), 'writing once more, then power off');
  render(1);
  restart();
  check(same(await readProject(), work), 'power cut in the middle of a project write: old project after restart');
  // Out-of-range bytes in the block are brought into range, never used raw.
  const wild = work.slice();
  wild.fill(255, 1, 56);
  wild[PROJECT_NAME_AT()] = 7;
  await link.write(OBJECT.PROJECT, 0, 0, wild);
  const tamed = await readProject();
  check(tamed[9] <= 4 && tamed[22] < 16 && tamed[24] >= 1 && tamed[24] < 32 && tamed[PROJECT_NAME_AT()] === 95,
    'out-of-range settings and labels are clamped');
  render(1);
  await link.write(OBJECT.PROJECT, 0, 0, work);

  // ---- Ports, full queues, the installer ----
  inbox = [];
  deliver(SQ.frame(CMD.HELLO, 1, []), 2);
  render(0.05);
  check(inbox.length === 1 && inbox[0].port === 2, 'the reply goes to the port the request came from (BLE)');
  c.sim_midi_ports(7, 2);
  inbox = []; deliver(SQ.frame(CMD.HELLO, 2, [])); render(0.2);
  const none = inbox.length;
  c.sim_midi_ports(7, 0); render(0.05);
  check(none === 0 && inbox.length === 1, 'a full output queue: the reply is sent on a later pass');
  check(installerAnswers(), 'installer sample check answered');
  raw(CMD.WRITE, first);
  check(installerAnswers(), 'installer sample check answered during a transfer');
  render(4);
  check(same(await readPattern(0, 0), richBytes), 'transfer then undone as usual');

  // ---- Playing while the editor writes ----
  await link.write(OBJECT.PATTERN, 0, 0, SQ.encodePattern({ length: 16, rate: 24, locks: [], notes: [0, 4, 8, 12].map((s) => note(s, 60)) }));
  render(8);
  restart();
  tapButton(PLAY);
  check((await link.hello()).running, 'playing again');
  others = [];
  await link.write(OBJECT.PATTERN, 8, 0, big);
  await link.write(OBJECT.PATTERN, 8, 0, richBytes);
  others = [];
  const from = blocks;
  for (let i = 0; i < 20; ++i) { render(0.05); await link.write(OBJECT.PATTERN, 8, 1, other); render(0.05); }
  const clocks = others.filter((b) => b === 0xf8).length;
  const seconds = (blocks - from) * 128 / 44100, expected = Math.round(seconds * 48);
  check(Math.abs(clocks - expected) <= 2 && same(await readPattern(8, 0), richBytes),
    `writing while playing: ${clocks} clocks in ${seconds.toFixed(2)} s of simulated time (${expected} expected at 120 BPM), content correct`);
  tapButton(PLAY); render(0.2);

  // ---- Demo device ----
  const demo = SQ.demoLink();
  await demo.hello();
  await demo.write(OBJECT.PATTERN, 1, 1, big);
  check(same(await demo.read(OBJECT.PATTERN, 1, 1), big) && SQ.decodeInstrument(await demo.read(OBJECT.INSTRUMENT, 0, 0)).name === 'S-1 #1',
    'demo device speaks the protocol');

  // ---- Fuzz ----
  let seed = 0x1234567;
  const random = (n) => { seed ^= seed << 13; seed >>>= 0; seed ^= seed >>> 17; seed ^= seed << 5; seed >>>= 0; return seed % n; };
  const templates = () => {
    const kind = random(8);
    if (kind === 0) return [CMD.HELLO, []];
    if (kind === 1) return [CMD.READ, [1 + random(3), random(17), random(2), ...SQ.le32(random(3) ? 0 : 91 * random(5))]];
    if (kind === 2) return [CMD.WRITE, writeData(1, random(16), 0, 379, 0, got)];
    if (kind === 3) return [CMD.WRITE, writeData(2, random(2) * random(16), 0, other.length, random(2) * 501, other.slice(0, 501))];
    if (kind === 4) return [CMD.WRITE, writeData(2, random(16), random(16), richBytes.length, 0, richBytes)];
    if (kind === 5) return [CMD.WRITE, writeData(3, 0, 0, work.length, random(3) * 501, work.slice(0, 501))];
    if (kind === 6) return [CMD.WRITE, Array.from({ length: random(512) }, () => random(256))];
    return [random(128), Array.from({ length: random(40) }, () => random(256))];
  };
  let trapped = null, answered = 0;
  try {
    for (let i = 0; i < FUZZ; ++i) {
      const mode = random(5);
      let f;
      if (mode === 0) f = [0xf0, ...Array.from({ length: 1 + random(700) }, () => random(random(8) ? 128 : 256)), 0xf7];
      else if (mode === 1) f = [0xf0, 0x7d, 0x53, 0x51, 1, ...Array.from({ length: 2 + random(600) }, () => random(128)), 0xf7];
      else {
        const [cmd, data] = templates();
        if (mode >= 3 && data.length) for (let k = 1 + random(4); k; --k) data[random(data.length)] = random(256);
        f = Array.from(SQ.frame(cmd, random(128), data));
        if (mode === 4) {       // damage the frame itself, sometimes with a correct check
          for (let k = 1 + random(3); k; --k) f[1 + random(f.length - 2)] = random(128);
          if (random(2)) f.splice(1 + random(f.length - 2), 1 + random(20));
          if (random(2) && f.length > 8) f[f.length - 2] = -f.slice(1, -2).reduce((a, b) => a + b, 0) & 127;
        }
      }
      if (f.length > 1024) f = f.slice(0, 1023).concat(0xf7);
      if (f.length > 3) deliver(Uint8Array.from(f), random(3));
      answered += inbox.splice(0).length;
      if (!random(20)) render(0.01);
      if (!random(3000)) render(3.5);
      if (!random(1500)) { tapButton(PLAY); render(0.02); }
      others.length = 0;
    }
  } catch (e) { trapped = e; }
  check(!trapped, `${FUZZ} random and damaged frames, no crash (${answered} answered)` + (trapped ? ': ' + trapped.stack : ''));
  render(4);
  if ((await link.hello()).running) { tapButton(PLAY); render(0.5); }
  const after = await readProject();
  let valid = true;
  try { SQ.describeProject(after); } catch (e) { valid = false; }
  check(valid, 'after the fuzz: project reads back complete');
  await link.write(OBJECT.PROJECT, 0, 0, project);
  check(same(await readProject(), project) && installerAnswers(), 'after the fuzz: a project write works, installer answered');
  check(biggest <= 128, `largest reply frame ${biggest} bytes (limit 128)`);

  console.log(`${checks - failed}/${checks} checks passed, ${sent} requests through the page's Link`);
  process.exit(failed ? 1 : 0);

  function PROJECT_NAME_AT() { return 56 + 16; }          // first label of track 1
})().catch((e) => { console.log('FAIL ' + e.stack); process.exit(1); });
