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

const GZIP_ASSETS = new Map([
  ['ps2web.wasm', { gz: '/ps2web.wasm.gz', type: 'application/wasm' }],
  ['ps2web.data', { gz: '/ps2web.data.gz', type: 'application/octet-stream' }],
]);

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
      const cacheControl = key.endsWith('.html') ? 'no-cache' : 'public, max-age=3600';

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
          headers.set('Content-Length', String(obj.size));
          if (obj.httpEtag) headers.set('ETag', obj.httpEtag);
          return new Response(obj.body, { status: 200, headers });
        }
      }
    }

    // Serve pre-compressed static assets (.wasm.gz / .data.gz) under the 25 MiB Workers limit.
    if (env.ASSETS && GZIP_ASSETS.has(key)) {
      const info = GZIP_ASSETS.get(key);
      const gzUrl = new URL(info.gz, url.origin);
      const gzResp = await env.ASSETS.fetch(new Request(gzUrl.toString(), { method }));
      if (gzResp.ok) {
        const headers = withIsolationHeaders(gzResp.headers, info.type, 'public, max-age=3600');
        headers.set('Content-Encoding', 'gzip');
        headers.set('Vary', 'Accept-Encoding');
        return new Response(method === 'HEAD' ? null : gzResp.body, {
          status: gzResp.status,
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
