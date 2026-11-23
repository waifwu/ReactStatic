#!/usr/bin/env node
// Runs tests/browser/index.html in real browsers and collects the reports.
// No npm dependencies: the page posts its report to the static server.
//
//   node web/tests/run-browser.mjs [chrome] [firefox] [safari] [--bench=0] [--out=report.json]
//
//   chrome   headless Google Chrome with a throwaway profile (or $CHROME)
//   firefox  headless Firefox with a throwaway profile (or $FIREFOX)
//   safari   opens the page in your normal Safari window (Safari has no
//            headless mode and no isolated profile); the page cleans up its
//            OPFS test folders itself. Close the tab afterwards.
// Default: chrome firefox.

import { spawn } from 'node:child_process';
import { mkdtempSync, rmSync, writeFileSync, existsSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { startServer } from '../tools/serve.mjs';

const args = process.argv.slice(2);
const flags = Object.fromEntries(args.filter((a) => a.startsWith('--')).map((a) => { const [k, v] = a.slice(2).split('='); return [k, v ?? '1']; }));
const which = args.filter((a) => !a.startsWith('--'));
const browsers = which.length ? which : ['chrome', 'firefox'];
const TIMEOUT = Number(flags.timeout || 600) * 1000;

const BIN = {
  chrome: process.env.CHROME || '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
  firefox: process.env.FIREFOX || '/Applications/Firefox.app/Contents/MacOS/firefox',
};

let pending = null;
const server = await startServer({ port: 0, onReport: (r) => { if (r.progress) { if (flags.verbose) console.log(`   .. ${r.progress}`); lastProgress = r.progress; return; } if (pending) pending(r); } });
let lastProgress = '';
const base = `http://localhost:${server.address().port}/tests/browser/index.html${flags.bench === '0' ? '?bench=0' : ''}`;
const reports = {};

for (const b of browsers) {
  const profile = mkdtempSync(join(tmpdir(), `mbtest-${b}-`));
  let proc = null;
  lastProgress = '';
  const got = new Promise((resolve) => { pending = resolve; });
  const timer = new Promise((resolve) => setTimeout(() => resolve({ timeout: true }), TIMEOUT));
  console.log(`\n== ${b}: ${base}`);
  if (b === 'chrome') {
    if (!existsSync(BIN.chrome)) { console.log('chrome not found; set CHROME'); continue; }
    proc = spawn(BIN.chrome, ['--headless=new', `--user-data-dir=${profile}`, '--no-first-run', '--no-default-browser-check', '--disable-extensions', base], { stdio: 'ignore' });
  } else if (b === 'firefox') {
    if (!existsSync(BIN.firefox)) { console.log('firefox not found; set FIREFOX'); continue; }
    proc = spawn(BIN.firefox, ['--headless', '--no-remote', '--profile', profile, base], { stdio: 'ignore' });
  } else if (b === 'safari') {
    spawn('open', ['-a', 'Safari', base], { stdio: 'ignore' });
  } else { console.log(`unknown browser ${b}`); continue; }
  const r = await Promise.race([got, timer]);
  if (proc) proc.kill('SIGTERM');
  await new Promise((res) => setTimeout(res, 500));
  try { rmSync(profile, { recursive: true, force: true }); } catch {}
  if (r.timeout) { console.log(`${b}: no report within ${TIMEOUT / 1000} s; last step: ${lastProgress}`); reports[b] = { timeout: true }; continue; }
  reports[b] = r;
  console.log(`${r.userAgent}`);
  for (const t of r.results) {
    console.log(`${t.ok ? 'ok  ' : 'FAIL'} ${t.name} (${t.ms} ms)`);
    if (!t.ok) console.log('     ' + t.error.split('\n').slice(0, 3).join('\n     '));
  }
  console.log(`${b}: ${r.passed} passed, ${r.failed} failed in ${r.seconds} s`);
}
server.close();
if (flags.out) writeFileSync(flags.out, JSON.stringify(reports, null, 1));
const failed = Object.values(reports).some((r) => r.timeout || r.failed);
process.exit(failed ? 1 : 0);
