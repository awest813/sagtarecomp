// Plays the web page's sound output against games of different speeds.
// usage: node tests/web_audio_output_test.js [shell.html]
'use strict';
const fs = require('fs');
const path = require('path');
const assert = require('assert');

const page = fs.readFileSync(process.argv[2] || path.join(__dirname, '..', 'web', 'shell.html'), 'utf8');
const source = /const workletSource = `([\s\S]*?)`;/.exec(page)[1];
let Output = null;
new Function('AudioWorkletProcessor', 'registerProcessor', source)(class {}, (name, type) => { Output = type; });

const kCapacity = 1 << 14, kBlock = 128, kVblank = 800;
const header = +/base \+ (\d+), this\.capacity/.exec(page)[1];

// The game writes one vblank of a 440 Hz tone at a time, paced like host/web.cpp.
// Holes stop it for a while: at, length and every how many frames again.
function play(speed, seconds, hole, song) {
  const buffer = new SharedArrayBuffer(header + kCapacity * 4);
  const ring = new Uint32Array(buffer, 0, header / 4), samples = new Int16Array(buffer, header);
  ring[2] = kCapacity;
  const output = new Output({ processorOptions: { buffer, base: 0 } });
  const tone = (n) => Math.round(12000 * Math.sin(n * 2 * Math.PI * 440 / 48000));
  const heard = [];
  let next = 0, made = 0, target = 48, gaps = 0, changed = -1e9, late = 0, hold = 0;
  const from = 48000;
  let silences = 0, dry = 0;
  for (let now = 0; now < seconds * 48000; now += kBlock) {
    while (now >= next && now >= hold && ((ring[0] - ring[1]) >>> 0) < (target + 28) * 48) {
      for (let i = 0; i < kVblank; ++i, ++made) {
        const at = (ring[0] + i) & (kCapacity - 1);
        samples[at * 2] = samples[at * 2 + 1] = song ? song[made % song.length] : tone(made);
      }
      ring[0] += kVblank;
      if (ring[4] !== gaps) {
        if (now - changed > 12000) target = Math.min(target + 16, 112);
        gaps = ring[4];
        changed = now;
      }
      ring[5] = target * 48;
      const queued = ((ring[0] - ring[1]) >>> 0) / 48;
      const period = kVblank + Math.max(-1.5, Math.min(2.5, (queued - target) * 0.08)) * 48;
      next = Math.max(next + Math.max(period, kVblank / speed), now - 7200);
    }
    if (hole && now >= hole.at + late && now < hole.at + late + kBlock) {
      hold = now + hole.length;
      if (hole.every) late += hole.every;
    }
    if (now === Math.ceil(from / kBlock) * kBlock) { silences = ring[7]; dry = ring[4]; }
    const left = new Float32Array(kBlock), right = new Float32Array(kBlock);
    output.process([], [[left, right]]);
    if (now >= from) heard.push(...left);
  }
  assert.strictEqual(ring[6], Math.ceil(seconds * 48000 / kBlock) * kBlock, 'the count of frames played');
  let crossings = 0, jump = 0, quiet = 0, still = 0;
  for (let i = 1; i < heard.length; ++i) {
    if (heard[i - 1] < 0 && heard[i] >= 0) ++crossings;
    jump = Math.max(jump, Math.abs(heard[i] - heard[i - 1]));
    still = Math.abs(heard[i]) < 0.005 ? still + 1 : 0;
    quiet = Math.max(quiet, still);
  }
  return { silences: ring[7] - silences, dry: ring[4] - dry, tone: crossings / (heard.length / 48000), jump, quiet, heard, repeated: ring[6] - ring[1] };
}

const show = ({ silences, dry, tone, jump, quiet }) => ({ silences, dry, tone: +tone.toFixed(2), jump: +jump.toFixed(4), quiet });
const kRain = { at: 60000, length: 2400, every: 14400 }; // San Fierro on a slow graphics chip
if (process.argv[3] === '--report') {
  for (const speed of [1, 0.97, 0.9, 0.8, 0.7, 0.6]) console.log(speed, show(play(speed, 11)));
  for (const ms of [30, 60, 90, 150, 400]) console.log(ms + ' ms hole', show(play(1, 11, { at: 240000, length: ms * 48 })));
  console.log('holes at 0.9', show(play(0.9, 11, kRain)));
  process.exit(0);
}

const kStep = 0.0225; // the steepest the tone itself gets, and a little
const full = play(1, 11);
assert.strictEqual(full.dry, 0, 'full speed: the queue ran dry');
const start = full.heard.findIndex((v) => v !== 0);
const known = new Map();
for (let n = 0; n < 4800; ++n) known.set(Math.round(12000 * Math.sin(n * 2 * Math.PI * 440 / 48000)) + ',' + Math.round(12000 * Math.sin((n + 1) * 2 * Math.PI * 440 / 48000)), n);
const first = known.get(full.heard[start] * 32768 + ',' + full.heard[start + 1] * 32768);
assert.ok(first !== undefined, 'full speed: samples the game did not make');
for (let i = start; i < full.heard.length; ++i)
  assert.strictEqual(full.heard[i] * 32768, Math.round(12000 * Math.sin((first + i - start) * 2 * Math.PI * 440 / 48000)) + 0, 'full speed: sample ' + i + ' is not the one the game made');
for (const [name, run] of [['a 30 ms hole', play(1, 11, { at: 240000, length: 1440 })], ['a 60 ms hole', play(1, 11, { at: 240000, length: 2880 })],
                           ...[0.97, 0.9, 0.8, 0.7].map((speed) => ['at ' + speed + ' of full speed', play(speed, 11)]), ['holes at 0.9 of full speed', play(0.9, 11, kRain)]]) {
  assert.strictEqual(run.silences, 0, name + ': silence');
  assert.ok(run.quiet < 48, name + ': ' + run.quiet + ' quiet frames in a row');
  assert.ok(Math.abs(run.tone - 440) < 2, name + ': the tone is ' + run.tone + ' Hz, not 440');
  assert.ok(run.jump < kStep, name + ': a click of ' + run.jump);
}
const long = play(1, 11, { at: 240000, length: 24000 });
assert.strictEqual(long.silences, 1, 'half a second without sound is one silence');
assert.ok(long.jump < kStep, 'half a second without sound: a click of ' + long.jump);
console.log('ok');
