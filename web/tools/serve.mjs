#!/usr/bin/env node
// Minimal static server for web/ (any static server works; this one needs no
// install). Serves on 127.0.0.1 only. OPFS needs a secure context, and
// http://localhost / 127.0.0.1 count as secure.
//
//   node web/tools/serve.mjs [--port 8642] [--root web]
//
// For the browser tests it also accepts POST /__report (JSON) and hands each
// report to an optional callback (see tests/run-browser.mjs); reports are
// otherwise printed.

import { createServer } from 'node:http';
import { readFile, stat } from 'node:fs/promises';
import { join, normalize, extname, resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

const TYPES = {
  '.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8', '.mjs': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8', '.json': 'application/json', '.md': 'text/plain; charset=utf-8',
  '.sh': 'text/plain; charset=utf-8', '.svg': 'image/svg+xml', '.txt': 'text/plain; charset=utf-8',
};

export function startServer({ port = 8642, root = resolve(dirname(fileURLToPath(import.meta.url)), '..'), onReport } = {}) {
  const server = createServer(async (req, res) => {
    try {
      const url = new URL(req.url, 'http://x');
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
      const file = normalize(join(root, p));
      if (!file.startsWith(root)) { res.writeHead(403).end(); return; }
      const st = await stat(file).catch(() => null);
      if (!st || !st.isFile()) { res.writeHead(404).end('not found'); return; }
      res.writeHead(200, {
        'content-type': TYPES[extname(file)] || 'application/octet-stream',
        'cache-control': 'no-store',
      });
      res.end(await readFile(file));
    } catch (e) {
      res.writeHead(500).end(String(e));
    }
  });
  return new Promise((ok) => server.listen(port, '127.0.0.1', () => ok(server)));
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const i = process.argv.indexOf('--port');
  const port = i > 0 ? Number(process.argv[i + 1]) : 8642;
  const r = process.argv.indexOf('--root');
  const root = r > 0 ? resolve(process.argv[r + 1]) : undefined;
  const s = await startServer({ port, root });
  console.log(`serving ${root || 'web/'} at http://localhost:${s.address().port}/`);
}
