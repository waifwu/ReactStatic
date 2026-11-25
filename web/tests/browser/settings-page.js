// Drives settings.html in an iframe through its DOM (radio buttons, check boxes, number
// fields, the Save / Reset / Default buttons), for each launcher choice the original was run
// with under Wine, and reports the files the page wrote (base64) to /__report. The runner,
// web/tests/settings-page.mjs, compares them with the original's files byte for byte.
// Query: ?leave=game leaves settings for a game run afterwards (see the runner).

import { mountGameFs } from '../../lib/vfs.js';
import { decodeCfgCfg, firstStartCfgBody, TEXTURE_GROUPS, FIRST_START_APP_CFG, parseAppCfg, buildAppCfg, portStartAppCfg } from '../../lib/gamecfg.js';
import { STORAGE_KEY } from '../../lib/settings-store.js';

const q = new URLSearchParams(location.search);
const out = document.getElementById('out');
const frame = document.getElementById('page');
const log = (s) => { out.textContent += s + '\n'; };
const results = [];
const files = {};
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const b64 = (u8) => { let s = ''; for (let i = 0; i < u8.length; i += 0x8000) s += String.fromCharCode(...u8.subarray(i, i + 0x8000)); return btoa(s); };
const hex = (u8) => Array.from(u8, (b) => b.toString(16).padStart(2, '0')).join('');
const report = (body) => fetch('/__report', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify(body) });
const progress = (msg) => report({ progress: msg }).catch(() => {});

async function check(name, fn) {
  progress(name);
  try { const detail = await fn(); results.push({ name, ok: true, detail: detail || '' }); log(`ok   ${name}${detail ? `: ${detail}` : ''}`); }
  catch (e) { results.push({ name, ok: false, detail: e.message }); log(`FAIL ${name}: ${e.message}`); }
}
const assert = (c, m) => { if (!c) throw new Error(m); };

async function clearUser() {
  const fs = await mountGameFs({ requireComplete: false, autoFlushMs: null, cacheBytes: 0 });
  try {
    for (const n of ['app.cfg', 'cfg.cfg', '_ex.cfg']) {
      const p = `C:\\ReACT\\${n}`;
      const st = fs.stat(p);
      if (st && st.area === 'user') fs.unlink(p);
    }
    await fs.flush();
  } finally { await fs.unmount(); }
  localStorage.removeItem(STORAGE_KEY);
}

let W, D;
async function openPage() {
  frame.src = `../../settings.html?t=${Date.now()}`;
  await new Promise((r) => frame.addEventListener('load', r, { once: true }));
  W = frame.contentWindow; D = frame.contentDocument;
  for (let i = 0; i < 200 && D.documentElement.dataset.ready !== '1'; i++) await sleep(25);
  assert(D.documentElement.dataset.ready === '1', 'settings page did not get ready');
}
const el = (sel) => { const e = D.querySelector(sel); assert(e, `no element ${sel}`); return e; };
const click = (sel) => el(sel).click();
function setValue(sel, v) {
  const e = el(sel);
  e.value = String(v);
  e.dispatchEvent(new Event('input', { bubbles: true }));
  e.dispatchEvent(new Event('change', { bubbles: true }));
}
async function waitMessage(prefix) {
  for (let i = 0; i < 800; i++) { // 20 s: a save mounts the whole file layer
    const m = D.getElementById('message');
    if (!m.hidden && m.textContent.startsWith(prefix)) return m.textContent;
    if (!m.hidden && m.className.includes('error') && !m.textContent.startsWith(prefix)) throw new Error(m.textContent);
    await sleep(25);
  }
  throw new Error(`no "${prefix}" message`);
}
async function saveViaButton() {
  assert(!el('#save').disabled, 'Save is disabled although something changed');
  D.getElementById('message').hidden = true; // wait for this save's message, not the last one
  click('#save');
  return waitMessage('Saved');
}
async function resetViaButton() {
  D.getElementById('message').hidden = true;
  click('#reset');
  await sleep(50);
  assert(D.getElementById('confirm').open, 'no confirmation dialog');
  click('#confirm-ok');
  return waitMessage('Defaults restored');
}
async function grab(name) {
  const f = await W.mbSettings.files();
  files[name] = { app: f['app.cfg'] ? b64(f['app.cfg']) : null, cfg: f['cfg.cfg'] ? b64(f['cfg.cfg']) : null };
  return f;
}
const texRadio = (key, depth) => `input[name="tex-${key}"][value="${depth}"]`;
// Without app.cfg the page shows the port's first start (32-bit); the original's launcher opens
// with the game's (16-bit colour, a 16/32 texture mix). The cases put the form there first, so
// the same clicks are compared with the original's files.
function originalFirstStart() {
  const a = parseAppCfg(buildAppCfg({}, FIRST_START_APP_CFG));
  click(`input[name="colorDepth"][value="${a.colorDepth}"]`);
  for (const g of TEXTURE_GROUPS) click(texRadio(g.key, a.textures[g.key]));
}

