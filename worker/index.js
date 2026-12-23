const MIME_TYPES = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.wasm': 'application/wasm',
  '.data': 'application/octet-stream',
  '.state': 'application/octet-stream',
  '.json': 'application/json; charset=utf-8',
};

const R2_ALLOWED = new Set([
  'ps2web.html',
  'ps2web.js',
  'ps2web.wasm',
  'ps2web.data',
  'los_santos.state',
]);

// Staged compressed by scripts/deploy_cloudflare_free.py, the smaller Brotli files next to the gzip ones
const PACKED_ASSETS = new Map([
  ['ps2web.wasm', 'application/wasm'],
  ['ps2web.data', 'application/octet-stream'],
]);
const PACKINGS = [['br', '.br'], ['gzip', '.gz']];

// Cloudflare rewrites Accept-Encoding on its way here and keeps what the browser sent in request.cf
function takesBrotli(request) {
  const accepted = (request.cf && request.cf.clientAcceptEncoding) || request.headers.get('Accept-Encoding') || '';
  return accepted.split(',').some((part) => /^\s*br\s*(;\s*q=(?!0(\.0*)?\s*$).*)?$/i.test(part));
}

function contentTypeFor(key) {
  const dot = key.lastIndexOf('.');
  return (dot >= 0 && MIME_TYPES[key.slice(dot)]) || 'application/octet-stream';
}

function withIsolationHeaders(headers, contentType, cacheControl) {
  const h = new Headers(headers);
  if (contentType) h.set('Content-Type', contentType);
  h.set('Cross-Origin-Opener-Policy', 'same-origin');
  h.set('Cross-Origin-Embedder-Policy', 'require-corp');
  h.set('Cross-Origin-Resource-Policy', 'same-origin');
  h.set('Accept-Ranges', 'bytes');
  if (cacheControl) h.set('Cache-Control', cacheControl);
  return h;
}

// An address with a version never changes its contents, so browsers may keep the file, and the
// machine code they make from it, for good. Anything else is checked on every visit: a page must
// never run with the script or the code of another build.
function cacheControlFor(url, version) {
  const asked = url.searchParams.get('v');
  return asked && asked === version ? 'public, max-age=31536000, immutable' : 'no-cache';
}

// The version of the build that is online, which the deploy scripts leave next to it
async function onlineVersion(env, url) {
  let found = null;
  if (env.ASSETS_R2) found = await env.ASSETS_R2.get('version.txt');
  if (!found && env.ASSETS) {
    const file = await env.ASSETS.fetch(new Request(new URL('/version.txt', url.origin).toString()));
    if (file.ok) found = file;
  }
  return found ? (await found.text()).trim() : '';
}

// A page from before a deployment asks for code that is gone. Under the old address the new code
// would crash it, and stay in the browser for when that build is ever put online again.
function outdated(url, version) {
  const asked = url.searchParams.get('v');
  if (!asked || !version || asked === version) return null;
  return new Response('Another version is online now. Reload the page.', { status: 409, headers: withIsolationHeaders({}, 'text/plain; charset=utf-8', 'no-store') });
}

