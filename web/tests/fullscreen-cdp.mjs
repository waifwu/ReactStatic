#!/usr/bin/env node
// Checks web/lib/fullscreen.js in a real Chrome: tests/browser/fullscreen.html (no game
// needed), driven over the DevTools protocol, whose input events carry user activation, so
// the Fullscreen API grants real fullscreen as it would to a person's click or key press.
//
//   node web/tests/fullscreen-cdp.mjs [--port 8673] [--headed] [--query integer=1]
//
// Starts its own static server on --port and Chrome (new headless mode unless --headed) with
// a throwaway profile. Prints one line per check and exits 1 if any fails. No npm packages.
// What it cannot show: how the browser's own fullscreen UI looks, or a real display's size.

import { spawn } from 'node:child_process';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { startServer } from '../tools/serve.mjs';

const args = process.argv.slice(2);
const opt = (k, d) => { const i = args.indexOf(`--${k}`); return i < 0 ? d : args[i + 1]; };
const PORT = Number(opt('port', 8673));
const QUERY = opt('query', 'integer=1');
const HEADED = args.includes('--headed');
const CHROME = process.env.CHROME || '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome';

const server = await startServer({ port: PORT });
const profile = mkdtempSync(join(tmpdir(), 'mbr-fs-'));
const proc = spawn(CHROME, [...(HEADED ? [] : ['--headless=new']), `--user-data-dir=${profile}`, '--no-first-run',
  '--no-default-browser-check', '--remote-debugging-port=0', '--window-size=1200,800', 'about:blank'], { stdio: ['ignore', 'ignore', 'pipe'] });
const wsUrl = await new Promise((resolve, reject) => {
  let buf = '';
  proc.stderr.on('data', (d) => { buf += d; const m = buf.match(/DevTools listening on (ws:\S+)/); if (m) resolve(m[1]); });
  setTimeout(() => reject(new Error('Chrome did not start')), 15000);
});
const port = new URL(wsUrl).port;
const targets = await (await fetch(`http://127.0.0.1:${port}/json/list`)).json();
const ws = new WebSocket(targets.find((t) => t.type === 'page').webSocketDebuggerUrl);
await new Promise((r) => ws.addEventListener('open', r));
let seq = 0;
const pending = new Map();
ws.addEventListener('message', (m) => { const d = JSON.parse(m.data); if (d.id && pending.has(d.id)) { pending.get(d.id)(d); pending.delete(d.id); } });
const send = (method, params = {}) => new Promise((resolve) => { const id = ++seq; pending.set(id, resolve); ws.send(JSON.stringify({ id, method, params })); });
const evaluate = async (expr) => (await send('Runtime.evaluate', { expression: expr, awaitPromise: true, returnByValue: true })).result.result.value;
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function click(selector) {
  const box = await evaluate(`(() => { const r = document.querySelector(${JSON.stringify(selector)}).getBoundingClientRect(); return [r.x + r.width / 2, r.y + r.height / 2]; })()`);
  for (const type of ['mousePressed', 'mouseReleased']) await send('Input.dispatchMouseEvent', { type, x: box[0], y: box[1], button: 'left', clickCount: 1 });
}
const KEYS = { Enter: [13, '\r'], KeyN: [78, 'n'], KeyM: [77, 'm'], Escape: [27, ''], AltLeft: [18, ''] };
async function key(code, type, modifiers = 0) {
  const [vk, text] = KEYS[code];
  await send('Input.dispatchKeyEvent', { type: type === 'down' ? (text && !modifiers ? 'keyDown' : 'rawKeyDown') : 'keyUp', code, key: code.replace(/^Key/, '').replace('AltLeft', 'Alt'),
    windowsVirtualKeyCode: vk, modifiers, ...(type === 'down' && text && !modifiers ? { text } : {}) });
}
const state = () => evaluate(`(() => { const r = document.getElementById('canvas').getBoundingClientRect(); return { fs: document.fullscreenElement ? document.fullscreenElement.id : null,
  w: r.width, h: r.height, dpr: devicePixelRatio, inner: [innerWidth, innerHeight], idle: document.getElementById('stage').classList.contains('mbr-idle'),
  rendering: getComputedStyle(document.getElementById('canvas')).imageRendering, log: document.getElementById('log').textContent }; })()`);

