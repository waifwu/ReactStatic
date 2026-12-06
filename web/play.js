// The game page: mounts the imported files, loads the locally built wasm and runs it.
//
// The wasm (recompiler/out/web/mbr-<mode>.mjs + .wasm) is built on this machine from the
// user's own mbr.exe and is never part of the repository; the static server maps it to
// ./build/. This page is only the host: canvas, keyboard, files, and the run report.
//
// Stored settings from the settings page apply where no URL parameter says otherwise
// (lib/settings-store.js), except in unattended runs.
//
// URL parameters:
//   mode=jspi|asyncify   which build to load (default: jspi when the browser has it)
//   build=NAME           load build/NAME.mjs instead (experiment builds)
//   scale=N|fit          canvas size: N x 640x480, or as large as the window allows (default fit)
//   scaling=sharp|pixels|smooth|upscale  how the picture is enlarged (lib/settings-store.js SCALINGS;
//                        default sharp, pixels in unattended runs); smooth=1 is scaling=smooth
//   run=URL              a run configuration (JSON) for unattended runs, see recompiler/tools/webrun.mjs
//   sound=0|1            sound off or on (default: on when the game runs in real time, which is
//                        always the case here except in unattended runs; MBR_SOUND)
//   mute=1               sound runs, but through a gain of 0 (measurements without speakers)
//   audioLatency=MS      how far the audio device plays behind the game's mix (default 25)
//   integer=1            scale by whole multiples only; fullscreen=off, escape=browser: see lib/fullscreen.js
//
// A run configuration is { env, files, seed, resetUser, report, collect }:
//   env        MBR_* variables for the runtime (recompiler/README.md)
//   files      { "/in/script.txt": "text" } written to the in-memory file system first
//   seed       [{ path: "C:\\...\\cfg.cfg", url }] fetched and written to the user area
//   resetUser  true: empty the user area first (a fresh "overlay")
//   report     URL prefix; every output file and a summary are POSTed there
//   persist    false: do not write the user area back to OPFS when the run ends
//   keys       [{ frame, code, down }] KeyboardEvents dispatched at those frames (tests the
//              real keyboard path; scripts in env.MBR_INPUT bypass it)
//   pads       [{ frame, pads: [...] }] Gamepad API states to inject; controls: MBR_CONTROLS text
//              (lib/controls-host.js)
//   audio      { autostart, mute, latency }: start the sound without a gesture (only where the
//              browser allows autoplay), muted, with this latency in ms

import { mountGameFs } from './lib/vfs.js';
import { pageSettings, holdGameLock } from './lib/settings-store.js';
import { hasJspi, installJspi } from './lib/jspi.js';
import { createAudioOutput } from './lib/audio.js';
import { attachControls } from './lib/controls-host.js';
import { setupFullscreen } from './lib/fullscreen.js';
import { portStartAppCfg, encodeCfgCfg, firstStartCfgBody, newSeed } from './lib/gamecfg.js';

const params = new URLSearchParams(location.search);
const $ = (id) => document.getElementById(id);
const prefs = pageSettings(params); // settings page + URL parameters (settings.html)

// The game folder as the game sees it. The same strings as in the native build, so that
// paths the game keeps in memory are identical in both.
export const GUEST_DIR = 'C:\\Games\\MeltyBloodReACT';
export const BASE_DIR = 'C:\\Games\\MeltyBlood';
const MOUNTS = [{ path: GUEST_DIR, dir: 'ReACT' }, { path: BASE_DIR, dir: 'MeltyBlood' }];

function show(kind, html) {
  const m = $('message');
  m.className = `banner ${kind}`;
  m.innerHTML = html;
  m.hidden = false;
}
function status(text) { $('status').textContent = text; console.log(`[play] ${text}`); }
const esc = (s) => String(s).replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));