function notModified(request, etag, headers) {
  const known = request.headers.get('If-None-Match');
  if (!known || !etag) return null;
  const plain = (tag) => tag.trim().replace(/^W\//, '');
  if (!known.split(',').some((tag) => plain(tag) === plain(etag))) return null;
  headers.set('ETag', etag);
  headers.delete('Content-Length');
  return new Response(null, { status: 304, headers });
}

// null when the header should be ignored (absent, malformed or several ranges), false when it cannot be satisfied
function parseRange(rangeHeader, size) {
  const m = /^bytes=(\d*)-(\d*)$/.exec((rangeHeader || '').trim());
  if (!m || (!m[1] && !m[2])) return null;
  let start = m[1] ? Number(m[1]) : 0;
  let end = m[2] ? Number(m[2]) : size - 1;
  if (!m[1] && m[2]) {
    const suffix = Number(m[2]);
    start = Math.max(0, size - suffix);
    end = size - 1;
  }
  if (!Number.isFinite(start) || !Number.isFinite(end) || start < 0 || start >= size || end < start) return false;
  end = Math.min(end, size - 1);
  return { offset: start, length: end - start + 1, end };
}

export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    const method = request.method.toUpperCase();
    if (method !== 'GET' && method !== 'HEAD') {
      return new Response('Method Not Allowed', { status: 405 });
    }

    let key = url.pathname.replace(/^\/+/, '');
    if (key === '' || key === 'index.html') key = 'ps2web.html';

    // Serve private compiled build artifacts from R2 when bound and present.
    if (env.ASSETS_R2 && R2_ALLOWED.has(key)) {
      const rangeHeader = request.headers.get('Range');
      const version = PACKED_ASSETS.has(key) && url.searchParams.has('v') ? await onlineVersion(env, url) : '';
      const gone = outdated(url, version);
      if (gone) return gone;
      const cacheControl = cacheControlFor(url, version);

      if (method === 'HEAD') {
        const head = await env.ASSETS_R2.head(key);
        if (head) {
          const headers = withIsolationHeaders({}, contentTypeFor(key), cacheControl);
          headers.set('Content-Length', String(head.size));
          if (head.httpEtag) headers.set('ETag', head.httpEtag);
          return new Response(null, { status: 200, headers });
        }
      } else {
        const head = rangeHeader ? await env.ASSETS_R2.head(key) : null;
        const range = head ? parseRange(rangeHeader, head.size) : null;
        if (range === false) {
          return new Response('Range Not Satisfiable', {
            status: 416,
            headers: withIsolationHeaders({ 'Content-Range': `bytes */${head.size}` }),
          });
        }
        if (range) {
          const obj = await env.ASSETS_R2.get(key, { range: { offset: range.offset, length: range.length } });
          if (obj) {
            const headers = withIsolationHeaders({}, contentTypeFor(key), cacheControl);
            headers.set('Content-Length', String(range.length));
            headers.set('Content-Range', `bytes ${range.offset}-${range.end}/${head.size}`);
            if (obj.httpEtag) headers.set('ETag', obj.httpEtag);
            return new Response(obj.body, { status: 206, headers });
          }
        }
        const obj = await env.ASSETS_R2.get(key);
        if (obj) {
          const headers = withIsolationHeaders({}, contentTypeFor(key), cacheControl);
          const same = notModified(request, obj.httpEtag, headers);
          if (same) return same;
          headers.set('Content-Length', String(obj.size));
          if (obj.httpEtag) headers.set('ETag', obj.httpEtag);
          return new Response(obj.body, { status: 200, headers });
        }
      }
    }

    // Serve pre-compressed static assets (.wasm.br / .wasm.gz) under the 25 MiB Workers limit.
    if (env.ASSETS && PACKED_ASSETS.has(key)) {
      const version = url.searchParams.has('v') ? await onlineVersion(env, url) : '';
      const gone = outdated(url, version);
      if (gone) return gone;
      for (const [encoding, suffix] of PACKINGS) {
        if (encoding === 'br' && !takesBrotli(request)) continue;
        const packed = await env.ASSETS.fetch(new Request(new URL('/' + key + suffix, url.origin).toString(), { method }));
        if (!packed.ok) continue;
        const headers = withIsolationHeaders(packed.headers, PACKED_ASSETS.get(key), cacheControlFor(url, version));
        headers.set('Vary', 'Accept-Encoding');
        const same = notModified(request, packed.headers.get('ETag'), headers);
        if (same) return same;
        headers.set('Content-Encoding', encoding);
        return new Response(method === 'HEAD' ? null : packed.body, {
          status: packed.status,
          headers,
          encodeBody: 'manual',
        });
      }
    }

    // Fallback to static assets (ps2web.html/index.html + ps2web.js) with COOP/COEP headers.
    if (env.ASSETS) {
      let resp = await env.ASSETS.fetch(request);
      if (resp.status === 404 && key === 'ps2web.html') {
        resp = await env.ASSETS.fetch(new Request(new URL('/index.html', url.origin).toString(), { method }));
      }
      return new Response(resp.body, {
        status: resp.status,
        statusText: resp.statusText,
        headers: withIsolationHeaders(resp.headers),
      });
    }

    return new Response('Not Found', { status: 404 });
  },
};