let failed = 0;
const check = (name, ok, detail) => { console.log(`${ok ? 'ok  ' : 'FAIL'} ${name}${detail ? `: ${detail}` : ''}`); if (!ok) failed++; };
try {
  await send('Page.enable');
  await send('Runtime.enable');
  await send('Page.bringToFront');
  await send('Emulation.setFocusEmulationEnabled', { enabled: true }); // a page that is not frontmost may not go fullscreen
  await send('Page.navigate', { url: `http://localhost:${PORT}/tests/browser/fullscreen.html?${QUERY}` });
  await sleep(1200);
  const integer = /integer=1/.test(QUERY);
  let s = await state();
  check('windowed layout', s.fs === null && Math.abs(s.w / s.h - 4 / 3) < 0.01 && (!integer || Number.isInteger(s.w * s.dpr / 640)), `${s.w}x${s.h} css px at dpr ${s.dpr}`);
  await click('#fullscreen');
  await sleep(1000);
  s = await state();
  const k = s.w * s.dpr / 640;
  check('button enters fullscreen', s.fs === 'stage', `fullscreen element ${s.fs}, window ${s.inner.join('x')}`);
  check('fullscreen scaling', Math.abs(s.w / s.h - 4 / 3) < 0.01 && (integer ? Number.isInteger(k) : Math.abs(s.h - s.inner[1]) < 1 || Math.abs(s.w - s.inner[0]) < 1),
    `canvas ${s.w}x${s.h} css px = ${(s.w * s.dpr).toFixed(1)}x${(s.h * s.dpr).toFixed(1)} device px (x${k.toFixed(3)}), ${s.rendering}`);
  // a game key held across a fullscreen change is released; Alt+Enter leaves, and Enter does not reach the game
  await key('KeyN', 'down');
  await key('AltLeft', 'down', 1);
  await key('Enter', 'down', 1);
  await key('Enter', 'up', 1);
  await key('AltLeft', 'up');
  await sleep(1000);
  s = await state();
  check('Alt+Enter leaves fullscreen', s.fs === null, `fullscreen element ${s.fs}`);
  check('Enter of Alt+Enter not seen by the game', !/game key down Enter/.test(s.log));
  check('held keys released on the change', /blur: keys released/.test(s.log));
  await key('KeyN', 'up');
  // the game takes exclusive mode: the next key press enters fullscreen
  await click('#game');
  await sleep(200);
  await key('KeyM', 'down');
  await key('KeyM', 'up');
  await sleep(1000);
  s = await state();
  check('game setting: first key press enters fullscreen', s.fs === 'stage', `fullscreen element ${s.fs}`);
  check('the key press still reaches the game', /game key down KeyM/.test(s.log));
  await sleep(2300);
  s = await state();
  check('pointer hidden after 2 s idle', s.idle);
  // Escape: with Keyboard Lock the game gets it and fullscreen stays; without, it leaves
  const locked = await evaluate('!!(navigator.keyboard && navigator.keyboard.lock)');
  await key('Escape', 'down');
  await key('Escape', 'up');
  await sleep(800);
  s = await state();
  const gotEsc = /game key down Escape/.test(s.log);
  console.log(`info Escape (Keyboard Lock ${locked ? 'available' : 'absent'}): fullscreen ${s.fs ? 'kept' : 'left'}, game ${gotEsc ? 'got' : 'did not get'} Escape`);
  // the game leaves exclusive mode: a fullscreen it caused ends
  await evaluate('fs.gameMode(false, 1470, 956, 32)');
  await sleep(800);
  s = await state();
  check('game leaves exclusive mode: auto fullscreen ends', s.fs === null, `fullscreen element ${s.fs}`);
} finally {
  ws.close();
  proc.kill();
  await new Promise((r) => proc.once('exit', r));
  await new Promise((r) => server.close(r));
  rmSync(profile, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });
}
process.exit(failed ? 1 : 0);
