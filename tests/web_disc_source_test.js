#!/usr/bin/env node
// Checks the launcher's disc reader (the <script id="disc-source"> block of web/shell.html) in headless Chromium:
// plain ISOs, raw 2352-byte BIN images, .zip archives stored and deflated, Zip64 and .gz, the unpacked copy kept
// in OPFS, and the messages for archives it cannot read. Needs Node, Python 3 and Playwright with Chromium.
//
//   node tests/web_disc_source_test.js

'use strict';
const fs = require('fs');
const os = require('os');
const path = require('path');
const http = require('http');
const zlib = require('zlib');
const crypto = require('crypto');
const { execFileSync } = require('child_process');
const { chromium } = require('playwright');

const ROOT = path.resolve(__dirname, '..');
const shell = fs.readFileSync(path.join(ROOT, 'web', 'shell.html'), 'utf8');
const moduleSource = /<script id="disc-source">([\s\S]*?)<\/script>/.exec(shell);
if (!moduleSource) throw new Error('web/shell.html has no <script id="disc-source"> block');

const work = fs.mkdtempSync(path.join(os.tmpdir(), 'disc-source-'));

// Fixtures are written by Python's zipfile, the way most archives are made, plus hand-built Zip64 and odd methods.
execFileSync('python3', ['-I', '-c', String.raw`
import gzip, os, random, struct, sys, zipfile, zlib
out = sys.argv[1]
random.seed(7)
SECTOR = 2048
sectors = 1500
iso = bytearray(random.getrandbits(8) for _ in range(SECTOR * 64)) * (sectors // 64)
iso += bytes(SECTOR * (sectors - len(iso) // SECTOR))
pvd = bytearray(SECTOR)
pvd[0:7] = b'\x01CD001\x01'
pvd[40:72] = b'GTA_SA_TEST'.ljust(32)
iso[16 * SECTOR:17 * SECTOR] = pvd
iso = bytes(iso)
open(os.path.join(out, 'game.iso'), 'wb').write(iso)
open(os.path.join(out, 'notadisc.iso'), 'wb').write(bytes(SECTOR * 20))

raw = bytearray()
for i in range(sectors):
    head = b'\x00' + b'\xff' * 10 + b'\x00' + bytes([0, 2, i & 255, 2]) + bytes(8)
    raw += head + iso[i * SECTOR:(i + 1) * SECTOR] + bytes(2352 - 24 - SECTOR)
open(os.path.join(out, 'game.bin'), 'wb').write(raw)

def make(name, method, members):
    with zipfile.ZipFile(os.path.join(out, name), 'w', method) as z:
        for member, data in members:
            z.writestr(member, data)

make('stored.zip', zipfile.ZIP_STORED, [('readme.txt', b'hello'), ('Game/game.iso', iso)])
make('deflate.zip', zipfile.ZIP_DEFLATED, [('__MACOSX/._game.iso', b'x' * 10), ('game.iso', iso), ('small.img', b'y' * 4096)])
make('rawbin.zip', zipfile.ZIP_DEFLATED, [('Game (USA).cue', b'FILE "Game (USA).bin" BINARY'), ('Game (USA).bin', bytes(raw))])
make('notes.zip', zipfile.ZIP_DEFLATED, [('a.txt', b'a'), ('b.txt', b'b')])
make('nested.zip', zipfile.ZIP_STORED, [('game.7z', b'7z')])
with zipfile.ZipFile(os.path.join(out, 'locked.zip'), 'w', zipfile.ZIP_STORED) as z:
    z.writestr('game.iso', iso)
data = bytearray(open(os.path.join(out, 'locked.zip'), 'rb').read())
central = data.rfind(b'PK\x01\x02')
data[central + 8] |= 1
open(os.path.join(out, 'locked.zip'), 'wb').write(data)

good = open(os.path.join(out, 'deflate.zip'), 'rb').read()
bad = bytearray(good)
central = bad.rfind(b'PK\x01\x02')
names = []
pos = bad.find(b'PK\x01\x02')
while pos >= 0:
    names.append(pos)
    pos = bad.find(b'PK\x01\x02', pos + 4)
for pos in names:
    n = struct.unpack_from('<H', bad, pos + 28)[0]
    if bad[pos + 46:pos + 46 + n] == b'game.iso':
        struct.pack_into('<I', bad, pos + 16, struct.unpack_from('<I', bad, pos + 16)[0] ^ 1)
        crcbad = bytes(bad)
        struct.pack_into('<H', bad, pos + 10, 14)
        open(os.path.join(out, 'lzma.zip'), 'wb').write(bad)
open(os.path.join(out, 'badcrc.zip'), 'wb').write(crcbad)
cut = good[:len(good) // 2]
open(os.path.join(out, 'cut.zip'), 'wb').write(cut)

def zip64(name, method):
    payload = iso if method == 0 else zlib.compress(iso, 6)[2:-4]
    crc = zlib.crc32(iso)
    fname = b'game.iso'
    local_extra = struct.pack('<HHQQ', 1, 16, len(iso), len(payload))
    local = struct.pack('<IHHHHHIIIHH', 0x04034b50, 45, 0, method, 0, 0, crc, 0xffffffff, 0xffffffff, len(fname), len(local_extra)) + fname + local_extra
    body = local + payload
    cd_extra = struct.pack('<HHQQQ', 1, 24, len(iso), len(payload), 0)
    cd = struct.pack('<IHHHHHHIIIHHHHHII', 0x02014b50, 45, 45, 0, method, 0, 0, crc, 0xffffffff, 0xffffffff, len(fname), len(cd_extra), 0, 0, 0, 0, 0xffffffff) + fname + cd_extra
    cd_at = len(body)
    eocd64_at = cd_at + len(cd)
    eocd64 = struct.pack('<IQHHIIQQQQ', 0x06064b50, 44, 45, 45, 0, 0, 1, 1, len(cd), cd_at)
    locator = struct.pack('<IIQI', 0x07064b50, 0, eocd64_at, 1)
    eocd = struct.pack('<IHHHHIIH', 0x06054b50, 0, 0, 0xffff, 0xffff, 0xffffffff, 0xffffffff, 0)
    open(os.path.join(out, name), 'wb').write(body + cd + eocd64 + locator + eocd)

zip64('zip64-stored.zip', 0)
zip64('zip64-deflate.zip', 8)
with gzip.open(os.path.join(out, 'game.iso.gz'), 'wb') as g:
    g.write(iso)
gz = bytearray(open(os.path.join(out, 'game.iso.gz'), 'rb').read())
gz[-1] ^= 0x40
open(os.path.join(out, 'badsize.iso.gz'), 'wb').write(gz)
open(os.path.join(out, 'game.7z'), 'wb').write(b"7z\xbc\xaf'\x1c")
`, work]);