// ------------------------------------------------------------ canvas size
function layoutCanvas() {
  const canvas = $('canvas');
  const scale = prefs.scale;
  let w;
  if (scale === 'fit') {
    // the window less the bar, the stage's padding (12 + 12) and a message shown above the canvas
    const msg = $('message'), msgH = msg.hidden ? 0 : msg.offsetHeight + 12;
    const availW = window.innerWidth - 16, availH = window.innerHeight - $('bar').offsetHeight - 24 - msgH;
    w = Math.max(320, Math.min(availW, Math.floor(availH * 4 / 3)));
  } else {
    w = 640 * Math.max(1, Number(scale) || 1);
  }
  canvas.style.width = `${w}px`;
  canvas.style.height = `${Math.round(w * 3 / 4)}px`;
  canvas.style.imageRendering = prefs.scaling === 'smooth' ? 'auto' : 'pixelated';
}

// ------------------------------------------------------------ host object for the runtime
function makeHost(fs, cfg) {
  const host = {
    fs,
    stats: { readsSync: 0, readsAsync: 0, readWaitMs: 0, bytesRead: 0, readErrors: 0 },
    listing: [],
    stop: null,
    frames: 0,
    frameTimes: cfg.collect ? [] : null, // [frame, presented, ms] triples, flat
    canvasShots: {},
    recent: [],
    onFrame(frame, presented, t) {
      host.frames = frame;
      if (host.frameTimes) host.frameTimes.push(frame, presented, t);
      const r = host.recent;
      r.push(t);
      if (r.length > 120) r.shift();
      if (frame % 30 === 0 && r.length > 1) {
        const fps = (r.length - 1) * 1000 / (r[r.length - 1] - r[0]);
        status(`frame ${frame}, ${fps.toFixed(1)} fps`);
        if (host.onProgress) host.onProgress(frame, fps);
      }
    },
    onCanvas(frame, canvas) { host.canvasShots[frame] = canvas.toDataURL('image/png'); },
    onStop(why, ok, calls, traps, unimplemented) { host.stop = { why, ok, calls, traps, unimplemented }; },
  };
  return host;
}

// Memory actually used: 64 KiB pages of the wasm memory that hold anything but zeros,
// below and above the guest/host boundary. Untouched pages cost nothing on a 64-bit OS.
function touchedPages(buffer, boundary) {
  const words = new Uint32Array(buffer, 0, buffer.byteLength >>> 2);
  const pageWords = 16384;
  let guest = 0, host = 0, highest = 0;
  for (let p = 0; p * pageWords < words.length; p++) {
    const end = Math.min(words.length, (p + 1) * pageWords);
    let used = false;
    for (let i = p * pageWords; i < end; i++) if (words[i] !== 0) { used = true; break; }
    if (!used) continue;
    if (p * 65536 < boundary) { guest++; highest = p; } else host++;
  }
  return { guestMiB: guest / 16, hostMiB: host / 16, highestGuestAddress: (highest + 1) * 65536, totalMiB: buffer.byteLength / 1048576 };
}

function glRenderer() {
  try {
    const gl = document.createElement('canvas').getContext('webgl2');
    if (!gl) return 'no WebGL2';
    const ext = gl.getExtension('WEBGL_debug_renderer_info');
    const r = ext ? gl.getParameter(ext.UNMASKED_RENDERER_WEBGL) : gl.getParameter(gl.RENDERER);
    const lose = gl.getExtension('WEBGL_lose_context');
    if (lose) lose.loseContext();
    return r;
  } catch (e) { return `error: ${e.message}`; }
}

// ------------------------------------------------------------ sound: the prompt and the gesture
function soundUi(a) {
  const b = $('sound');
  b.hidden = false;
  b.disabled = a.state !== 'waiting';
  b.className = `sound ${a.state}`;
  b.textContent = {
    waiting: 'Sound is off: click here or press any key to start it',
    starting: 'Starting sound…',
    on: a.ctx ? `Sound on${a.summary().mute ? ' (muted)' : ''}` : 'Sound on',
    failed: `No sound: ${a.error}`,
  }[a.state] || 'Sound off';
}

