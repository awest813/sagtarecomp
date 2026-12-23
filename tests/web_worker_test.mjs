#!/usr/bin/env node
// Checks worker/index.js, the Cloudflare Worker in front of a deployed build, against stand-ins for its storage:
// which compressed copy a browser gets, what it may keep, and that it is not sent again what it already has.
//
//   node tests/web_worker_test.mjs

import worker from '../worker/index.js';

let failures = 0;
function check(name, ok, detail) {
  console.log((ok ? 'ok   ' : 'FAIL ') + name + (ok ? '' : ': ' + JSON.stringify(detail)));
  if (!ok) ++failures;
}

const site = (files) => ({
  ASSETS: {
    fetch: async (request) => {
      const name = new URL(request.url).pathname.slice(1);
      if (!(name in files)) return new Response('missing', { status: 404 });
      return new Response(files[name], { status: 200, headers: { ETag: '"' + name + '"', 'Content-Type': 'application/octet-stream' } });
    },
  },
});
const packed = site({ 'version.txt': '1\n', 'ps2web.wasm.br': 'brotli', 'ps2web.wasm.gz': 'gzip', 'ps2web.js': 'script', 'index.html': 'page' });
const older = site({ 'ps2web.wasm.gz': 'gzip' });

// Node adds Accept-Encoding to no request of its own, and undici drops cf, so set it by hand as Cloudflare does
async function ask(env, path, headers = {}, client) {
  const request = new Request('https://play.example' + path, { headers });
  if (client !== undefined) Object.defineProperty(request, 'cf', { value: { clientAcceptEncoding: client } });
  const response = await worker.fetch(request, env);
  return { status: response.status, encoding: response.headers.get('Content-Encoding'), cache: response.headers.get('Cache-Control'),
           type: response.headers.get('Content-Type'), vary: response.headers.get('Vary'), isolated: response.headers.get('Cross-Origin-Embedder-Policy'),
           etag: response.headers.get('ETag'), body: await response.text() };
}

const chrome = await ask(packed, '/ps2web.wasm?v=1', { 'Accept-Encoding': 'gzip' }, 'gzip, deflate, br, zstd');
check('a browser that takes Brotli gets it, whatever Cloudflare made of the header', chrome.encoding === 'br' && chrome.body === 'brotli', chrome);
check('the code keeps its type and the page its isolation', chrome.type === 'application/wasm' && chrome.isolated === 'require-corp' && chrome.vary === 'Accept-Encoding', chrome);
check('a file with a version is kept for good', /immutable/.test(chrome.cache), chrome);
const plain = await ask(packed, '/ps2web.wasm', { 'Accept-Encoding': 'gzip, br' });
check('a file without one is checked on every visit', plain.cache === 'no-cache' && plain.encoding === 'br', plain);
const old = await ask(packed, '/ps2web.wasm?v=1', { 'Accept-Encoding': 'gzip, br' }, 'gzip, deflate');
check('a browser without Brotli gets gzip', old.encoding === 'gzip' && old.body === 'gzip', old);
const refused = await ask(packed, '/ps2web.wasm?v=1', {}, 'gzip, br;q=0');
check('br;q=0 refuses Brotli', refused.encoding === 'gzip', refused);
const weighed = await ask(packed, '/ps2web.wasm?v=1', {}, 'gzip;q=0.5, br;q=0.9');
check('br;q=0.9 takes it', weighed.encoding === 'br', weighed);
const staged = await ask(older, '/ps2web.wasm?v=1', {}, 'gzip, br');
check('a build staged with gzip alone still works', staged.status === 200 && staged.encoding === 'gzip', staged);
const again = await ask(packed, '/ps2web.wasm', { 'If-None-Match': 'W/"ps2web.wasm.br"' }, 'br');
check('what the browser has is not sent again', again.status === 304 && again.body === '' && again.etag === '"ps2web.wasm.br"', again);
const changed = await ask(packed, '/ps2web.wasm', { 'If-None-Match': '"other"' }, 'br');
check('what changed is', changed.status === 200 && changed.body === 'brotli', changed);
const before = await ask(packed, '/ps2web.wasm?v=0', {}, 'br');
check('a page of an older build is not given the code of this one', before.status === 409 && before.cache === 'no-store' && before.isolated === 'require-corp', before);
const unknown = await ask(older, '/ps2web.wasm?v=1', {}, 'gzip, br');
check('without a known version nothing is kept for good', unknown.status === 200 && unknown.cache === 'no-cache', unknown);
const bucket = (files) => ({ ...packed, ASSETS_R2: { get: async (key) => (key in files ? { body: files[key], size: files[key].length, httpEtag: '"' + key + '"', text: async () => files[key] } : null) } });
const stored = bucket({ 'version.txt': '2', 'ps2web.wasm': 'stored' });
const current = await ask(stored, '/ps2web.wasm?v=2');
check('a bucket goes by its own version', current.status === 200 && current.body === 'stored' && /immutable/.test(current.cache), current);
const behind = await ask(stored, '/ps2web.wasm?v=1');
check('and turns older pages away as well', behind.status === 409, behind);
const page = await ask(packed, '/');
check('the page is served and isolated', page.status === 200 && page.body === 'page' && page.isolated === 'require-corp', page);

console.log(failures ? failures + ' check(s) failed' : 'all checks passed');
process.exit(failures ? 1 : 0);