// [case, starts from a clean user area?, what to do on the page]
const CASES = [
  ['base', true, async () => saveViaButton()], // nothing chosen in the original's launcher
  ['win32', true, async () => { click('input[name="colorDepth"][value="32"]'); return saveViaButton(); }],
  ['keep32', false, async () => 'nothing changed: the files from win32 stay'],
  ['det32', true, async () => { for (const g of TEXTURE_GROUPS) click(texRadio(g.key, 32)); return saveViaButton(); }],
  ['det16', true, async () => { for (const g of TEXTURE_GROUPS) click(texRadio(g.key, 16)); return saveViaButton(); }],
  ['evasion', true, async () => { click('#evasion'); return saveViaButton(); }],
  ['detdefault', true, async () => { click('#detail-default'); return saveViaButton(); }],
  ['speed90', true, async () => { setValue('#gameSpeed', 90); return saveViaButton(); }],
];

async function main() {
  for (const [name, clean, act] of CASES) {
    await check(`case ${name}`, async () => {
      if (clean) await clearUser();
      await openPage();
      if (clean) originalFirstStart();
      const msg = await act();
      const f = await grab(name);
      assert(f['app.cfg'], 'no app.cfg written');
      return `${msg}; app.cfg ${hex(f['app.cfg'])}`;
    });
  }

  await check('without app.cfg the page shows the port\'s 32-bit start', async () => {
    await clearUser();
    await openPage();
    const s = W.mbSettings.state;
    assert(s.colorDepth === 32 && TEXTURE_GROUPS.every((g) => s.textures[g.key] === 32), JSON.stringify(s));
  });

  await check('first save writes the first-start cfg.cfg', async () => {
    await clearUser();
    await openPage();
    click('#evasion');
    await saveViaButton();
    const f = await W.mbSettings.files();
    const d = decodeCfgCfg(f['cfg.cfg']);
    assert(d.ok, 'checksum');
    assert(hex(d.plain) === hex(firstStartCfgBody()), 'body differs from the first start');
    return `seed 0x${d.seed.toString(16)}`;
  });

  await check('save keeps an existing cfg.cfg byte for byte', async () => {
    const before = (await W.mbSettings.files())['cfg.cfg'];
    click('#evasion');
    await saveViaButton();
    const after = (await W.mbSettings.files())['cfg.cfg'];
    assert(hex(before) === hex(after), 'cfg.cfg changed');
  });

  await check('page settings: stored apart from the game files', async () => {
    await openPage();
    el('#scale').value = '2'; el('#scale').dispatchEvent(new Event('change', { bubbles: true }));
    el('#scaling').value = 'smooth'; el('#scaling').dispatchEvent(new Event('change', { bubbles: true }));
    setValue('#volume', 50);
    setValue('#gameSpeed', 120);
    click('#sound');
    const app0 = (await W.mbSettings.files())['app.cfg'];
    await saveViaButton();
    const s = JSON.parse(localStorage.getItem(STORAGE_KEY));
    assert(s.scale === '2' && s.scaling === 'smooth' && s.volume === 0.5 && s.gameSpeed === 120 && s.sound === false, JSON.stringify(s));
    const app1 = (await W.mbSettings.files())['app.cfg'];
    assert(hex(app0) === hex(app1), 'app.cfg changed by page settings');
    return JSON.stringify(s);
  });

  await check('game speed outside 1..1000 is refused', async () => {
    setValue('#gameSpeed', 0);
    D.getElementById('message').hidden = true;
    click('#save');
    await sleep(100);
    const m = D.getElementById('message');
    assert(!m.hidden && m.textContent.startsWith('Could not save'), `message: ${m.textContent}`);
    assert(JSON.parse(localStorage.getItem(STORAGE_KEY)).gameSpeed === 120, 'an invalid game speed was saved');
    setValue('#gameSpeed', 120);
    return m.textContent;
  });

  await check('export, clear, import gives the same files and settings', async () => {
    await openPage();
    const zip = await W.mbSettings.exportZip();
    const before = await W.mbSettings.files();
    const hostBefore = localStorage.getItem(STORAGE_KEY);
    await clearUser();
    await openPage();
    const done = await W.mbSettings.importZip(zip);
    const after = await W.mbSettings.files();
    assert(hex(before['app.cfg']) === hex(after['app.cfg']), 'app.cfg differs');
    assert(hex(before['cfg.cfg']) === hex(after['cfg.cfg']), 'cfg.cfg differs');
    assert(localStorage.getItem(STORAGE_KEY) === hostBefore, 'page settings differ');
    return `imported ${done.join(', ')} (${zip.length} bytes)`;
  });

  await check('reset keeps cfg.cfg and restores defaults', async () => {
    const before = (await W.mbSettings.files())['cfg.cfg'];
    await resetViaButton();
    const f = await W.mbSettings.files();
    assert(hex(before) === hex(f['cfg.cfg']), 'cfg.cfg changed');
    assert(f['app.cfg'] && hex(f['app.cfg']) === hex(portStartAppCfg()), 'app.cfg is not the port\'s first start');
    assert(localStorage.getItem(STORAGE_KEY) && JSON.parse(localStorage.getItem(STORAGE_KEY)).gameSpeed === 60, 'page settings not reset');
  });

  if (q.get('leave') === 'game') {
    // for the game run that follows: 32-bit colour, all textures 32-bit, problem evasion on,
    // game speed 90 (page setting), first-start cfg.cfg
    await check('leave settings for a game run', async () => {
      await clearUser();
      await openPage();
      click('input[name="colorDepth"][value="32"]');
      for (const g of TEXTURE_GROUPS) click(texRadio(g.key, 32));
      click('#evasion');
      setValue('#gameSpeed', 90);
      await saveViaButton();
      await grab('leave');
      return localStorage.getItem(STORAGE_KEY);
    });

    // The player's path: the game page without a run configuration applies the stored page
    // settings. Picture size and smoothing, sound off and game speed are visible from here.
    await check('the game page applies the stored settings', async () => {
      el('#scale').value = '2'; el('#scale').dispatchEvent(new Event('change', { bubbles: true }));
      el('#scaling').value = 'smooth'; el('#scaling').dispatchEvent(new Event('change', { bubbles: true }));
      click('#sound');
      click('input[name="screenMode"][value="fullscreen"]');
      await saveViaButton();
      const before = (await W.mbSettings.files())['app.cfg'];
      assert(before[0] === 1, 'app.cfg does not ask for full screen');
      assert(JSON.parse(localStorage.getItem(STORAGE_KEY)).screenMode === 'fullscreen', 'the page did not keep full screen');
      const game = document.createElement('iframe');
      game.style.height = '1000px';
      game.src = '../../play.html';
      document.body.append(game);
      await new Promise((r) => game.addEventListener('load', r, { once: true }));
      const G = game.contentDocument;
      let fps = 0, frame = 0, status = '';
      for (let i = 0; i < 400 && frame < 900; i++) {
        await sleep(50);
        status = G.getElementById('status').textContent;
        const m = /frame (\d+), ([\d.]+) fps/.exec(status);
        if (m) { frame = Number(m[1]); fps = Number(m[2]); }
      }
      assert(frame >= 300, `the game did not run: "${status}" ${G.getElementById('message').textContent}`);
      assert(Math.abs(fps - 90) < 4, `game speed 90 expected, status says ${fps} fps`);
      const c = G.getElementById('canvas');
      assert(c.style.width === '1280px' && c.style.height === '960px', `picture size ${c.style.width} x ${c.style.height}`);
      assert(c.style.imageRendering === 'auto', `scaling ${c.style.imageRendering}`);
      assert(G.getElementById('sound').hidden, 'sound output was opened although sound is off');
      const q = await navigator.locks.query();
      assert(q.held.some((l) => l.name === 'mbr-game-running'), 'the game page holds no lock');
      await openPage();
      assert(!D.getElementById('running').hidden, 'the settings page does not warn about the running game');
      // the game answered full screen with windowed and saved that; the page still shows the choice
      const after = (await W.mbSettings.files())['app.cfg'];
      assert(after[0] === 0, 'the game did not save windowed');
      assert(D.querySelector('input[name="screenMode"][value="fullscreen"]').checked, 'the page lost the full-screen choice');
      return `${status}; canvas ${c.style.width} x ${c.style.height}, ${c.style.imageRendering}; full screen kept by the page, app.cfg windowed after the start; settings page warns`;
    });
  }
  await report({ results, files, userAgent: navigator.userAgent });
  log('reported');
}

main().catch((e) => report({ results: [...results, { name: 'harness', ok: false, detail: String(e && e.stack || e) }], files }));
