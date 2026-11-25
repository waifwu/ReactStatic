// Node tests for lib/gamecfg.js and lib/settings-store.js on synthetic data:
// node --test web/tests/node/
// (Checks against files the original game wrote: web/tools/check-settings-files.mjs.)
import { test } from 'node:test';
import assert from 'node:assert/strict';

import {
  APP_CFG_SIZE, CFG_BODY, CFG_SIZE, FIRST_START_APP_CFG, TEXTURE_GROUPS, DIALOG_DEFAULT_TEXTURES,
  parseAppCfg, buildAppCfg, portStartAppCfg, decodeCfgCfg, encodeCfgCfg, cfgChecksums, firstStartCfgBody, readCfgFields, newSeed,
} from '../../lib/gamecfg.js';
import { HOST_DEFAULTS, normalizeHostSettings, pageSettings, settingsZipFiles, parseSettingsZip } from '../../lib/settings-store.js';
import { writeZip } from '../../lib/zip.js';

const hex = (b) => Buffer.from(b).toString('hex');

test('first-start app.cfg: windowed, 16-bit, the defaults of FUN_004386a0', () => {
  const b = buildAppCfg({});
  assert.equal(b.length, APP_CFG_SIZE);
  assert.equal(hex(b), '00000000' + '10000000' + '00000010' + '00000020' + '00000020' + '00000000' + '00000050' + '00000010' + '00000010' + '00000010' + '00000000');
  const s = parseAppCfg(b);
  assert.equal(s.screenMode, 'windowed');
  assert.equal(s.colorDepth, 16);
  assert.deepEqual(s.textures, { common: 16, bg1: 32, bg2: 32, character: 16, effect: 16, effect2: 16 });
  assert.equal(s.evasion, false);
});

test('app.cfg: every option lands in its own field, and parse/build round-trips', () => {
  const all32 = Object.fromEntries(TEXTURE_GROUPS.map((g) => [g.key, 32]));
  const all16 = Object.fromEntries(TEXTURE_GROUPS.map((g) => [g.key, 16]));
  const cases = [
    { screenMode: 'fullscreen' }, { colorDepth: 32 }, { textures: all32 }, { textures: all16 }, { evasion: true },
    { textures: DIALOG_DEFAULT_TEXTURES },
  ];
  for (const c of cases) {
    const b = buildAppCfg(c);
    const s = parseAppCfg(b);
    if (c.screenMode) assert.equal(s.screenMode, c.screenMode);
    if (c.colorDepth) assert.equal(s.colorDepth, c.colorDepth);
    if (c.textures) assert.deepEqual(s.textures, c.textures);
    if (c.evasion) assert.equal(s.evasion, true);
    assert.equal(hex(buildAppCfg(s, s.raw)), hex(b));
  }
  // 16-bit values differ per group, as dialog 106 writes them
  const b = parseAppCfg(buildAppCfg({ textures: all16 })).raw;
  assert.deepEqual(TEXTURE_GROUPS.map((g) => b[g.offset / 4]), [0x10000000, 0x50000000, 0x10000000, 0x50000000, 0x10000000, 0x10000000]);
});

test('app.cfg: fields the page does not edit are kept', () => {
  const raw = FIRST_START_APP_CFG.slice();
  raw[5] = 0x12345678; raw[9] = 0xdeadbeef; raw[10] = 0x80000006;
  const s = parseAppCfg(buildAppCfg({}, raw));
  const out = parseAppCfg(buildAppCfg({ ...s, evasion: true }, s.raw)).raw;
  assert.equal(out[5], 0x12345678);
  assert.equal(out[9], 0xdeadbeef);
  assert.equal(out[10], 0x80000007);
  assert.throws(() => parseAppCfg(new Uint8Array(10)));
});

test('cfg.cfg: encode/decode round trip, checksums, seed kept', () => {
  const body = firstStartCfgBody();
  body[1234] = 7; body[CFG_BODY - 1] = 200;
  for (const seed of [0, 1, 0x5603, 0x7fff, newSeed()]) {
    const file = encodeCfgCfg(body, seed);
    assert.equal(file.length, CFG_SIZE);
    const d = decodeCfgCfg(file);
    assert.equal(d.ok, true);
    assert.equal(d.seed, seed);
    assert.deepEqual(d.plain, body);
    assert.equal(hex(encodeCfgCfg(d.plain, d.seed)), hex(file));
  }
  const file = encodeCfgCfg(body, 99);
  file[10] ^= 1;
  assert.equal(decodeCfgCfg(file).ok, false);
  assert.throws(() => decodeCfgCfg(new Uint8Array(100)));
});

test('cfg.cfg checksums: c0 = -sum, c1 = sum, c2 = c3 = even - odd', () => {
  const p = new Uint8Array([1, 2, 3, 250]);
  assert.deepEqual(cfgChecksums(p), [(-256) >>> 0, 256, (1 - 2 + 3 - 250) >>> 0, (1 - 2 + 3 - 250) >>> 0]);
});