function wireSound(audio, autostart) {
  const go = () => {
    if (audio.state === 'waiting') audio.start();
    else if (audio.ctx && audio.ctx.state === 'suspended' && document.visibilityState === 'visible') audio.ctx.resume(); // a context started without a gesture (autostart) waits for one
  };
  $('sound').addEventListener('click', go);
  // any gesture on the page starts it, the game's own keys included (they still reach the game)
  window.addEventListener('pointerdown', go, true);
  window.addEventListener('keydown', go, true);
  if (autostart) {
    const tryStart = setInterval(() => { if (audio.state === 'waiting') { clearInterval(tryStart); go(); } }, 50);
  }
}

// ------------------------------------------------------------ user-area helpers for unattended runs
function emptyUserArea(fs) {
  const walk = (dir) => {
    for (const e of fs.list(dir)) {
      if (e.area !== 'user') continue;
      const p = `${dir}\\${e.name}`;
      if (e.isDir) walk(p); else fs.unlink(p);
    }
  };
  for (const m of MOUNTS) walk(m.path);
}

async function post(url, body, type) {
  const r = await fetch(url, { method: 'POST', body, headers: { 'content-type': type || 'application/octet-stream' } });
  if (!r.ok) throw new Error(`POST ${url}: ${r.status}`);
}

function readTree(FS, dir, out = []) {
  let names;
  try { names = FS.readdir(dir); } catch { return out; }
  for (const n of names) {
    if (n === '.' || n === '..') continue;
    const p = `${dir}/${n}`;
    const st = FS.stat(p);
    if (FS.isDir(st.mode)) readTree(FS, p, out); else out.push(p);
  }
  return out;
}

