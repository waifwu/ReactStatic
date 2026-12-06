#!/usr/bin/env node
// Runs the wasm build in a real browser, unattended, and collects what the native build
// writes to disk: frames.log, frame dumps, the HLE log, the stop summary, plus frame
// times and file-read statistics. No npm dependencies.
//
//   node recompiler/tools/webrun.mjs import  --browser chrome|firefox|safari
//       Copy your game files into that browser's OPFS (once per browser profile), through
//       the import worker and its checks, without a folder picker.
//
//   node recompiler/tools/webrun.mjs clear --browser safari
//       Delete everything the site stored in that browser (imported files and user area).
//
//   node recompiler/tools/webrun.mjs run --browser chrome --name title \
//        --env MBR_EXIT_AT=1300 --env MBR_DUMP_AT=60,180,300,600,900,1200
//       Start web/play.html with a run configuration and wait for its report.
//       Results land in recompiler/out/webrun/<name>/ (generated from the game: not tracked).
//
// Options for `run`:
//   --name NAME          output folder name (default: run)
//   --mode jspi|asyncify build to load (default: jspi), or --build NAME for build/NAME.mjs
//   --env K=V            runtime variable (repeatable); see recompiler/README.md
//   --input FILE         keyboard script (MBR_INPUT)
//   --stateset FILE      state-set file (MBR_STATESET)
//   --paced              run in real time at 60 fps (default: unpaced on the virtual clock)
//   --seed DIR           folder whose cfg.cfg, app.cfg, _Path.dat and replay/*.rpd are put
//                        in the (emptied) user area first, so the game sees what a native run
//                        with a fresh overlay sees (default: the game folder; --no-seed: none)
//   --keep-user          do not empty the user area first, and write it back to OPFS afterwards
//   --replays DIR        extra .rpd files to put in replay\ (repeatable)
//   --key FRAME:CODE[:HOLD]  a real KeyboardEvent (e.g. 1250:KeyN:6) through the page's keyboard
//                        path, held for HOLD frames (default 6); needs --paced (repeatable)
//   --pads FILE          Gamepad API states to inject (JSON: [{ frame, pads: [{ id, mapping, buttons,
//                        axes } | null, ...] }, ...]); each state is what the game's controllers read
//                        from that frame on (web/lib/controls-host.js); add --env MBR_PADS_HOST=1
//   --controls FILE      controls configuration text (MBR_CONTROLS format, recompiler/README.md)
//   --padcfg FILE        live controller button assignments (JSON: [{ frame, player (0-based),
//                        slots[10], menu[2], macros }]), as the controls page sends them
//   --audio              start the page's sound output without a gesture (paced runs; the
//                        browser must allow autoplay: chrome and firefox are told to), through a
//                        gain of 0 unless --audible; the worklet's counters go into summary.json
//   --audible            really play it (Chrome and Firefox are otherwise muted as well)
//   --audio-latency MS   how far the device plays behind the mix (default: the page's own default);
//                        summary.json's audio.trace is the lag half second by half second
// Common options:
//   --browser B          chrome (default), firefox, safari
//   --headless           chrome/firefox without a window (software or no vsync: not for timing)
//   --port N             default 8642 (OPFS belongs to the origin, port included: keep it fixed)
//   --game DIR, --base DIR   the ReACT and MELTY BLOOD folders (default: the Phase 0 install)
//   --timeout SECONDS    default 900
//   --coi                serve with cross-origin isolation headers (finer browser timers)
//   --keep-open          leave the browser running afterwards
//
// Chrome and Firefox run with their own profiles under recompiler/out/browser-profiles/,
// so your normal browser profile is not touched. Safari has no such option: the page opens
// in your Safari and the files go into its storage for http://localhost:<port>.