test('first-start cfg.cfg fields read back as the in-game defaults', () => {
  const f = readCfgFields(firstStartCfgBody());
  for (const [k, v] of Object.entries(f.options)) assert.equal(v.isDefault, true, k);
  assert.equal(f.options.rounds.text, '2');
  assert.equal(f.options.se.text, '15 of 15');
  assert.equal(f.textures32Supported, true);
  assert.equal(f.gameSpeedLastSaved, 60);
});

test('host settings: defaults, clamping, URL parameters first, ignored for unattended runs', () => {
  assert.deepEqual(normalizeHostSettings({}), HOST_DEFAULTS);
  const n = normalizeHostSettings({ scale: '7', volume: 3, gameSpeed: 5000, audioLatency: -4, sound: 'x' });
  assert.equal(n.scale, 'fit');
  assert.equal(n.volume, 1);
  assert.equal(n.gameSpeed, 1000);
  assert.equal(n.audioLatency, 10);
  assert.equal(n.sound, true);
  assert.equal(normalizeHostSettings({ smooth: true }).scaling, 'smooth'); // settings saved before `scaling`
  assert.equal(normalizeHostSettings({ smooth: false }).scaling, 'sharp');
  assert.equal(normalizeHostSettings({ scaling: 'pixels', smooth: true }).scaling, 'pixels');
  assert.equal(normalizeHostSettings({ scaling: 'blurry' }).scaling, 'sharp');
  const stored = { ...HOST_DEFAULTS, scale: '2', scaling: 'smooth', sound: false, volume: 0.5, gameSpeed: 90 };
  const p = pageSettings(new URLSearchParams('scale=3'), stored);
  assert.equal(p.scale, '3');
  assert.equal(p.scaling, 'smooth');
  assert.equal(p.env.MBR_SMOOTH, undefined);
  assert.equal(p.env.MBR_SOUND, '0');
  assert.equal(p.env.MBR_GAME_SPEED, '90');
  assert.equal(p.volume, 0.5);
  assert.equal(p.fullscreen, false);
  assert.equal(pageSettings(new URLSearchParams(''), { ...stored, screenMode: 'fullscreen' }).fullscreen, true);
  const u = pageSettings(new URLSearchParams('run=cfg.json'), stored);
  assert.deepEqual(u.env, {});
  assert.equal(u.scaling, 'pixels'); // unattended: a 640x480 buffer, captures as before
  assert.equal(pageSettings(new URLSearchParams('run=cfg.json&scaling=sharp'), stored).env.MBR_SMOOTH, '2');
  assert.equal(u.scale, 'fit');
  assert.equal(u.volume, 1);
  const d = pageSettings(new URLSearchParams(''), HOST_DEFAULTS);
  assert.equal(d.scaling, 'sharp');
  assert.deepEqual(d.env, { MBR_SMOOTH: '2' }); // sharp bilinear by the runtime (gfx_present)
  assert.equal(pageSettings(new URLSearchParams('smooth=1'), HOST_DEFAULTS).scaling, 'smooth');
  assert.equal(pageSettings(new URLSearchParams('smooth=0'), HOST_DEFAULTS).scaling, 'pixels');
  assert.deepEqual(pageSettings(new URLSearchParams('scaling=pixels'), HOST_DEFAULTS).env, {});
  assert.deepEqual(pageSettings(new URLSearchParams('scaling=upscale'), HOST_DEFAULTS).env, { MBR_SMOOTH: '3' });
  assert.equal(normalizeHostSettings({ scaling: 'upscale' }).scaling, 'upscale');
});

test('the port\'s first start: 32-bit colour and textures, otherwise the game\'s', () => {
  const p = parseAppCfg(portStartAppCfg());
  assert.equal(p.colorDepth, 32);
  for (const g of TEXTURE_GROUPS) assert.equal(p.textures[g.key], 32, g.key);
  assert.equal(p.screenMode, 'windowed');
  assert.equal(p.evasion, false);
  const differs = p.raw.map((v, i) => (v === FIRST_START_APP_CFG[i] ? null : i)).filter((i) => i !== null);
  assert.deepEqual(differs, [1, 2, 6, 7, 8]); // depth, common, character, effect, effect 2 (bg1, bg2 are 32 already)
});

test('settings zip: export and import keep the files and the page settings', async () => {
  const app = buildAppCfg({ colorDepth: 32 });
  const cfg = encodeCfgCfg(firstStartCfgBody(), 1234);
  const host = { ...HOST_DEFAULTS, gameSpeed: 75 };
  const zip = writeZip(settingsZipFiles({ 'app.cfg': app, 'cfg.cfg': cfg }, host));
  const back = await parseSettingsZip(zip);
  assert.equal(hex(back.files['app.cfg']), hex(app));
  assert.equal(hex(back.files['cfg.cfg']), hex(cfg));
  assert.equal(back.host.gameSpeed, 75);
  await assert.rejects(parseSettingsZip(writeZip([{ path: 'ReACT/app.cfg', data: new Uint8Array(3) }])));
});