const isoBytes = fs.readFileSync(path.join(work, 'game.iso'));
const isoHash = crypto.createHash('sha256').update(isoBytes).digest('hex');

const page = '<!doctype html><meta charset="utf-8"><input id="pick" type="file" multiple><script>' + moduleSource[1] + `
async function digest(disc) {
  const parts = [];
  for (let at = 0; at < disc.size; at += 700001) parts.push(new Uint8Array(await disc.slice(at, Math.min(disc.size, at + 700001)).arrayBuffer()));
  const all = new Uint8Array(disc.size);
  let at = 0;
  for (const p of parts) { all.set(p, at); at += p.length; }
  return Array.from(new Uint8Array(await crypto.subtle.digest('SHA-256', all)), (b) => b.toString(16).padStart(2, '0')).join('');
}
async function probe(index, options = {}) {
  const file = document.getElementById('pick').files[index];
  let progress = 0;
  const signal = options.abort ? AbortSignal.abort() : undefined;
  try {
    const opened = await DiscSource.open(file, { signal, onProgress: () => { ++progress; } });
    const odd = new Uint8Array(await opened.disc.slice(32768 - 5, 32768 + 7).arrayBuffer());
    return { how: opened.how, name: opened.name, size: opened.size, raw: opened.raw, label: await DiscSource.volumeLabel(opened.disc),
             hash: await digest(opened.disc), odd: Array.from(odd), cacheKey: !!opened.cacheKey };
  } catch (e) {
    return { error: e.message, known: e instanceof DiscSource.DiscError };
  }
}
</script>`;

const server = http.createServer((req, res) => {
  res.writeHead(200, { 'Content-Type': 'text/html' });
  res.end(page);
});

let failures = 0;
function check(name, ok, detail) {
  console.log((ok ? 'ok   ' : 'FAIL ') + name + (ok || detail === undefined ? '' : ': ' + JSON.stringify(detail)));
  if (!ok) ++failures;
}