import { spawn } from 'node:child_process';
import { createWriteStream, existsSync, mkdirSync, openSync, readdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';
import { startServer, sendFile, safeJoin } from '../../web/tools/serve.mjs';

const HERE = dirname(fileURLToPath(import.meta.url));
const RECOMP = resolve(HERE, '..');
const argv = process.argv.slice(2);
const cmd = argv[0] && !argv[0].startsWith('--') ? argv.shift() : 'run';
const multi = { env: [], replays: [], key: [] };
const opt = {};
for (let i = 0; i < argv.length; i++) {
  const a = argv[i];
  if (!a.startsWith('--')) { console.error(`unexpected argument ${a}`); process.exit(2); }
  const k = a.slice(2);
  const flag = ['headless', 'paced', 'coi', 'keep-open', 'keep-user', 'no-seed', 'audio', 'audible'].includes(k);
  const v = flag ? true : argv[++i];
  if (k in multi) multi[k].push(v); else opt[k] = v;
}

function findGame() {
  for (const rel of ['../port-work/prefix/drive_c/Games', '../../../../port-work/prefix/drive_c/Games']) {
    const d = resolve(RECOMP, rel);
    if (existsSync(join(d, 'MeltyBloodReACT', 'mbr.exe'))) return d;
  }
  return null;
}
const games = findGame();
const GAME = resolve(opt.game || (games ? join(games, 'MeltyBloodReACT') : '.'));
const BASE = resolve(opt.base || (games ? join(games, 'MeltyBlood') : '.'));
const PORT = Number(opt.port || 8642);
const browser = opt.browser || 'chrome';
const name = opt.name || (cmd === 'run' ? 'run' : `${cmd}-${browser}`);
const outDir = join(RECOMP, 'out', 'webrun', name);
const TIMEOUT = Number(opt.timeout || 900) * 1000;
const GUEST_DIR = 'C:\\Games\\MeltyBloodReACT';

if (!existsSync(join(GAME, 'mbr.exe'))) { console.error(`no mbr.exe in ${GAME}: pass --game and --base`); process.exit(2); }

// ------------------------------------------------------------ run configuration
const cfg = { env: {}, files: {}, seed: [], resetUser: !opt['keep-user'], persist: !!opt['keep-user'], collect: true, report: `/__dev/result/${name}` };
if (opt.audio) cfg.audio = { autostart: true, mute: !opt.audible, ...(opt['audio-latency'] ? { latency: Number(opt['audio-latency']) } : {}) };
const served = new Map(); // /__dev/user/N -> host file
function seedFile(guestRel, hostFile) {
  const id = `/__dev/user/${served.size}`;
  served.set(id, hostFile);
  cfg.seed.push({ path: `${GUEST_DIR}\\${guestRel}`, url: id });
}
if (cmd === 'run') {
  if (opt.mode) cfg.mode = opt.mode;
  if (opt.build) cfg.build = opt.build;
  cfg.env.MBR_HEADLESS = opt.paced ? '0' : '1';
  cfg.env.MBR_PACE = opt.paced ? '1' : '0';
  for (const kv of multi.env) { const i = kv.indexOf('='); cfg.env[kv.slice(0, i)] = kv.slice(i + 1); }
  if (opt.input) { cfg.files['/in/script.txt'] = readFileSync(opt.input, 'utf8'); cfg.env.MBR_INPUT = '/in/script.txt'; }
  if (opt.stateset) { cfg.files['/in/stateset.txt'] = readFileSync(opt.stateset, 'utf8'); cfg.env.MBR_STATESET = '/in/stateset.txt'; }
  if (!opt['no-seed'] && !opt['keep-user']) {
    const seedDir = resolve(opt.seed || GAME);
    for (const f of ['cfg.cfg', 'app.cfg', '_Path.dat', '_ex.cfg']) if (existsSync(join(seedDir, f))) seedFile(f, join(seedDir, f));
    const rp = join(seedDir, 'replay');
    if (existsSync(rp)) for (const f of readdirSync(rp).sort()) if (/\.rpd$/i.test(f)) seedFile(`replay\\${f}`, join(rp, f));
  }
  cfg.keys = [];
  for (const k of multi.key) {
    const [frame, code, hold] = k.split(':');
    cfg.keys.push({ frame: Number(frame), code, down: true }, { frame: Number(frame) + Number(hold || 6), code, down: false });
  }
  if (opt.pads) cfg.pads = JSON.parse(readFileSync(opt.pads, 'utf8'));
  if (opt.controls) cfg.controls = readFileSync(opt.controls, 'utf8');
  if (opt.padcfg) cfg.padcfg = JSON.parse(readFileSync(opt.padcfg, 'utf8'));
  for (const d of multi.replays) for (const f of readdirSync(d).sort()) if (/\.rpd$/i.test(f)) seedFile(`replay\\${f}`, join(resolve(d), f));
}

// ------------------------------------------------------------ server
rmSync(outDir, { recursive: true, force: true });
mkdirSync(outDir, { recursive: true });
let finish;
const done = new Promise((r) => { finish = r; });
let lastProgress = '';

async function handler(req, res, url) {
  const p = decodeURIComponent(url.pathname);
  if (!p.startsWith('/__dev/')) return false;
  if (p === '/__dev/run.json') { res.writeHead(200, { 'content-type': 'application/json', 'cache-control': 'no-store' }).end(JSON.stringify(cfg)); return true; }
  if (served.has(p)) { await sendFile(req, res, served.get(p)); return true; }
  if (p.startsWith('/__dev/files/')) {
    const [dir, ...rest] = p.slice('/__dev/files/'.length).split('/');
    const root = dir === 'ReACT' ? GAME : dir === 'MeltyBlood' ? BASE : null;
    const file = root && safeJoin(root, '/' + rest.join('/'));
    if (!file) { res.writeHead(404).end(); return true; }
    await sendFile(req, res, file);
    return true;
  }
  const prefix = `/__dev/result/${name}/`;
  if (req.method === 'POST' && p.startsWith(prefix)) {
    const rel = p.slice(prefix.length);
    if (rel === '__progress' || rel === '__done') {
      let body = '';
      for await (const c of req) body += c;
      res.writeHead(204).end();
      const data = JSON.parse(body);
      if (rel === '__progress') { lastProgress = JSON.stringify(data); if (opt.verbose) console.log(`  .. ${lastProgress}`); } else finish(data);
      return true;
    }
    const file = safeJoin(outDir, '/' + rel.replace(/^out\//, ''));
    if (!file) { res.writeHead(403).end(); return true; }
    mkdirSync(dirname(file), { recursive: true });
    await new Promise((ok, bad) => req.pipe(createWriteStream(file)).on('finish', ok).on('error', bad));
    res.writeHead(204).end();
    return true;
  }
  res.writeHead(404).end();
  return true;
}

const headers = opt.coi ? { 'cross-origin-opener-policy': 'same-origin', 'cross-origin-embedder-policy': 'require-corp' } : {};
const server = await startServer({ port: PORT, handler, headers });
const origin = `http://localhost:${PORT}`;
const url = cmd === 'import' ? `${origin}/tests/dev-import.html?src=/__dev/files&report=/__dev/result/${name}`
  : cmd === 'clear' ? `${origin}/tests/dev-import.html?clear=1&report=/__dev/result/${name}`
  : `${origin}/play.html?run=/__dev/run.json&scale=1`;

// ------------------------------------------------------------ browser
const BIN = {
  chrome: process.env.CHROME || '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome',
  firefox: process.env.FIREFOX || '/Applications/Firefox.app/Contents/MacOS/firefox',
};
const profile = join(RECOMP, 'out', 'browser-profiles', browser);
let proc = null;
if (browser === 'chrome') {
  mkdirSync(profile, { recursive: true });
  proc = spawn(BIN.chrome, [
    ...(opt.headless ? ['--headless=new'] : []), `--user-data-dir=${profile}`, '--no-first-run', '--no-default-browser-check',
    '--disable-extensions', '--disable-background-timer-throttling', '--disable-renderer-backgrounding',
    '--disable-backgrounding-occluded-windows', '--window-size=900,700', '--enable-logging=stderr', '--v=0',
    ...(opt.audible ? [] : ['--mute-audio']), ...(opt.audio ? ['--autoplay-policy=no-user-gesture-required'] : []), url,
  ], { stdio: ['ignore', 'ignore', openSync(join(outDir, 'browser.log'), 'w')] }); // the page's console ends up in browser.log
} else if (browser === 'firefox') {
  mkdirSync(profile, { recursive: true });
  // no first-run pages, no session restore prompt after the harness kills the process
  writeFileSync(join(profile, 'user.js'), [
    'user_pref("browser.shell.checkDefaultBrowser", false);', 'user_pref("browser.startup.homepage_override.mstone", "ignore");',
    'user_pref("browser.aboutwelcome.enabled", false);', 'user_pref("datareporting.policy.dataSubmissionEnabled", false);',
    'user_pref("browser.sessionstore.resume_from_crash", false);', 'user_pref("toolkit.telemetry.reportingpolicy.firstRun", false);',
    'user_pref("browser.tabs.warnOnClose", false);', 'user_pref("app.update.enabled", false);',
    'user_pref("devtools.console.stdout.content", true);', // the page's console to browser.log
    // a test browser killed at a timeout counts as a crashed start-up; after three, Firefox
    // waits on a safe-mode prompt, which a headless instance never answers
    'user_pref("toolkit.startup.max_resumed_crashes", -1);',
    ...(opt.audible ? [] : ['user_pref("media.volume_scale", "0.0");']),
    ...(opt.audio ? ['user_pref("media.autoplay.default", 0);', 'user_pref("media.autoplay.blocking_policy", 0);'] : []), '',
  ].join('\n'));
  const log = openSync(join(outDir, 'browser.log'), 'w');
  proc = spawn(BIN.firefox, [...(opt.headless ? ['--headless'] : []), '--no-remote', '--new-instance', '--profile', profile, url], { stdio: ['ignore', log, log] });
} else if (browser === 'safari') {
  spawn('open', ['-a', 'Safari', url], { stdio: 'ignore' });
} else { console.error(`unknown browser ${browser}`); process.exit(2); }

// the browser is ours: do not leave it running (holding its profile) if this script is stopped
for (const sig of ['SIGINT', 'SIGTERM', 'SIGHUP']) process.on(sig, () => { if (proc) proc.kill('SIGTERM'); process.exit(130); });
console.log(`${cmd} in ${browser}: ${url}`);
const t0 = Date.now();
const result = await Promise.race([done, new Promise((r) => setTimeout(() => r({ timeout: true }), TIMEOUT))]);
const seconds = (Date.now() - t0) / 1000;
if (proc && !opt['keep-open']) { proc.kill('SIGTERM'); await new Promise((r) => setTimeout(r, 800)); }
server.close();
server.closeAllConnections?.();
writeFileSync(join(outDir, 'report.json'), JSON.stringify({ browser, command: cmd, seconds, config: cmd === 'run' ? { ...cfg, files: Object.keys(cfg.files), seed: cfg.seed.map((s) => s.path) } : undefined, result }, null, 1));

if (result.timeout) { console.log(`no report within ${TIMEOUT / 1000} s; last progress: ${lastProgress}`); process.exit(3); }
if (result.failed) { console.log(`failed: ${result.message}`); process.exit(1); }
if (cmd === 'clear') {
  console.log(`${result.userAgent}`);
  console.log(result.complete ? `cleared; storage in use now: ${result.storage ? result.storage.usage : 'unknown'} bytes` : `${result.left} files are still present`);
  process.exit(result.complete ? 0 : 1);
}
if (cmd === 'import') {
  console.log(`${result.userAgent}`);
  console.log(result.complete ? `import complete: ${result.copied} copied in ${result.seconds.toFixed(1)} s; ${result.storedBytes != null ? result.storedBytes.toLocaleString('en-US') : '?'} bytes stored` : `import incomplete:\n${result.problems.join('\n')}`);
  process.exit(result.complete ? 0 : 1);
}
const s = result;
console.log(`${s.userAgent}`);
console.log(`renderer: ${s.renderer}; build ${s.build}; visibility ${s.visibility}`);
console.log(`stop: ${s.stop ? s.stop.why : '(none)'}; exit code ${s.exitCode}; frames ${s.frames}`);
if (s.stop) console.log(`  HLE calls ${s.stop.calls}, unknown-target traps ${s.stop.traps}, unimplemented imports ${s.stop.unimplemented}`);
const t = s.timing;
console.log(`  page script at ${t.pageScriptStartMs === undefined ? '-' : t.pageScriptStartMs.toFixed(0)} ms after navigation; mount ${t.mountMs.toFixed(0)} ms, build load ${t.buildLoadMs.toFixed(0)} ms, first frame ${t.firstFrameMs === null ? '-' : t.firstFrameMs.toFixed(0)} ms after the page script (${t.firstFrameSinceNavigationMs ? t.firstFrameSinceNavigationMs.toFixed(0) : '-'} ms after navigation), run ${(t.runMs / 1000).toFixed(2)} s (${(s.frames * 1000 / t.runMs).toFixed(1)} fps overall)`);
if (s.memory) console.log(`  memory: ${s.memory.totalMiB} MiB wasm memory; non-zero pages: guest ${s.memory.guestMiB.toFixed(1)} MiB (highest address ${s.memory.highestGuestAddress.toString(16)}), host ${s.memory.hostMiB.toFixed(1)} MiB`);
console.log(`  reads: ${s.reads.readsSync} from cache, ${s.reads.readsAsync} awaited (${s.reads.readWaitMs.toFixed(0)} ms suspended), ${(s.reads.bytesRead / 1048576).toFixed(1)} MiB; fiber switches ${s.fibers}`);
if (s.reads.trimmed !== undefined) console.log(`  imported files: ${s.reads.trimmed} trimmed, ${s.reads.storedBytes.toLocaleString('en-US')} bytes stored; reads of dropped bytes: ${s.reads.gapReads}${s.reads.gapReads ? ` ${JSON.stringify(s.reads.gapReadList)}` : ''}`);
console.log(`results in ${outDir} (${seconds.toFixed(1)} s)`);
process.exit(s.exitCode === 0 ? 0 : 1);
