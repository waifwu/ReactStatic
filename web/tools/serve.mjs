#!/usr/bin/env node
// Minimal static server for web/ (any static server works for the import page; this one
// needs no install). Serves on 127.0.0.1 only. OPFS needs a secure context, and
// http://localhost / 127.0.0.1 count as secure.
//
//   node web/tools/serve.mjs [--port 8642] [--root web] [--build recompiler/out/web]
//
// /build/ is mapped to the locally built game (recompiler/out/web/, made by
// `make -C recompiler wasm`), which play.html loads. That folder is generated from your
// own mbr.exe and is not part of the repository.
//
// Files are streamed and HEAD is answered, so large files cost no memory.
//
// For the browser tests it also accepts POST /__report (JSON) and hands each
// report to an optional callback (see tests/run-browser.mjs); reports are
// otherwise printed. `handler(req, res, url)` may take over any request by
// returning true (recompiler/tools/webrun.mjs uses it), and `headers` are added
// to every response.

import { createServer } from 'node:http';
import { createReadStream } from 'node:fs';
import { stat } from 'node:fs/promises';
import { join, normalize, extname, resolve, dirname, sep } from 'node:path';
import { fileURLToPath } from 'node:url';

const TYPES = {
  '.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8', '.mjs': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8', '.json': 'application/json', '.md': 'text/plain; charset=utf-8',
  '.sh': 'text/plain; charset=utf-8', '.svg': 'image/svg+xml', '.txt': 'text/plain; charset=utf-8',
  '.wasm': 'application/wasm', '.png': 'image/png',
};

const WEB_ROOT = resolve(dirname(fileURLToPath(import.meta.url)), '..');
export const DEFAULT_BUILD_DIR = resolve(WEB_ROOT, '..', 'recompiler', 'out', 'web');

/** Stream one file as the response (404 if it is not a file). Exported for the harness. */
export async function sendFile(req, res, file, extraHeaders = {}) {
  const st = await stat(file).catch(() => null);
  if (!st || !st.isFile()) { res.writeHead(404, extraHeaders).end('not found'); return; }
  res.writeHead(200, {
    'content-type': TYPES[extname(file).toLowerCase()] || 'application/octet-stream',
    'content-length': st.size,
    'cache-control': 'no-store',
    ...extraHeaders,
  });
  if (req.method === 'HEAD') { res.end(); return; }
  createReadStream(file).on('error', () => res.destroy()).pipe(res);
}

/** Resolve a URL path under a folder, or null if it escapes it. */
export function safeJoin(root, urlPath) {
  const file = normalize(join(root, urlPath));
  return file === root || file.startsWith(root + sep) ? file : null;
}

export function startServer({ port = 8642, root = WEB_ROOT, build = DEFAULT_BUILD_DIR, onReport, handler, headers = {} } = {}) {
  const server = createServer(async (req, res) => {
    try {
      const url = new URL(req.url, 'http://x');
      if (handler && await handler(req, res, url)) return;
      if (req.method === 'POST' && url.pathname === '/__report') {
        let body = '';
        for await (const c of req) body += c;
        res.writeHead(204).end();
        const data = JSON.parse(body);
        if (onReport) onReport(data); else console.log(JSON.stringify(data));
        return;
      }
      let p = decodeURIComponent(url.pathname);
      if (p.endsWith('/')) p += 'index.html';
      const file = build && p.startsWith('/build/') ? safeJoin(build, p.slice('/build'.length)) : safeJoin(root, p);
      if (!file) { res.writeHead(403, headers).end(); return; }
      await sendFile(req, res, file, headers);
    } catch (e) {
      if (!res.headersSent) res.writeHead(500);
      res.end(String(e));
    }
  });
  return new Promise((ok) => server.listen(port, '127.0.0.1', () => ok(server)));
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const arg = (name) => { const i = process.argv.indexOf(name); return i > 0 ? process.argv[i + 1] : undefined; };
  const port = arg('--port') ? Number(arg('--port')) : 8642;
  const root = arg('--root') ? resolve(arg('--root')) : undefined;
  const build = arg('--build') ? resolve(arg('--build')) : undefined;
  const s = await startServer({ port, root, build });
  console.log(`serving ${root || 'web/'} at http://localhost:${s.address().port}/ (import: /, game: /play.html)`);
}