// ------------------------------------------------------------ main
async function main() {
  layoutCanvas();
  window.addEventListener('resize', layoutCanvas);
  const fullscreen = setupFullscreen({ stage: $('stage'), canvas: $('canvas'), button: $('fullscreen'), relayout: layoutCanvas, params, auto: !params.get('run'), scaling: prefs.scaling });
  window.mbrFullscreen = fullscreen;
  // The bar grows after this first layout (the full-screen, sound and Controls buttons, the
  // status), and a message can appear above the canvas: fit again whenever either changes size,
  // or the body (at least the window's height) does, which also catches a resize seen mid-way.
  // The new layout waits for the next frame: changing sizes inside the observer's callback can
  // make the browser report a "ResizeObserver loop".
  if (typeof ResizeObserver === 'function') {
    let pending = 0;
    const refit = new ResizeObserver(() => {
      if (!pending) pending = requestAnimationFrame(() => { pending = 0; fullscreen.layout(); });
    });
    refit.observe($('bar'));
    refit.observe($('message'));
    refit.observe(document.body);
  }
  const t0 = performance.now();
  const timing = {};

  let cfg = { env: {}, files: {}, seed: [], collect: false };
  if (params.get('run')) {
    const r = await fetch(params.get('run'), { cache: 'no-store' });
    if (!r.ok) { show('error', `Run configuration ${esc(params.get('run'))} could not be loaded (${r.status}).`); return; }
    cfg = { env: {}, files: {}, seed: [], collect: true, ...(await r.json()) };
  }
  const fail = async (msg, extra = {}) => {
    show('error', msg);
    if (cfg.report) await post(`${cfg.report}/__done`, JSON.stringify({ failed: true, message: msg.replace(/<[^>]+>/g, ''), userAgent: navigator.userAgent, ...extra }), 'application/json').catch(() => {});
  };

  // 1. the imported files
  status('Opening the imported game files…');
  let fs;
  try {
    // A 256 MiB block cache keeps what a match loaded for the next load of the same characters
    // and stage (64 MiB was evicted 65 times in one VS COM match), and 4 MiB of read-ahead turns
    // the game's piece-by-piece archive reads into fewer fetches (lib/vfs.js readAhead).
    fs = await mountGameFs({ mode: 'async', mounts: MOUNTS, cwd: GUEST_DIR, cacheBytes: 256 << 20, readAhead: 4 << 20, ...(cfg.vfs || {}) });
  } catch (e) {
    if (e && e.code === 'ENOENT') {
      await fail(`The game files have not been imported into this browser yet, or the import is incomplete.<br><small>${esc(e.message)}</small><br>Open the <a href="./index.html">import page</a>, import your files, then come back.`);
    } else if (e && e.code === 'EBUSY') {
      await fail('The game files are in use by another tab of this site. Close it and reload.');
    } else {
      await fail(`The browser's private storage could not be opened: ${esc(e && e.message || e)}`);
    }
    return;
  }
  timing.mountMs = performance.now() - t0;

  // 2. the local build
  const mode = params.get('mode') || cfg.mode || (hasJspi ? 'jspi' : 'asyncify');
  const buildName = params.get('build') || cfg.build || `mbr-${mode}`;
  if (mode === 'jspi' && !hasJspi) { await fail('This browser has no WebAssembly stack switching (JSPI). Load the page with <code>?mode=asyncify</code>.'); return; }
  status(`Loading the game build (${buildName})…`);
  const buildUrl = new URL(`./build/${buildName}.mjs`, import.meta.url).href;
  let createMbr;
  const tb = performance.now();
  try {
    ({ default: createMbr } = await import(buildUrl));
  } catch (e) {
    await fail(`The game build <code>build/${esc(buildName)}.mjs</code> was not found.<br>It is compiled on your machine from your own <code>mbr.exe</code> and is not part of this site:<br><code>make -C recompiler gen &amp;&amp; make -C recompiler wasm${mode === 'asyncify' ? ' WASM_MODE=asyncify' : ''}</code><br>then serve with <code>node web/tools/serve.mjs</code>, which maps <code>recompiler/out/web/</code> to <code>build/</code>.<br><small>${esc(e && e.message || e)}</small>`);
    return;
  }

  // 3. run configuration
  if (cfg.resetUser) emptyUserArea(fs);
  for (const s of cfg.seed || []) {
    const r = await fetch(s.url, { cache: 'no-store' });
    if (!r.ok) { await fail(`Seed file ${esc(s.url)} could not be fetched (${r.status}).`); return; }
    fs.writeFile(s.path, new Uint8Array(await r.arrayBuffer()));
  }
  const exe = await fs.readAt(`${GUEST_DIR}\\mbr.exe`, 0, fs.size(`${GUEST_DIR}\\mbr.exe`));
  const unattended = !!params.get('run');
  // A first start in this browser: 32-bit colour and textures (lib/gamecfg.js PORT_START), with
  // the cfg.cfg of a first start, without which the game would reset app.cfg to its own 16-bit
  // defaults. Files that exist, imported or saved, are the player's and stay as they are.
  if (!unattended && !fs.exists(`${GUEST_DIR}\\app.cfg`) && !fs.exists(`${GUEST_DIR}\\cfg.cfg`)) {
    fs.writeFile(`${GUEST_DIR}\\app.cfg`, portStartAppCfg());
    fs.writeFile(`${GUEST_DIR}\\cfg.cfg`, encodeCfgCfg(firstStartCfgBody(), newSeed()));
  }
  const env = {
    MBR_EXE: '/mbr.exe', MBR_GUEST_DIR: GUEST_DIR, MBR_OVERLAY: '/overlay',
    MBR_LOG: unattended ? '/out/hle.log' : '/dev/null', MBR_OUT: '/out/frames',
    ...(unattended ? {} : { MBR_FRAMES_LOG: '0' }),
    ...prefs.env,
    ...cfg.env,
  };
  if (params.get('pace')) env.MBR_PACE = params.get('pace');
  if (params.get('sound')) env.MBR_SOUND = params.get('sound') === '0' ? '0' : '1';

  const host = makeHost(fs, cfg);
  attachControls(host, { fs, guestDir: GUEST_DIR, unattended, runCfg: cfg }); // keys, controllers, the Controls panel
  host.onDisplayMode = fullscreen.gameMode; // the game's own full-screen setting (runtime/host_display.c)
  const audioCfg = cfg.audio || {};
  const audio = createAudioOutput({
    workletUrl: new URL('./lib/audio-worklet.js', import.meta.url).href,
    latency: Number(params.get('audioLatency') || audioCfg.latency || prefs.audioLatency) / 1000,
    mute: params.get('mute') === '1' || !!audioCfg.mute,
    volume: prefs.volume,
    onState: soundUi,
  });
  host.audio = audio;
  wireSound(audio, !!audioCfg.autostart);
  const stderr = [];
  let exitCode = null;
  let resolveExit;
  const exited = new Promise((r) => { resolveExit = r; });
  if (cfg.report) {
    let last = 0;
    host.onProgress = (frame, fps) => {
      const now = performance.now();
      if (now - last < 2000) return;
      last = now;
      post(`${cfg.report}/__progress`, JSON.stringify({ frame, fps }), 'application/json').catch(() => {});
    };
  }

  // How a run ends. exit() in the runtime calls onExit and throws an ExitStatus through
  // the wasm frames; with other stacks suspended (guest threads) only the throw may arrive,
  // and it surfaces wherever the game was last resumed from: callMain, a fiber's promise,
  // an event callback or a promise job. A wasm trap (out-of-bounds access, unreachable,
  // stack overflow) arrives the same ways. All of them end up in `thrown`.
  const finishRun = (code) => { if (exitCode === null) { exitCode = code; resolveExit(); } };
  const thrown = (e) => {
    if (e && e.name === 'ExitStatus') { finishRun(e.status); return; }
    stderr.push(`fatal: ${e && e.name ? `${e.name}: ${e.message}\n` : ''}${e && e.stack || e}`);
    console.error(stderr[stderr.length - 1]);
    finishRun(136);
  };
  // The runtime also reports its own stop (hle_stop, after flushing its files) just before
  // exit(). Emscripten 7 with Asyncify swallows the ExitStatus when other stacks are still
  // suspended and does not call onExit, so that report is what ends the run there.
  const recordStop = host.onStop;
  host.onStop = (why, ok, ...rest) => { recordStop(why, ok, ...rest); setTimeout(() => finishRun(ok ? 0 : 2), 0); };
  window.addEventListener('error', (e) => {
    // The browser reports a ResizeObserver whose callback changed sizes as an error event with
    // no error object: it is the page's layout, not the game, and must not end the run.
    if (!e.error && /ResizeObserver loop/.test(e.message || '')) return;
    thrown(e.error || e.message);
  });
  window.addEventListener('unhandledrejection', (e) => thrown(e.reason));

  status('Starting…');
  holdGameLock(); // the settings page warns while the game runs (it writes its settings back)
  let Module;
  try {
    const arg = {
      canvas: $('canvas'),
      mbr: host,
      locateFile: (p) => new URL(`./build/${p}`, import.meta.url).href,
      print: (line) => { stderr.push(line); },
      printErr: (line) => { stderr.push(line); console.log(line); },
      preRun: [(M) => {
        Object.assign(M.ENV, env);
        M.FS.writeFile('/mbr.exe', exe);
        M.FS.mkdirTree('/out/frames');
        for (const [path, text] of Object.entries(cfg.files || {})) {
          M.FS.mkdirTree(path.slice(0, path.lastIndexOf('/')) || '/');
          M.FS.writeFile(path, text);
        }
      }],
      onExit: (code) => finishRun(code),
      onAbort: (what) => { stderr.push(`abort: ${what}`); finishRun(134); },
      mbrFiberFailed: thrown, // a guest thread other than the main one ended the run or trapped
    };
    if (mode === 'jspi') {
      await new Promise((resolve, reject) => {
        arg.onInstantiateError = reject;
        installJspi(arg, new URL(`./build/${buildName}.wasm`, import.meta.url).href);
        createMbr(arg).then((M) => { Module = M; resolve(); }, reject);
      });
    } else {
      Module = await createMbr(arg);
    }
  } catch (e) {
    const text = String(e && e.message || e);
    // the build's memory is one fixed block of 480 MiB (recompiler/runtime/layout.h); see web-bundle/play.js
    if (/out of memory|allocat|enough memory|memory pages/i.test(text)) {
      await fail(`The browser could not set aside the memory the game needs (480 MB in one block).<br><small>${esc(text)}</small>`, { outOfMemory: true });
    } else {
      await fail(`The game build could not be started: ${esc(text)}`);
    }
    return;
  }
  timing.buildLoadMs = performance.now() - tb;
  const tStart = performance.now();
  timing.toStartMs = tStart - t0;
  let firstFrame = null;
  const onFrame = host.onFrame;
  const keys = (cfg.keys || []).slice().sort((a, b) => a.frame - b.frame);
  host.onFrame = (frame, presented, t) => {
    if (firstFrame === null) { firstFrame = t; $('canvas').focus(); }
    while (keys.length && keys[0].frame <= frame) {
      const k = keys.shift();
      window.dispatchEvent(new KeyboardEvent(k.down ? 'keydown' : 'keyup', { code: k.code, bubbles: true, cancelable: true }));
    }
    onFrame(frame, presented, t);
  };
  try {
    const r = Module._mbr_main(); // a promise in the JSPI build; in the Asyncify build it returns at the first suspension
    if (r && typeof r.then === 'function') r.catch(thrown);
  } catch (e) {
    thrown(e);
  }
  await exited;
  if (host.removeKeyboard) host.removeKeyboard();

  // 4. the run is over
  const tEnd = performance.now();
  if (cfg.persist !== false) await fs.flush().catch((e) => stderr.push(`user-area flush failed: ${e.message}`));
  const summary = {
    build: buildName, mode, userAgent: navigator.userAgent, renderer: glRenderer(),
    exitCode, stop: host.stop, frames: host.frames,
    // performance.now() counts from the navigation start: *SinceNavigation includes loading the page itself
    timing: { ...timing, firstFrameMs: firstFrame === null ? null : firstFrame - t0, firstFrameSinceNavigationMs: firstFrame, pageScriptStartMs: t0, runMs: tEnd - tStart },
    reads: { ...host.stats, cache: fs.cache ? { ...fs.cache.stats } : null,
      trimmed: fs.info.trimmed, storedBytes: fs.info.storedBytes, gapReads: fs.info.gapReads, gapReadList: fs.info.gapReadList },
    fibers: Module.mbrFibers ? Module.mbrFibers.switches : 0,
    crossOriginIsolated: self.crossOriginIsolated === true,
    devicePixelRatio: window.devicePixelRatio,
    visibility: document.visibilityState,
    memory: cfg.collect && host.heap ? touchedPages(host.heap.buffer, 0x1a000000 /* GUEST_TOP, recompiler/runtime/layout.h */) : null,
    audio: audio.summary(),
    display: fullscreen.gameState, // the game's display mode as last reported by the runtime (lib/fullscreen.js)
  };
  const ok = exitCode === 0;
  status(ok ? `Stopped: ${host.stop ? host.stop.why : 'exit'}` : 'Stopped with an error');
  if (!ok) show('error', `The game stopped: ${esc(host.stop ? host.stop.why : `exit code ${exitCode}`)}<pre>${esc(stderr.slice(-25).join('\n'))}</pre>`);
  else if (!unattended) show('info', 'The game has ended. Reload the page to start it again.');
  window.mbrRun = { summary, stderr, host, Module };

  if (cfg.report) {
    try {
      for (const p of readTree(Module.FS, '/out')) await post(`${cfg.report}${p}`, Module.FS.readFile(p));
      for (const [frame, dataUrl] of Object.entries(host.canvasShots)) {
        const bin = atob(dataUrl.slice(dataUrl.indexOf(',') + 1));
        const bytes = Uint8Array.from(bin, (c) => c.charCodeAt(0));
        await post(`${cfg.report}/out/frames/canvas_${String(frame).padStart(6, '0')}.png`, bytes);
      }
      await post(`${cfg.report}/out/stderr.txt`, stderr.join('\n') + '\n', 'text/plain');
      if (host.frameTimes) await post(`${cfg.report}/out/frametimes.json`, JSON.stringify(host.frameTimes), 'application/json');
      await post(`${cfg.report}/__done`, JSON.stringify(summary), 'application/json');
      status(`${$('status').textContent} (results sent)`);
    } catch (e) {
      show('error', `Sending the results failed: ${esc(e.message)}`);
    }
  }
}

main().catch((e) => { show('error', `Unexpected error: ${esc(e && e.stack || e)}`); });