(async () => {
  await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
  const browser = await chromium.launch();
  try {
    const tab = await browser.newPage();
    tab.on('pageerror', (e) => check('page has no uncaught errors', false, e.message));
    await tab.goto('http://127.0.0.1:' + server.address().port + '/');
    const files = ['game.iso', 'game.bin', 'stored.zip', 'deflate.zip', 'rawbin.zip', 'zip64-stored.zip', 'zip64-deflate.zip', 'game.iso.gz',
                   'notes.zip', 'nested.zip', 'locked.zip', 'badcrc.zip', 'lzma.zip', 'cut.zip', 'badsize.iso.gz', 'game.7z', 'notadisc.iso'];
    await tab.setInputFiles('#pick', files.map((f) => path.join(work, f)));
    const at = (name) => files.indexOf(name);
    const expectedOdd = Array.from(isoBytes.subarray(32768 - 5, 32768 + 7));

    const crcs = await tab.evaluate(() => {
      const data = new Uint8Array(1000003);
      for (let i = 0; i < data.length; ++i) data[i] = (i * 2654435761) >>> 24;
      return [DiscSource.crc32(0, data), DiscSource.crc32(DiscSource.crc32(0, data.subarray(0, 5)), data.subarray(5)), DiscSource.crc32(0, new Uint8Array(0))];
    });
    const sample = Buffer.alloc(1000003);
    for (let i = 0; i < sample.length; ++i) sample[i] = Number((BigInt(i) * 2654435761n) & 0xFFFFFFFFn) >>> 24;
    check('crc32 matches zlib', crcs[0] === zlib.crc32(sample) && crcs[1] === crcs[0] && crcs[2] === 0, crcs);

    const expect = async (name, how, extra = {}) => {
      const r = await tab.evaluate(([i, o]) => probe(i, o), [at(name), extra.options || {}]);
      const ok = !r.error && r.how === how && r.hash === isoHash && r.size === isoBytes.length && r.label === 'GTA_SA_TEST' &&
                 JSON.stringify(r.odd) === JSON.stringify(expectedOdd) && (extra.raw === undefined || r.raw === extra.raw) &&
                 (extra.name === undefined || r.name === extra.name);
      check(name + ' opens as ' + how, ok, r);
    };
    const refuse = async (name, pattern, options = {}) => {
      const r = await tab.evaluate(([i, o]) => probe(i, o), [at(name), options]);
      check(name + ' is refused with a clear message', !!r.error && r.known && pattern.test(r.error), r);
    };

    await expect('game.iso', 'file', { raw: false });
    await expect('game.bin', 'file', { raw: true });
    await expect('stored.zip', 'zip-stored', { name: 'game.iso' });
    await expect('zip64-stored.zip', 'zip-stored');
    await expect('deflate.zip', 'unpacked', { name: 'game.iso' });
    await expect('deflate.zip', 'cached');
    const restored = await tab.evaluate(async () => {
      const r = await DiscSource.restore();
      return r && { how: r.how, name: r.name, source: r.source, size: r.size };
    });
    check('restore() finds the unpacked disc', !!restored && restored.how === 'cached' && restored.source === 'deflate.zip' && restored.size === isoBytes.length, restored);
    await expect('zip64-deflate.zip', 'unpacked');
    const cacheSize = await tab.evaluate(() => DiscSource.cachedBytes());
    check('only one unpacked disc is kept', cacheSize > isoBytes.length && cacheSize < isoBytes.length + 4096, cacheSize);
    await expect('rawbin.zip', 'unpacked', { raw: true, name: 'Game (USA).bin' });
    await expect('game.iso.gz', 'unpacked', { name: 'game.iso' });

    await refuse('notes.zip', /no \.iso, \.bin or \.img inside notes\.zip \(it has a\.txt, b\.txt\)/);
    await refuse('nested.zip', /holds another archive \(game\.7z\)/);
    await refuse('locked.zip', /password-protected/);
    await refuse('badcrc.zip', /fails its checksum/);
    await refuse('lzma.zip', /uses LZMA/);
    await refuse('cut.zip', /not a zip archive, or it is cut short/);
    await refuse('badsize.iso.gz', /damaged/);
    await refuse('game.7z', /cannot be read in the browser/);
    await refuse('game.iso.gz', /cancelled/, { abort: true });
    const afterFailures = await tab.evaluate(() => DiscSource.cachedBytes());
    check('a failed or cancelled unpack leaves no partial copy', afterFailures === 0, afterFailures);
    const plain = await tab.evaluate(async (i) => DiscSource.volumeLabel((await DiscSource.open(document.getElementById('pick').files[i])).disc), at('notadisc.iso'));
    check('an image without ISO 9660 has no volume label', plain === null, plain);
    const picked = await tab.evaluate(() => DiscSource.pickFromList([{ name: 'a.cue' }, { name: 'save.state' }, { name: 'a.bin' }, { name: 'b.zip' }]).name);
    check('a drop prefers an archive, then an image, over a .cue', picked === 'b.zip', picked);
    await tab.evaluate(() => DiscSource.clearCache(null));
  } finally {
    await browser.close();
    server.close();
    fs.rmSync(work, { recursive: true, force: true });
  }
  console.log(failures ? failures + ' check(s) failed' : 'all checks passed');
  process.exit(failures ? 1 : 0);
})().catch((e) => {
  console.error(e);
  process.exit(1);
});
