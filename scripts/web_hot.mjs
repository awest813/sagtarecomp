#!/usr/bin/env node
// Finds which translated functions a game spends its time in, and which kinds of batches it draws the
// most, for the page to have both optimized early.
//
// usage: node scripts/web_hot.mjs <game> <url>... [--seconds n] [--chrome path]
//
// Plays each address of a served web build in Chrome, forward held down, and writes the functions it
// caught running to games/<game>/hot.txt, busiest first. The next web build ships that list: while the
// launcher is up, the page calls those functions until the browser optimizes them, which it would
// otherwise do in the first half minute of play. The lines that begin with "draw" are the batches most
// of the places have in common; the renderer makes the pipelines for them while the game loads.
// Saved states next to the page make good starting points: http://localhost:8080/?nocard&state=town.state
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const args = process.argv.slice(2);
const option = (name, otherwise) => {
  const at = args.indexOf(name);
  return at < 0 ? otherwise : args.splice(at, 2)[1];
};
const seconds = Number(option('--seconds', 12));
const chrome = option('--chrome', [
  'C:/Program Files/Google/Chrome/Application/chrome.exe',
  '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
  '/usr/bin/google-chrome',
  '/usr/bin/chromium',
].find((file) => fs.existsSync(file)));
const [game, ...urls] = args;
if (!game || !urls.length || !(seconds > 0)) {
  console.error('usage: node scripts/web_hot.mjs <game> <url>... [--seconds n] [--chrome path]');
  process.exit(2);
}
if (!chrome) {
  console.error('Chrome was not found, name it with --chrome');
  process.exit(1);
}
const generated = path.join(root, 'generated', game + '-web');

const profile = fs.mkdtempSync(path.join(os.tmpdir(), 'web-hot-'));
const browser = spawn(chrome, ['--headless=new', '--mute-audio', '--no-first-run', '--autoplay-policy=no-user-gesture-required', '--window-size=1280,800',
                               '--user-data-dir=' + profile, '--remote-debugging-port=0', 'about:blank'], { stdio: 'ignore' });

async function connect() {
  const portFile = path.join(profile, 'DevToolsActivePort');
  for (let i = 0; i < 100; ++i) {
    await sleep(100);
    try {
      const port = fs.readFileSync(portFile, 'utf8').split('\n')[0];
      const page = (await (await fetch(`http://127.0.0.1:${port}/json`)).json()).find((target) => target.type === 'page');
      if (page) return page.webSocketDebuggerUrl;
    } catch {}
  }
  throw new Error('Chrome did not start');
}

