#!/usr/bin/env node
// Drives the settings page in headless Chrome (tests/browser/settings-page.html) and
// compares the files it wrote with the files the original game wrote for the same choices.
//
//   node web/tests/settings-page.mjs RUNS_DIR [--port 8672] [--profile DIR] [--leave game] [--headful]
//
// RUNS_DIR: one folder per run of the original under Wine (app.cfg, cfg.cfg), named as in
// tools/check-settings-files.mjs (recompiler/PROGRESS-settings.md says how to make them).
// The page works on the real user area of http://localhost:PORT in that Chrome profile
// (default: recompiler/out/browser-profiles/chrome, the one tools/webrun.mjs uses), so
// --leave game leaves settings there for a following `webrun.mjs run --no-seed --keep-user`.
// It empties app.cfg, cfg.cfg and the page settings of that profile first.

import { spawn } from 'node:child_process';
import { existsSync, readFileSync, writeFileSync, mkdirSync } from 'node:fs';
import { join, resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';
import { startServer } from '../tools/serve.mjs';
import { decodeCfgCfg, encodeCfgCfg } from '../lib/gamecfg.js';

const HERE = dirname(fileURLToPath(import.meta.url));
const args = process.argv.slice(2);
const opt = {};
const pos = [];
for (let i = 0; i < args.length; i++) {
  if (args[i] === '--headful') opt.headful = true;
  else if (args[i].startsWith('--')) opt[args[i].slice(2)] = args[++i];
  else pos.push(args[i]);
}
const runs = pos[0];
if (!runs) { console.error('usage: settings-page.mjs RUNS_DIR [--port N] [--profile DIR] [--leave game]'); process.exit(2); }
const port = Number(opt.port || 8672);
const profile = resolve(opt.profile || join(HERE, '..', '..', 'recompiler', 'out', 'browser-profiles', 'chrome'));
const chrome = process.env.CHROME || '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome';

let done;
const got = new Promise((r) => { done = r; });
const server = await startServer({ port, onReport: (r) => { if (r.progress) { console.log(`  .. ${r.progress}`); return; } done(r); } });
const url = `http://localhost:${port}/tests/browser/settings-page.html${opt.leave ? `?leave=${opt.leave}` : ''}`;
mkdirSync(profile, { recursive: true });
const proc = spawn(chrome, [...(opt.headful ? [] : ['--headless=new']), `--user-data-dir=${profile}`, '--no-first-run', '--no-default-browser-check', '--disable-extensions', url], { stdio: 'ignore' });
const r = await Promise.race([got, new Promise((res) => setTimeout(() => res({ timeout: true }), 240000))]);
proc.kill('SIGTERM');
// let Chrome release the profile (and its OPFS files) before anything else opens it
await new Promise((res) => { if (proc.exitCode !== null) res(); else { proc.once('exit', res); setTimeout(res, 10000); } });
server.close();
if (r.timeout) { console.log('no report within 240 s'); process.exit(1); }

console.log(r.userAgent);
let failures = 0;
for (const t of r.results) { console.log(`${t.ok ? 'ok  ' : 'FAIL'} ${t.name}${t.detail ? `: ${t.detail}` : ''}`); if (!t.ok) failures++; }
const unb64 = (s) => new Uint8Array(Buffer.from(s, 'base64'));
const hex = (u) => Buffer.from(u).toString('hex');
console.log('\ncompared with the original game\'s files:');
for (const [name, f] of Object.entries(r.files)) {
  const dir = join(runs, name);
  if (!existsSync(join(dir, 'app.cfg'))) continue;
  const ref = new Uint8Array(readFileSync(join(dir, 'app.cfg')));
  const same = f.app && hex(unb64(f.app)) === hex(ref);
  console.log(`${same ? 'ok  ' : 'FAIL'} ${name}: app.cfg ${same ? 'byte-identical' : 'differs'}`);
  if (!same) failures++;
  if (name === 'base' && f.cfg && existsSync(join(dir, 'cfg.cfg'))) {
    const mine = decodeCfgCfg(unb64(f.cfg));
    const refCfg = new Uint8Array(readFileSync(join(dir, 'cfg.cfg')));
    const theirs = decodeCfgCfg(refCfg);
    const body = hex(mine.plain) === hex(theirs.plain);
    const bytes = hex(encodeCfgCfg(mine.plain, theirs.seed)) === hex(refCfg);
    console.log(`${body && bytes ? 'ok  ' : 'FAIL'} base: cfg.cfg body identical; with the game's seed byte-identical`);
    if (!(body && bytes)) failures++;
  }
}
if (opt.out) writeFileSync(opt.out, JSON.stringify(r, null, 1));
console.log(failures ? `\n${failures} failure(s)` : '\nall passed');
process.exit(failures ? 1 : 0);