async function measure() {
  const socket = new WebSocket(await connect());
  await new Promise((resolve, reject) => { socket.onopen = resolve; socket.onerror = () => reject(new Error('no connection to Chrome')); });
  const waiting = new Map();
  let workers = [], id = 0, batches = new Set();
  socket.onmessage = (event) => {
    const message = JSON.parse(event.data);
    if (waiting.has(message.id)) {
      waiting.get(message.id)(message.result || {});
      waiting.delete(message.id);
    }
    if (message.method === 'Runtime.consoleAPICalled') {
      for (const { value } of message.params.args) {
        const batch = /^\[gpu\] (draw [0-9a-f ]+)$/.exec(String(value).trim());
        if (batch) batches.add(batch[1]);
      }
    }
    if (message.method === 'Target.attachedToTarget' && message.params.targetInfo.type === 'worker') workers.push(message.params.sessionId);
  };
  const send = (method, params = {}, sessionId) => new Promise((resolve) => {
    waiting.set(++id, resolve);
    socket.send(JSON.stringify({ id, method, params, sessionId }));
  });
  const run = async (code) => {
    const answer = await send('Runtime.evaluate', { expression: `(async () => { ${code} })()`, awaitPromise: true, returnByValue: true, userGesture: true });
    if (answer.exceptionDetails) throw new Error('the page failed: ' + (answer.exceptionDetails.exception || {}).description);
    return answer.result && answer.result.value;
  };
  await send('Page.enable');
  await send('Runtime.enable');
  await send('Target.setAutoAttach', { autoAttach: true, waitForDebuggerOnStart: false, flatten: true });

  const spent = new Map(), drawn = new Map();
  for (const place of urls) {
    workers = [];
    batches = new Set();
    // one sample per pixel, and every kind told as if none was known
    const url = new URL(place);
    url.searchParams.set('PS2_SCALE', '1');
    url.searchParams.set('PS2_GPU_KINDS', '1');
    await send('Page.navigate', { url: url.href });
    let ready = false;
    for (let i = 0; i < 300 && !ready; ++i) {
      await sleep(200);
      ready = await run(`const b = document.getElementById('start'); return !!b && !b.disabled;`).catch(() => false);
    }
    if (!ready) throw new Error(url + ' never offered to play');
    await run(`document.getElementById('start').click(); while (!(Module._ps2web_frames() > 10)) await new Promise((resolve) => setTimeout(resolve, 50));`);
    await send('Input.dispatchKeyEvent', { type: 'rawKeyDown', code: 'KeyW', key: 'w', windowsVirtualKeyCode: 87 });
    for (const worker of workers) {
      await send('Profiler.enable', {}, worker);
      await send('Profiler.setSamplingInterval', { interval: 500 }, worker);
      await send('Profiler.start', {}, worker);
    }
    await sleep(seconds * 1000);
    let caught = 0;
    for (const worker of workers) {
      const { profile: samples } = await Promise.race([send('Profiler.stop', {}, worker), sleep(10000).then(() => ({}))]);
      if (!samples) continue;
      const names = new Map(samples.nodes.map((node) => [node.id, node.callFrame.functionName]));
      samples.samples.forEach((node, i) => {
        const unit = /^gen::(unit_[0-9A-F]+)\(/.exec(names.get(node));
        if (!unit) return;
        spent.set(unit[1], (spent.get(unit[1]) || 0) + (samples.timeDeltas[i] || 0));
        ++caught;
      });
    }
    await send('Input.dispatchKeyEvent', { type: 'keyUp', code: 'KeyW', key: 'w', windowsVirtualKeyCode: 87 });
    [...batches].forEach((batch, i) => {
      const seen = drawn.get(batch) || { places: 0, order: 0 };
      drawn.set(batch, { places: seen.places + 1, order: seen.order + i });
    });
    console.log(`${place}: ${caught} samples, ${spent.size} functions so far, ${batches.size} kinds of batches`);
  }
  await send('Browser.close');
  const common = [...drawn].filter(([, seen]) => seen.places * 3 >= urls.length)
    .sort(([, a], [, b]) => b.places - a.places || a.order - b.order).map(([batch]) => batch);
  return { spent, common };
}

let failed = false;
try {
  const { spent, common } = await measure();
  const lines = [];
  // what was seen once or twice is not worth optimizing before it is needed
  let left = [...spent.values()].reduce((sum, time) => sum + time, 0) * 0.995;
  for (const [unit, time] of [...spent].sort((a, b) => b[1] - a[1])) {
    if (left <= 0) break;
    left -= time;
    const base = /bad_entry\(c, 0x([0-9A-F]+)u\)/.exec(fs.readFileSync(path.join(generated, unit + '.cpp'), 'utf8'));
    if (base) lines.push(base[1]);
  }
  if (!lines.length) throw new Error('none of the game\'s functions were caught running');
  const out = path.join(root, 'games', game, 'hot.txt');
  fs.writeFileSync(out, [...lines, ...common].join('\n') + '\n');
  console.log(`${lines.length} functions and ${common.length} kinds of batches written to ${out}`);
} catch (error) {
  console.error('error: ' + error.message);
  failed = true;
}
await sleep(1500);
browser.kill();
try { fs.rmSync(profile, { recursive: true, force: true, maxRetries: 5, retryDelay: 300 }); } catch {}
process.exit(failed ? 1 : 0);
